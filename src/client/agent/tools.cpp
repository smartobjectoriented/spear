/* SPDX-License-Identifier: Apache-2.0 */
/*
 * read_file, search_files, patch, write_file and terminal with Hermes Agent's
 * behaviour: the same constants, result fields and messages, in the same
 * order of checks. File I/O is done in-process; the terminal's session state
 * travels through the output of a script run in a fresh sandbox.
 */

#include <client/agent/tools.h>

#include <math.h>
#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_difflib.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#include <client/agent/hermes/ansi_strip.h>
#include <client/agent/hermes/binary_extensions.h>
#include <client/agent/hermes/exit_codes.h>
#include <client/agent/hermes/fuzzy_match.h>
#include <client/agent/hermes/terminal_hints.h>
#include <client/agent/host.h>
#include <client/agent/patch_guard.h>

/* Shell bookkeeping that must never be carried into the next command. */

#define SESSION_VARS                                                                         \
	"^declare -[-a-zA-Z]* (PWD|OLDPWD|SHLVL|_|BASH_[A-Z_]*|BASHOPTS|SHELLOPTS|"           \
	"HOSTNAME|PPID|RANDOM|SECONDS|LINENO|EUID|UID|GROUPS|__SPEAR_[A-Z_]*)(=|$)"

#define MATCH_RE "^([A-Za-z]:)?(.*?):(\\d+):(.*)$"
#define CONTEXT_RE "^([A-Za-z]:)?(.*?)-(\\d+)-(.*)$"

/* Characters a workdir may hold besides letters and digits. */

#define WORKDIR_SAFE_ASCII "/\\:_-.~ +@=,"

/**
 * @brief Cuts an error text at the cap and marks the cut.
 *
 * @param text  Error text.
 * @return text itself when it fits, else its first
 *         TOOLS_MAX_TOOL_ERROR_CHARS code points and the marker.
 */

const char *tools_bound_error_text(const char *text)
{
	if (sp_cplen(text) <= TOOLS_MAX_TOOL_ERROR_CHARS)
		return text;

	return sp_cat(sp_cpslice(text, 0, TOOLS_MAX_TOOL_ERROR_CHARS),
		      TOOLS_TOOL_ERROR_TRUNCATION_MARKER, NULL);
}

/**
 * @brief Trims an oversized "error" field of a JSON tool result.
 *
 * Anything else passes through unchanged: a short result, one that is not a
 * JSON object, one whose error is not an oversized string.
 *
 * @param result  What a tool returned.
 * @return result itself, or the object serialised again with its error cut.
 */

const char *tools_bound_json_error_result(const char *result)
{
	sp_val *payload, *error;

	if (sp_cplen(result) <= TOOLS_MAX_TOOL_ERROR_CHARS || !sp_contains(result, "\"error\""))
		return result;

	payload = sp_json_loads(result);
	if (sp_err()) {
		sp_err_clear();

		return result;
	}

	if (!spv_is_dict(payload))
		return result;

	error = spv_get(payload, "error");
	if (!spv_is_str(error) || sp_cplen(spv_as_str(error)) <= TOOLS_MAX_TOOL_ERROR_CHARS)
		return result;

	spv_set_str(payload, "error", tools_bound_error_text(spv_as_str(error)));

	return sp_json_dumps_ex(payload, SP_JSON_UNICODE, -1);
}

/**
 * @brief The JSON a failed tool call answers: {"error": message, ...}.
 *
 * @param message  Error text, cut at the cap.
 * @param extra    Dict of further fields added after "error"; NULL for none.
 * @return The JSON text.
 */

char *tools_tool_error(const char *message, const sp_val *extra)
{
	sp_val *result = spv_dict_of("error", spv_str(tools_bound_error_text(message)), NULL);

	if (spv_truthy(extra))
		spv_update(result, extra);

	return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);
}

/**
 * @brief A fresh tool state for one turn.
 *
 * A dict with: "last_key" (the last read or search, None at first),
 * "consecutive" (how many times in a row), "read_history", "dedup" and
 * "dedup_hits" (keyed by path, offset and limit), "read_timestamps" and
 * "file_state" (keyed by resolved path), "patch_failures" (failure count
 * per resolved path). dispatch_terminal() adds "terminal", the shell
 * session: {"cwd", "env", "last"}.
 *
 * @return The state.
 */

sp_val *tools_new_state(void)
{
	return spv_dict_of("last_key", NULL, "consecutive", spv_int(0),
			   "read_history", spv_dict(), "dedup", spv_dict(),
			   "dedup_hits", spv_dict(), "read_timestamps", spv_dict(),
			   "patch_failures", spv_dict(), "file_state", spv_dict(), NULL);
}

/**
 * @brief Modification time of a file.
 *
 * @param path   File.
 * @param mtime  Receives the time.
 * @return true when the file could be examined; an OSError is swallowed.
 */

static bool getmtime(const char *path, double *mtime)
{
	double t = sp_fs_getmtime(path);

	if (sp_err()) {
		sp_err_clear();

		return false;
	}
	*mtime = t;

	return true;
}

/**
 * @brief Stamps a read in the file state: its mtime, and whether it was partial.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path read.
 * @param partial   The read started past line 1 or did not reach the end.
 */

static void record_read(sp_val *state, const char *resolved, bool partial)
{
	double mtime;

	if (getmtime(resolved, &mtime))
		spv_set(spv_setdefault(state, "file_state", spv_dict()), resolved,
			spv_list_of(2, spv_float(mtime), spv_bool(partial)));
}

/**
 * @brief Stamps a write: a write is a full read of what was written.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path written.
 */

static void note_write(sp_val *state, const char *resolved)
{
	double mtime;

	if (getmtime(resolved, &mtime))
		spv_set(spv_setdefault(state, "file_state", spv_dict()), resolved,
			spv_list_of(2, spv_float(mtime), spv_bool(false)));
}

/**
 * @brief Refuses a write over a file changed since the last read, or last
 *        read partially.
 *
 * A single agent: the last writer is always this task.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path about to be written.
 * @return The warning, or NULL.
 */

static char *check_stale(sp_val *state, const char *resolved)
{
	sp_val *stamp = spv_get(spv_get(state, "file_state"), resolved);
	double current;

	if (!stamp)
		return NULL;

	if (!getmtime(resolved, &current))
		return NULL;

	if (current != spv_as_float(spv_at(stamp, 0), 0))
		return sp_fmt("%s was modified since you last read it on disk "
			      "(external edit or unrecorded writer). Re-read the file before "
			      "writing.", resolved);

	if (spv_truthy(spv_at(stamp, 1)))
		return sp_fmt("%s was last read with offset/limit pagination "
			      "(partial view). Re-read the whole file before overwriting it.",
			      resolved);

	return NULL;
}

/**
 * @brief Forgets which reads were already served: after a compaction they
 *        are new again.
 *
 * @param state  The turn's tool state.
 */

void tools_reset_dedup(sp_val *state)
{
	spv_set(state, "dedup", spv_dict());
	spv_set(state, "dedup_hits", spv_dict());
}

/**
 * @brief Forgets the served reads of one file: a write makes them stale.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path of the file.
 */

void tools_invalidate_path(sp_val *state, const char *resolved)
{
	char *prefix = sp_cat("(", sp_repr(resolved), ", ", NULL);
	sp_val *dedup = spv_get(state, "dedup");
	struct sp_strv *keys = spv_keys(dedup);
	size_t i;

	for (i = 0; i < keys->len; i++) {
		if (sp_startswith(keys->items[i], prefix)) {
			spv_pop_key(dedup, keys->items[i]);
			spv_pop_key(spv_get(state, "dedup_hits"), keys->items[i]);
		}
	}
}

/**
 * @brief int(value), or a default when the value does not convert.
 *
 * @param value  Any value.
 * @param dflt   Default.
 * @return The integer.
 */

static int64_t coerce_int(const sp_val *value, int64_t dflt)
{
	int64_t n;

	switch (spv_kind(value)) {
	case SPV_INT:
	case SPV_BOOL:
		return spv_as_int(value, dflt);
	case SPV_FLOAT:
		if (!isfinite(value->u.f) || fabs(value->u.f) >= 9.2e18)
			return dflt;
		return (int64_t)value->u.f;
	case SPV_STR:
		return sp_parse_int(value->u.s, &n) ? n : dflt;
	default:
		return dflt;
	}
}

/* ----------------------------------------------------------------- read */

/**
 * @brief What `ls -1 <dir> | head -50` lists: no dotfiles, in ls's own
 *        collation order.
 *
 * ls itself runs, without a shell, so that the ordering is the locale's
 * (en_US.UTF-8 puts bsp_rpi4_64.inc before bsp_rpi4.inc, code-point order
 * the other way round).
 *
 * @param host_dir   Directory to list.
 * @param collation  Locale for LC_ALL; NULL keeps this process's environment.
 * @return At most 50 names; empty when ls fails; NULL with a pending error.
 */

static struct sp_strv *listing(const char *host_dir, const char *collation)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_strv *out = sp_strv_new();
	struct sp_proc_result *done;
	struct sp_strv *names;
	size_t i;

	if (collation && *collation) {
		sp_val *env = sp_environ();

		spv_set_str(env, "LC_ALL", collation);
		opts.env = sp_env_to_envp(env);
	}
	opts.capture_output = true;
	opts.timeout = 10;

	done = sp_proc_run(sp_strv_of("ls", "-1", "--", host_dir, NULL), &opts);
	if (!done) {
		if (!sp_err_is(&OSError))
			return NULL;
		sp_err_clear();

		return out;
	}
	if (done->timed_out || done->returncode != 0)
		return out;

	names = sp_split(sp_strip(sp_utf8_replace(done->out, done->out_len)), "\n");
	for (i = 0; i < names->len && out->len < 50; i++)
		if (*names->items[i])
			sp_strv_push(out, names->items[i]);

	return out;
}

/** @brief A suggested path with its score. */

struct scored {
	int64_t score;
	const char *path;
};

/**
 * @brief Orders suggestions by decreasing score.
 *
 * @param a    A struct scored.
 * @param b    A struct scored.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int by_score(const void *a, const void *b, void *ctx)
{
	const struct scored *x = static_cast<const struct scored*>(a), *y = static_cast<const struct scored*>(b);

	return (y->score > x->score) - (y->score < x->score);
}

/**
 * @brief The set of code points of a text, as a set of one-character strings.
 *
 * @param s  Text.
 * @return The set.
 */

static struct sp_set *char_set(const char *s)
{
	struct sp_set *set = sp_set_new();
	const char *p = s;

	while (*p) {
		const char *start = p;

		sp_utf8_next(&p);
		sp_set_add(set, sp_strndup(start, (size_t)(p - start)));
	}

	return set;
}

/**
 * @brief Hermes' suggestions for a file that was not found, scoring unchanged.
 *
 * @param display    Path as the model gave it.
 * @param resolved   Absolute path it resolved to.
 * @param collation  Locale ls lists the directory under.
 * @return At most five paths, best first; NULL with a pending error.
 */

static struct sp_strv *similar_files(const char *display, const char *resolved,
				     const char *collation)
{
	char *dir_path = sp_path_dirname(display);
	char *filename = sp_path_basename(display);
	char *basename_no_ext, *ext, *lower_name;
	struct sp_strv *entries, *out = sp_strv_new();
	struct sp_vec *scored = sp_vec_new();
	size_t i;

	if (!*dir_path)
		dir_path = (char*)".";
	sp_path_splitext(filename, &basename_no_ext, &ext);
	ext = sp_lower(ext);
	lower_name = sp_lower(filename);

	entries = listing(sp_path_dirname(resolved), collation);
	if (!entries)
		return NULL;

	for (i = 0; i < entries->len; i++) {
		const char *f = entries->items[i];
		char *lf = sp_lower(f);
		char *f_root, *f_ext;
		int64_t score = 0;

		sp_path_splitext(f, &f_root, &f_ext);

		if (sp_streq(lf, lower_name)) {
			score = 100;
		} else if (sp_streq(sp_lower(f_root), sp_lower(basename_no_ext))) {
			score = 90;
		} else if (sp_startswith(lf, lower_name) || sp_startswith(lower_name, lf)) {
			score = 70;
		} else if (sp_contains(lf, lower_name)) {
			score = 60;
		} else if (sp_contains(lower_name, lf) && sp_cplen(lf) > 2) {
			score = 40;
		} else if (*ext && sp_streq(sp_lower(f_ext), ext)) {
			size_t common = sp_set_len(sp_set_intersection(char_set(lower_name),
								       char_set(lf)));
			size_t longest = sp_cplen(lower_name) > sp_cplen(lf) ? sp_cplen(lower_name)
									    : sp_cplen(lf);

			if ((double)common >= (double)longest * 0.4)
				score = 30;
		}

		if (score == 0 && sp_ratio(lower_name, lf) >= 0.8)
			score = 50;

		if (score > 0) {
			struct scored *s = SP_NEW(struct scored);

			s->score = score;
			s->path = sp_path_join(dir_path, f, NULL);
			sp_vec_push(scored, s);
		}
	}

	sp_vec_sort(scored, by_score, NULL);
	for (i = 0; i < scored->len && i < 5; i++)
		sp_strv_push(out, SP_VEC_AT(struct scored, scored, i)->path);

	return out;
}

/**
 * @brief The result of reading a page of a file, as Hermes' ReadResult gives it.
 *
 * @param display    Path as the model gave it.
 * @param resolved   Absolute path.
 * @param offset     First line, from 1.
 * @param limit      Number of lines.
 * @param collation  Locale that orders not-found suggestions.
 * @return The result dict; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

static sp_val *read_window(const char *display, const char *resolved, int64_t offset,
			   int64_t limit, const char *collation)
{
	struct sp_strv *lines, *window, *numbered;
	struct sp_bytes *data;
	int64_t file_size, end_line, total_lines;
	size_t sample_len, i;
	bool truncated, ends_nl;
	sp_val *result;
	char *text;

	if (!sp_fs_exists(resolved)) {
		struct sp_strv *similar;

		/* The empty content is kept, an empty suggestion list is dropped. */

		result = spv_dict_of("content", spv_str(""), "total_lines", spv_int(0),
				     "file_size", spv_int(0), "truncated", spv_bool(false),
				     "is_binary", spv_bool(false), "is_image", spv_bool(false),
				     "error", spv_str(sp_fmt("File not found: %s", display)), NULL);
		similar = similar_files(display, resolved, collation);
		if (!similar)
			return NULL;
		if (similar->len)
			spv_set(result, "similar_files", spv_from_strv(similar));

		return result;
	}

	if (!sp_fs_is_file(resolved))
		return spv_dict_of("content", spv_str(""), "total_lines", spv_int(0),
				   "file_size", spv_int(0), "truncated", spv_bool(false),
				   "is_binary", spv_bool(false), "is_image", spv_bool(false),
				   "error", spv_str(sp_fmt("Cannot read '%s': not a regular file "
							   "(directory, FIFO, socket, or device). "
							   "Reading it could block indefinitely.",
							   display)),
				   NULL);

	data = sp_fs_read_bytes(resolved);
	if (!data)
		return NULL;

	file_size = (int64_t)data->len;
	sample_len = data->len < 1000 ? data->len : 1000;

	if (binary_extensions_has_binary_extension(resolved) ||
	    file_helpers_is_likely_binary_bytes(data->data, sample_len))
		return spv_dict_of("content", spv_str(""), "total_lines", spv_int(0),
				   "file_size", spv_int(file_size), "truncated", spv_bool(false),
				   "is_binary", spv_bool(true), "is_image", spv_bool(false),
				   "error", spv_str(file_helpers_describe_binary_file(
						    data->data, sample_len, file_size)),
				   NULL);

	if (file_size == 0)
		return spv_dict_of("content", spv_str(""), "total_lines", spv_int(0),
				   "file_size", spv_int(0), "truncated", spv_bool(false),
				   "hint", spv_str("File is empty (0 bytes)."),
				   "is_binary", spv_bool(false), "is_image", spv_bool(false), NULL);

	text = sp_utf8_replace((const char *)data->data, data->len);
	end_line = offset + limit - 1;
	total_lines = (int64_t)sp_count(text, "\n");
	lines = sp_split(text, "\n");
	ends_nl = sp_endswith(text, "\n");
	if (ends_nl)
		sp_strv_pop(lines, -1);

	if (offset > total_lines && total_lines > 0 && offset > (int64_t)lines->len)
		return spv_dict_of("content", spv_str(""), "total_lines", spv_int(total_lines),
				   "file_size", spv_int(file_size), "truncated", spv_bool(false),
				   "hint", spv_str(sp_fmt("Note: offset %lld is beyond the end of "
							  "the file (%lld lines total). Retry with "
							  "offset <= %lld.",
							  (long long)offset, (long long)total_lines,
							  (long long)total_lines)),
				   "is_binary", spv_bool(false), "is_image", spv_bool(false), NULL);

	window = sp_strv_slice(lines, offset - 1, end_line);
	if (offset == 1 && window->len)
		window->items[0] = file_helpers_strip_bom(window->items[0], NULL);

	truncated = total_lines > end_line;

	/*
	 * Hermes reads the window with `sed -n 'a,bp' | cut`, whose output
	 * always ends in a newline, and numbers its split lines: the empty
	 * element after that newline is numbered too ("N+1|"). It is removed
	 * only when the page reaches the end of a file without a final newline.
	 */

	if (window->len && (truncated || ends_nl))
		sp_strv_push(window, "");

	numbered = sp_strv_new();
	for (i = 0; i < window->len; i++) {
		char *line = sp_cpslice(window->items[i], 0, 4 * TOOLS_MAX_LINE_LENGTH + 1);

		if (sp_cplen(line) > TOOLS_MAX_LINE_LENGTH)
			line = sp_cat(sp_cpslice(line, 0, TOOLS_MAX_LINE_LENGTH), "... [truncated]",
				      NULL);
		sp_strv_push(numbered, sp_fmt("%lld|%s", (long long)(offset + (int64_t)i), line));
	}

	/* The hint, when there is one, sits between truncated and is_binary. */

	result = spv_dict_of("content", spv_str(sp_join("\n", numbered)),
			     "total_lines", spv_int(total_lines), "file_size", spv_int(file_size),
			     "truncated", spv_bool(truncated), NULL);

	if (truncated)
		spv_set_str(result, "hint",
			    sp_fmt("Use offset=%lld to continue reading (showing %lld-%lld of "
				   "%lld lines)", (long long)(end_line + 1), (long long)offset,
				   (long long)end_line, (long long)total_lines));

	spv_set_bool(result, "is_binary", false);
	spv_set_bool(result, "is_image", false);

	return result;
}

/**
 * @brief The kind of a non-regular, non-directory file, links followed.
 *
 * @param path  Path to examine.
 * @return "a FIFO (named pipe)" and such; NULL for a regular file, a
 *         directory or a path that cannot be examined.
 */

static const char *special_file_kind(const char *path)
{
	struct sp_stat st;

	if (sp_fs_stat(path, &st) < 0) {
		sp_err_clear();

		return NULL;
	}

	if (S_ISREG(st.mode) || S_ISDIR(st.mode))
		return NULL;
	if (S_ISFIFO(st.mode))
		return "a FIFO (named pipe)";
	if (S_ISSOCK(st.mode))
		return "a socket";
	if (S_ISCHR(st.mode))
		return "a character device";
	if (S_ISBLK(st.mode))
		return "a block device";

	return "a special (non-regular) file";
}

/**
 * @brief The text key of a read: the text form of (resolved, offset, limit).
 *
 * @param resolved  Absolute path.
 * @param offset    First line.
 * @param limit     Number of lines.
 * @return The key.
 */

static char *dedup_key(const char *resolved, int64_t offset, int64_t limit)
{
	return sp_fmt("(%s, %lld, %lld)", sp_repr(resolved), (long long)offset, (long long)limit);
}

/**
 * @brief Counts a read or search, in a row with the previous one when equal.
 *
 * @param state  The turn's tool state.
 * @param key    List that identifies the call.
 */

static void count_call(sp_val *state, sp_val *key)
{
	if (spv_eq(spv_get(state, "last_key"), key)) {
		spv_set_int(state, "consecutive", spv_get_int(state, "consecutive", 0) + 1);
	} else {
		spv_set(state, "last_key", key);
		spv_set_int(state, "consecutive", 1);
	}
}

/**
 * @brief The read_file tool: a numbered window of a text file.
 *
 * offset and limit take any value: an int is used as is, a value that
 * converts to an int is converted, anything else gives the default. offset
 * is at least 1, limit between 1 and TOOLS_MAX_LINES.
 *
 * @param state      The turn's tool state.
 * @param display    Path as the model gave it, used in messages.
 * @param resolved   Absolute path the host resolved it to.
 * @param offset     First line, from 1; NULL = 1.
 * @param limit      Number of lines; NULL = TOOLS_DEFAULT_READ_LIMIT.
 * @param collation  Locale the coding environment's commands run under,
 *                   which orders the suggestions for a missing file; NULL
 *                   keeps this process's environment.
 * @return The JSON the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

char *tools_read_file(sp_val *state, const char *display, const char *resolved,
		      const sp_val *offset_val, const sp_val *limit_val, const char *collation)
{
	int64_t offset, limit, file_size;
	const char *kind, *content;
	sp_val *result;
	char *key;
	double mtime;

	offset = offset_val ? coerce_int(offset_val, 1) : 1;
	if (offset < 1)
		offset = 1;
	limit = limit_val ? coerce_int(limit_val, TOOLS_DEFAULT_READ_LIMIT)
			  : TOOLS_DEFAULT_READ_LIMIT;
	if (limit > TOOLS_MAX_LINES)
		limit = TOOLS_MAX_LINES;
	if (limit < 1)
		limit = 1;

	/* A FIFO, socket or device is never opened. */

	kind = special_file_kind(resolved);
	if (kind)
		return sp_json_dumps(spv_dict_of(
			"success", spv_bool(false),
			"note", spv_str(sp_fmt("'%s' is %s, not a regular file — reading it "
					       "would block indefinitely, so no read was "
					       "attempted. Use terminal utilities if you need to "
					       "interact with it.", display, kind)),
			NULL));

	if (sp_fs_exists(resolved) && binary_extensions_has_binary_extension(resolved)) {
		char *ext;

		sp_path_splitext(resolved, NULL, &ext);

		return tools_tool_error(sp_fmt("Cannot read binary file '%s' (%s). Use "
					       "vision_analyze for images, or terminal to inspect "
					       "binary files.", display, sp_lower(ext)),
					NULL);
	}

	key = dedup_key(resolved, offset, limit);

	/*
	 * A deliberate re-read must return current content, not a refusal or a
	 * reference to context that may have been compacted.
	 */

	result = read_window(display, resolved, offset, limit, collation);
	if (!result)
		return NULL;
	content = spv_truthy(spv_get(result, "content")) ? spv_get_str(result, "content") : "";

	if (sp_cplen(content) > TOOLS_MAX_READ_CHARS) {
		sp_val *total_lines = spv_get(result, "total_lines");
		int64_t lines_kept = 0, next_offset, shown_end;
		const char *trimmed;
		char *hint, *first;

		trimmed = file_helpers_truncate_to_char_budget(content, TOOLS_MAX_READ_CHARS,
							       &lines_kept, NULL);
		next_offset = offset + lines_kept;
		shown_end = offset + lines_kept - 1;
		spv_set_str(result, "content", trimmed);
		spv_set_bool(result, "truncated", true);
		spv_set_str(result, "truncated_by", "bytes");
		spv_set_int(result, "next_offset", next_offset);
		hint = sp_fmt("Output truncated at the %s-char read budget after %lld line(s) "
			      "(showing lines %lld-%lld of %s). Use offset=%lld to continue.",
			      sp_thousands(TOOLS_MAX_READ_CHARS), (long long)lines_kept,
			      (long long)offset, (long long)shown_end,
			      total_lines ? spv_to_str(total_lines) : "unknown",
			      (long long)next_offset);

		sp_partition(trimmed, "\n", &first, NULL);
		if ((int64_t)sp_cplen(first) >= TOOLS_MAX_READ_CHARS)
			hint = sp_cat(hint, " Note: the first line alone exceeded the budget and "
				      "was clamped mid-line; its remainder is not retrievable "
				      "via offset.", NULL);
		spv_set_str(result, "hint", hint);
	}

	file_size = spv_get_int(result, "file_size", 0);

	if (file_size && file_size > TOOLS_LARGE_FILE_HINT_BYTES && limit > 200 &&
	    spv_truthy(spv_get(result, "truncated")))
		spv_setdefault(result, "_hint",
			       spv_str(sp_fmt("This file is large (%s bytes). Consider reading "
					      "only the section you need with offset and limit to "
					      "keep context usage efficient.",
					      sp_thousands(file_size))));

	if (spv_truthy(spv_get(result, "error")))
		return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);

	spv_pop_key(spv_get(state, "dedup_hits"), key);
	spv_set(spv_get(state, "read_history"),
		sp_fmt("(%s, %lld, %lld)", sp_repr(display), (long long)offset, (long long)limit),
		spv_bool(true));
	count_call(state, spv_list_of(4, spv_str("read"), spv_str(display), spv_int(offset),
				      spv_int(limit)));

	if (getmtime(resolved, &mtime)) {
		spv_set(spv_get(state, "dedup"), key, spv_float(mtime));
		spv_set(spv_get(state, "read_timestamps"), resolved, spv_float(mtime));
	}

	/* A read is partial when it started past line 1 or did not reach the end. */

	record_read(state, resolved, offset > 1 || spv_truthy(spv_get(result, "truncated")));

	return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);
}

/* --------------------------------------------------------------- search */

/** @brief What one ripgrep run gave. */

struct rg_result {
	char *out;                /**< Its stdout, and its stderr when it failed with 2. */
	int code;                 /**< Its exit code; 127 without rg, 124 on timeout. */
	const char *limit_reason; /**< "search_timeout", or NULL. */
};

/**
 * @brief Runs ripgrep once.
 *
 * @param args     Arguments after the program.
 * @param cwd      Directory it runs from.
 * @param timeout  Seconds it may take.
 * @param r        Receives the outcome.
 * @return 0, or -1 with a pending error (rg could not be started).
 */

static int rg(struct sp_strv *args, const char *cwd, double timeout, struct rg_result *r)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	struct sp_strv *argv;
	char *path = sp_fs_which("rg", NULL);

	r->out = (char*)"";
	r->code = 127;
	r->limit_reason = NULL;
	if (!path)
		return 0;

	argv = sp_strv_of(path, NULL);
	sp_strv_extend(argv, args);
	opts.cwd = cwd;
	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	opts.timeout = timeout;
	done = sp_proc_run(argv, &opts);
	if (!done)
		return -1;

	if (done->timed_out) {
		r->out = const_cast<char*>(done->out ? sp_utf8_replace(done->out, done->out_len) : "");
		r->code = 124;
		r->limit_reason = "search_timeout";

		return 0;
	}

	r->out = done->returncode == 2 ? sp_cat(done->out, done->err, NULL) : done->out;
	r->code = done->returncode;

	return 0;
}

/**
 * @brief The first n non-empty lines of a text.
 *
 * @param text  Text.
 * @param n     Lines kept.
 * @return The lines joined by "\n".
 */

static char *head_lines(const char *text, int64_t n)
{
	struct sp_strv *lines = sp_split(text, "\n");
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	for (i = 0; i < lines->len && (int64_t)kept->len < n; i++)
		if (*lines->items[i])
			sp_strv_push(kept, lines->items[i]);

	return sp_join("\n", kept);
}

/**
 * @brief Sums the "path:count" lines of a --count-matches run.
 *
 * @param stdout_text  Output of the run.
 * @param per_file     Receives the paths that had a count.
 * @return The total of the counts.
 */

static int64_t tally(const char *stdout_text, struct sp_strv **per_file)
{
	struct sp_strv *lines = sp_splitlines(sp_strip(stdout_text ? stdout_text : ""), false);
	int64_t total = 0, n;
	size_t i;

	*per_file = sp_strv_new();
	for (i = 0; i < lines->len; i++) {
		char *p, *count;

		if (!sp_rpartition(lines->items[i], ":", &p, &count)) {
			count = sp_strdup(lines->items[i]);
			p = (char*)"";
		}
		if (sp_isdigit(count) && sp_parse_int(count, &n)) {
			total += n;
			sp_strv_push(*per_file, p);
		}
	}

	return total;
}

/**
 * @brief The first five paths, and how many more there are.
 *
 * @param per_file  Paths.
 * @return The note.
 */

static char *paths_note(const struct sp_strv *per_file)
{
	int64_t extra = (int64_t)per_file->len - 5;
	char *note = sp_join(", ", sp_strv_slice(per_file, 0, 5));

	if (extra > 0)
		note = sp_fmt("%s (+%lld more)", note, (long long)extra);

	return note;
}

/**
 * @brief One count-matches probe with extra ripgrep options.
 *
 * @param opts       Options before the glob.
 * @param pattern    The pattern.
 * @param path_arg   Path searched.
 * @param file_glob  Glob, or NULL.
 * @param cwd        Directory ripgrep runs from.
 * @param paths      Receives the paths that matched.
 * @param total      Receives the number of matches.
 * @return 0, or -1 with a pending error.
 */

static int probe(const struct sp_strv *opts, const char *pattern, const char *path_arg,
		 const char *file_glob, const char *cwd, struct sp_strv **paths, int64_t *total)
{
	struct sp_strv *args = sp_strv_copy(opts);
	struct rg_result r;

	sp_strv_push(args, "--count-matches");
	if (file_glob && *file_glob) {
		sp_strv_push(args, "--glob");
		sp_strv_push(args, file_glob);
	}
	sp_strv_extend(args, sp_strv_of("-e", pattern, "--", path_arg, NULL));
	if (rg(args, cwd, 30, &r) < 0)
		return -1;
	*total = tally(head_lines(r.out, 50), paths);

	return 0;
}

/**
 * @brief Steering for a search that matched nothing: the same search
 *        case-insensitive, then in hidden files, then as a literal.
 *
 * @param pattern    The pattern.
 * @param path_arg   Path searched.
 * @param file_glob  Glob, or NULL.
 * @param cwd        Directory ripgrep runs from.
 * @return The hint; NULL when there is none, or with a pending error.
 */

static char *zero_match_probe(const char *pattern, const char *path_arg, const char *file_glob,
			      const char *cwd)
{
	struct sp_strv *paths;
	int64_t total;
	struct sp_match *meta;

	if (probe(sp_strv_of("-i", NULL), pattern, path_arg, file_glob, cwd, &paths, &total) < 0)
		return NULL;
	if (total > 0)
		return sp_fmt("0 exact matches, but %lld case-insensitive match(es) in %zu "
			      "file(s): %s — the pattern's casing may be wrong.",
			      (long long)total, paths->len, paths_note(paths));

	if (probe(sp_strv_of("--hidden", "--no-ignore", NULL), pattern, path_arg, file_glob, cwd,
		  &paths, &total) < 0)
		return NULL;
	if (total > 0)
		return sp_fmt("0 matches in visible files, but %lld match(es) in %zu hidden or "
			      "gitignored file(s): %s — these are excluded by default.",
			      (long long)total, paths->len, paths_note(paths));

	meta = sp_re_search_p("[.\\[\\](){}?*+^$\\\\|]", 0, pattern);
	if (meta) {
		if (probe(sp_strv_of("-F", NULL), pattern, path_arg, file_glob, cwd, &paths,
			  &total) < 0)
			return NULL;
		if (total > 0)
			return sp_fmt("0 regex matches, but %lld literal match(es) in %zu file(s): "
				      "%s — the pattern contains regex metacharacters that "
				      "likely need escaping (or pass a simpler substring).",
				      (long long)total, paths->len, paths_note(paths));
	}

	return NULL;
}

/** @brief One content match. */

struct match_row {
	const char *path;
	int64_t line;
	const char *content;
};

/** @brief The fields of Hermes' SearchResult. */

struct search_fields {
	int64_t total_count;
	const struct sp_vec *matches; /**< struct match_row *; NULL for none. */
	const struct sp_strv *files;  /**< NULL for none. */
	sp_val *counts;               /**< Dict, or NULL. */
	bool truncated;
	const char *limit_reason;
	const char *warning;
	const char *error;
};

/**
 * @brief SearchResult.to_dict(densify=True).
 *
 * @param f  The fields.
 * @return The result dict.
 */

static sp_val *search_dict(const struct search_fields *f)
{
	sp_val *result = spv_dict_of("total_count", spv_int(f->total_count), NULL);
	size_t i;

	if (f->matches && f->matches->len) {
		if (f->matches->len >= 5) {
			struct sp_strv *lines = sp_strv_new();
			const char *current = NULL;

			for (i = 0; i < f->matches->len; i++) {
				struct match_row *m = static_cast<struct match_row*>(f->matches->items[i]);

				if (!current || !sp_streq(m->path, current)) {
					sp_strv_push(lines, m->path);
					current = m->path;
				}
				sp_strv_push(lines, sp_fmt("  %lld: %s", (long long)m->line,
							   sp_rstrip(m->content)));
			}

			spv_set_str(result, "matches_format",
				    "path-grouped: each file path on its own line, followed by "
				    "indented '<line>: <content>' rows for matches in that file");
			spv_set_str(result, "matches_text", sp_join("\n", lines));
		} else {
			sp_val *list = spv_list();

			for (i = 0; i < f->matches->len; i++) {
				struct match_row *m = static_cast<struct match_row*>(f->matches->items[i]);

				spv_append(list, spv_dict_of("path", spv_str(m->path),
							     "line", spv_int(m->line),
							     "content", spv_str(m->content), NULL));
			}
			spv_set(result, "matches", list);
		}
	}

	if (f->files && f->files->len)
		spv_set(result, "files", spv_from_strv(f->files));
	if (spv_truthy(f->counts))
		spv_set(result, "counts", f->counts);
	if (f->truncated)
		spv_set_bool(result, "truncated", true);
	if (f->limit_reason && *f->limit_reason)
		spv_set_str(result, "limit_reason", f->limit_reason);
	if (f->warning && *f->warning)
		spv_set_str(result, "warning", f->warning);
	if (f->error && *f->error)
		spv_set_str(result, "error", f->error);

	return result;
}

/**
 * @brief The non-empty lines of a text.
 *
 * @param text  Text.
 * @return The lines.
 */

static struct sp_strv *nonempty_lines(const char *text)
{
	struct sp_strv *lines = sp_split(text, "\n");
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; i < lines->len; i++)
		if (*lines->items[i])
			sp_strv_push(out, lines->items[i]);

	return out;
}

/**
 * @brief The search of a path that does not exist: its error, with the
 *        similar entries of its directory.
 *
 * @param path_arg  Path as the model gave it.
 * @param resolved  Absolute path.
 * @return The result dict; NULL with a pending error.
 */

static sp_val *search_missing(const char *path_arg, const char *resolved)
{
	struct search_fields f = { 0 };
	char *parent = sp_path_dirname(path_arg);
	char *query = sp_path_basename(path_arg);
	char *host_parent = sp_path_dirname(resolved);
	struct sp_strv *parts = sp_strv_of(sp_fmt("Path not found: %s", path_arg), NULL);

	if (!*parent)
		parent = (char*)".";

	if (sp_fs_is_dir(host_parent) && *query) {
		char *lower_q = sp_lower(query);
		char *prefix = sp_cpslice(lower_q, 0, 3);
		struct sp_strv *entries = sp_fs_listdir(host_parent);
		struct sp_strv *candidates = sp_strv_new();
		size_t i;

		if (!entries)
			return NULL;
		sp_strv_sort(entries);
		for (i = 0; i < entries->len && i < 20; i++) {
			char *entry = sp_lower(entries->items[i]);

			if (sp_contains(entry, lower_q) || sp_contains(lower_q, entry) ||
			    sp_startswith(entry, prefix))
				sp_strv_push(candidates,
					     sp_path_join(parent, entries->items[i], NULL));
		}

		if (candidates->len)
			sp_strv_push(parts, sp_cat("Similar paths: ",
						   sp_join(", ", sp_strv_slice(candidates, 0, 5)),
						   NULL));
	}

	f.error = sp_join(". ", parts);

	return search_dict(&f);
}

/**
 * @brief The search of file names.
 *
 * @param path_arg  Path as the model gave it.
 * @param cwd       Directory ripgrep runs from.
 * @param pattern   Name glob.
 * @param limit     Results returned.
 * @param offset    Results skipped.
 * @return The result dict; NULL with a pending error.
 */

static sp_val *search_names(const char *path_arg, const char *cwd, const char *pattern,
			    int64_t limit, int64_t offset)
{
	struct search_fields f = { 0 };
	const char *glob = sp_contains(pattern, "/") || sp_startswith(pattern, "*")
				   ? pattern : sp_cat("*", pattern, NULL);
	int64_t fetch = limit + offset;
	struct sp_strv *names;
	struct rg_result r;

	if (rg(sp_strv_of("--files", "--sortr=modified", "-g", glob, "--", path_arg, NULL), cwd,
	       TOOLS_SEARCH_TIMEOUT, &r) < 0)
		return NULL;
	names = nonempty_lines(head_lines(r.out, fetch));

	if (!names->len && !r.limit_reason) {
		if (rg(sp_strv_of("--files", "-g", glob, "--", path_arg, NULL), cwd,
		       TOOLS_SEARCH_TIMEOUT, &r) < 0)
			return NULL;
		names = nonempty_lines(head_lines(r.out, fetch));
	}

	f.total_count = (int64_t)names->len;
	f.files = sp_strv_slice(names, offset, offset + limit);
	f.truncated = (int64_t)names->len >= fetch || r.limit_reason;
	f.limit_reason = r.limit_reason;

	return search_dict(&f);
}

/**
 * @brief The search of file contents, in one of its three output modes.
 *
 * @param path_arg     Path as the model gave it.
 * @param cwd          Directory ripgrep runs from.
 * @param pattern      Regular expression.
 * @param file_glob    Glob the files must match, or NULL.
 * @param limit        Results returned.
 * @param offset       Results skipped.
 * @param output_mode  "content", "files_only" or "count".
 * @param context      Lines around each match.
 * @return The result dict; NULL with a pending error.
 */

static sp_val *search_content(const char *path_arg, const char *cwd, const char *pattern,
			      const char *file_glob, int64_t limit, int64_t offset,
			      const char *output_mode, int64_t context)
{
	struct sp_strv *args = sp_strv_of("--line-number", "--no-heading", "--with-filename", NULL);
	struct search_fields f = { 0 };
	struct rg_result r;
	char *first, *note = NULL;
	int64_t fetch;
	sp_val *result;
	bool multiline;
	size_t i;

	multiline = sp_contains(pattern, "\n") ||
		    sp_re_search_p("(?<!\\\\)(?:\\\\\\\\)*\\\\n", 0, pattern);
	if (multiline)
		sp_strv_push(args, "--multiline");
	if (context > 0) {
		sp_strv_push(args, "-C");
		sp_strv_push(args, sp_int_str(context));
	}
	if (file_glob && *file_glob) {
		sp_strv_push(args, "--glob");
		sp_strv_push(args, file_glob);
	}
	if (sp_streq(output_mode, "files_only"))
		sp_strv_push(args, "-l");
	else if (sp_streq(output_mode, "count"))
		sp_strv_push(args, "-c");
	sp_strv_extend(args, sp_strv_of("-e", pattern, "--", path_arg, NULL));

	if (rg(args, cwd, TOOLS_SEARCH_TIMEOUT, &r) < 0)
		return NULL;
	fetch = context > 0 ? limit + offset + 200 : limit + offset;
	r.out = head_lines(r.out, fetch);
	if (multiline)
		note = (char*)"Pattern contains \\n — multiline mode (-U) was enabled automatically so "
		       "the regex can match across line boundaries.";

	sp_partition(r.out, "\n", &first, NULL);
	if (r.code == 2 && !sp_re_match_p(MATCH_RE, 0, first)) {
		char *out = sp_strip(r.out);

		f.error = sp_fmt("Search failed: %s", *out ? out : "Search error");
		result = search_dict(&f);
	} else if (sp_streq(output_mode, "files_only")) {
		struct sp_strv *files = nonempty_lines(r.out);

		f.total_count = (int64_t)files->len;
		f.files = sp_strv_slice(files, offset, offset + limit);
		f.truncated = r.limit_reason;
		f.limit_reason = r.limit_reason;
		f.warning = note;
		result = search_dict(&f);
	} else if (sp_streq(output_mode, "count")) {
		struct sp_strv *lines = sp_split(r.out, "\n");
		sp_val *counts = spv_dict();
		int64_t total = 0, n;
		const char *k;
		sp_val *v;

		for (i = 0; i < lines->len; i++) {
			char *p, *count;

			if (sp_rpartition(lines->items[i], ":", &p, &count) && *p &&
			    sp_isdigit(count) && sp_parse_int(count, &n))
				spv_set_int(counts, p, n);
		}
		SPV_DICT_FOREACH(counts, k, v)
			total += spv_as_int(v, 0);
		(void)k;

		f.total_count = total;
		f.counts = counts;
		f.truncated = r.limit_reason;
		f.limit_reason = r.limit_reason;
		result = search_dict(&f);
	} else {
		struct sp_strv *lines = sp_split(r.out, "\n");
		struct sp_vec *matches = sp_vec_new();
		int64_t total;

		for (i = 0; i < lines->len; i++) {
			const char *line = lines->items[i];
			struct sp_match *m;
			struct match_row *row;
			int64_t n = 0;

			if (!*line || sp_streq(line, "--"))
				continue;

			m = sp_re_match_p(MATCH_RE, 0, line);
			if (!m && context > 0)
				m = sp_re_match_p(CONTEXT_RE, 0, line);
			if (!m)
				continue;

			sp_parse_int(sp_match_group(m, 3), &n);
			row = SP_NEW(struct match_row);
			row->path = sp_cat(sp_or(sp_match_group(m, 1), ""), sp_match_group(m, 2),
					   NULL);
			row->line = n;
			row->content = sp_cpslice(sp_match_group(m, 4), 0, 500);
			sp_vec_push(matches, row);
		}

		total = (int64_t)matches->len;
		f.total_count = total;
		f.matches = sp_vec_slice(matches, offset, offset + limit);
		f.truncated = total > offset + limit || r.limit_reason;
		f.limit_reason = r.limit_reason;
		f.warning = note;
		result = search_dict(&f);
	}

	/* Zero-match steering runs for every output mode alike. */

	if (!spv_truthy(spv_get(result, "error")) && spv_get_int(result, "total_count", -1) == 0 &&
	    !spv_truthy(spv_get(result, "matches")) && !spv_truthy(spv_get(result, "files")) &&
	    !spv_truthy(spv_get(result, "counts"))) {
		char *hint = zero_match_probe(pattern, path_arg, file_glob, cwd);

		if (!hint && sp_err()) {
			if (!sp_err_is(&Exception))
				return NULL;
			sp_err_clear();
		}

		if (hint) {
			const char *warning = spv_get_str(result, "warning");

			spv_set_str(result, "warning", warning && *warning
					      ? sp_fmt("%s %s", warning, hint) : hint);
		}
	}

	return result;
}

/**
 * @brief The search_files tool: ripgrep for content or for file names.
 *
 * ripgrep runs from cwd with path_arg as the model gave it, so results name
 * files the way Hermes' do ("./build/...").
 *
 * @param state     The turn's tool state.
 * @param cwd       Directory ripgrep runs from (the workspace root).
 * @param path_arg  Path to search, as the model gave it.
 * @param resolved  Absolute path the host resolved it to.
 * @param pattern   Regular expression, or file name glob when the target
 *                  is "files".
 * @param opts      Optional arguments; NULL = defaults.
 * @return The JSON the model reads, followed by a hint when results were
 *         truncated; NULL with a pending error.
 * @exception OSError when the directory of a missing path cannot be listed.
 */

char *tools_search(sp_val *state, const char *cwd, const char *path_arg, const char *resolved,
		   const char *pattern, const struct tools_search_opts *opts)
{
	const char *target = opts && opts->target && *opts->target ? opts->target : "content";
	const char *file_glob = opts ? opts->file_glob : NULL;
	const char *output_mode = opts && opts->output_mode ? opts->output_mode : "content";
	int64_t offset, limit, context;
	sp_val *result;
	char *text;

	offset = opts && opts->offset ? coerce_int(opts->offset, 0) : 0;
	if (offset < 0)
		offset = 0;
	limit = opts && opts->limit ? coerce_int(opts->limit, TOOLS_SEARCH_DEFAULT_LIMIT)
				    : TOOLS_SEARCH_DEFAULT_LIMIT;
	if (limit < 1)
		limit = 1;
	context = opts && opts->context ? coerce_int(opts->context, 0) : 0;
	if (context < 0)
		context = 0;
	if (sp_streq(target, "grep"))
		target = "content";
	else if (sp_streq(target, "find"))
		target = "files";

	count_call(state, spv_list_of(7, spv_str("search"), spv_str(pattern), spv_str(target),
				      spv_str(path_arg), spv_str(file_glob ? file_glob : ""),
				      spv_int(limit), spv_int(offset)));

	if (!sp_fs_exists(resolved))
		result = search_missing(path_arg, resolved);
	else if (sp_streq(target, "files"))
		result = search_names(path_arg, cwd, pattern, limit, offset);
	else
		result = search_content(path_arg, cwd, pattern, file_glob, limit, offset,
					output_mode, context);
	if (!result)
		return NULL;

	text = sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);

	if (spv_truthy(spv_get(result, "truncated")))
		text = sp_fmt("%s\n\n[Hint: Results truncated. Use offset=%lld to see more, or "
			      "narrow with a more specific pattern or file_glob.]",
			      text, (long long)(offset + limit));

	return text;
}

/* ----------------------------------------------------------------- lint */

/**
 * @brief Syntax-checks a file after an edit, with the in-process linters.
 *
 * When the file was already broken, only the errors the edit introduced are
 * reported.
 *
 * @param path  Path of the file; its extension picks the linter.
 * @param pre   Content before the edit; NULL for a new file.
 * @param post  Content after the edit.
 * @return A dict: "status" ("ok", "error" or "skipped") with "output"
 *         and/or "message".
 */

sp_val *tools_lint_delta(const char *path, const char *pre, const char *post)
{
	file_helpers_lint_fn linter;
	const char *err = "", *pre_err = "";
	struct sp_strv *pre_lines, *err_lines, *added;
	struct sp_set *known;
	char *ext;
	bool ok, pre_ok;
	size_t i;

	sp_path_splitext(path, NULL, &ext);
	ext = sp_lower(ext);
	linter = file_helpers_linters_inproc(ext);

	if (!linter)
		return spv_dict_of("status", spv_str("skipped"),
				   "message", spv_str(sp_fmt("No linter for %s files", ext)), NULL);

	ok = linter(post, &err);

	if (sp_streq(err, "__SKIP__"))
		return spv_dict_of("status", spv_str("skipped"),
				   "message", spv_str(sp_fmt("No linter available for %s (missing "
							     "dependency)", ext)),
				   NULL);

	if (ok || !pre)
		return spv_dict_of("status", spv_str(ok ? "ok" : "error"),
				   "output", spv_str(ok ? "" : err), NULL);

	pre_ok = linter(pre, &pre_err);

	if (pre_ok || !pre_err || !*pre_err || sp_streq(pre_err, "__SKIP__"))
		return spv_dict_of("status", spv_str("error"), "output", spv_str(err), NULL);

	known = sp_set_new();
	pre_lines = sp_splitlines(pre_err, false);
	for (i = 0; i < pre_lines->len; i++) {
		char *line = sp_strip(pre_lines->items[i]);

		if (*line)
			sp_set_add(known, line);
	}

	added = sp_strv_new();
	err_lines = sp_splitlines(err, false);
	for (i = 0; i < err_lines->len; i++) {
		char *line = sp_strip(err_lines->items[i]);

		if (*line && !sp_set_has(known, line))
			sp_strv_push(added, err_lines->items[i]);
	}

	if (!added->len)
		return spv_dict_of("status", spv_str("error"), "output", spv_str(err),
				   "message", spv_str("Pre-existing lint errors — this edit didn't "
						      "introduce new ones but the file is still "
						      "broken."),
				   NULL);

	return spv_dict_of("status", spv_str("error"),
			   "output", spv_str(sp_cat("New lint errors introduced by this edit "
						    "(pre-existing errors filtered out):\n",
						    sp_join("\n", added), NULL)),
			   NULL);
}

/**
 * @brief Warns when a file changed since this task last read it.
 *
 * @param state     The turn's tool state.
 * @param display   Path as the model gave it.
 * @param resolved  Absolute path.
 * @return The warning, or NULL.
 */

static char *staleness(sp_val *state, const char *display, const char *resolved)
{
	sp_val *read_mtime = spv_get(spv_get(state, "read_timestamps"), resolved);
	double current;

	if (!read_mtime)
		return NULL;

	if (getmtime(resolved, &current) && current != spv_as_float(read_mtime, 0))
		return sp_fmt("Warning: %s was modified since you last read it (external edit or "
			      "concurrent agent). The content you read may be stale. Consider "
			      "re-reading the file to verify before writing.", display);

	return NULL;
}

/**
 * @brief Bookkeeping after a write: stale reads forgotten, new stamps taken.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path written.
 */

static void after_write(sp_val *state, const char *resolved)
{
	double mtime;

	tools_invalidate_path(state, resolved);
	note_write(state, resolved);

	if (getmtime(resolved, &mtime))
		spv_set(spv_get(state, "read_timestamps"), resolved, spv_float(mtime));
}

/* ---------------------------------------------------------------- patch */

/**
 * @brief A unified diff between two versions of a file.
 *
 * @param before  Content before.
 * @param after   Content after.
 * @param label   Path named in the headers, as "a/<label>" and "b/<label>".
 * @return The diff; "" when the versions are equal.
 */

char *tools_unified_diff(const char *before, const char *after, const char *label)
{
	return sp_unified_diff_text(before, after, sp_cat("a/", label, NULL),
				    sp_cat("b/", label, NULL));
}

/**
 * @brief Reads a file as text, its bytes kept as they are.
 *
 * Undecodable bytes travel through unchanged; only content holding a NUL byte
 * is decoded with replacement, a C string being unable to carry the NUL.
 *
 * @param path  File.
 * @return The text; NULL with a pending error.
 */

static char *read_raw(const char *path)
{
	struct sp_bytes *data = sp_fs_read_bytes(path);

	if (!data)
		return NULL;
	if (memchr(data->data, '\0', data->len))
		return sp_utf8_replace((const char *)data->data, data->len);

	return sp_strndup((const char *)data->data, data->len);
}

/**
 * @brief The patch tool in replace mode: swaps old_string for new_string.
 *
 * The diff labels and the messages name the resolved file, whatever form the
 * model wrote; only the repeated-failure hint quotes the path as given.
 *
 * @param state        The turn's tool state.
 * @param display      Path as the model gave it.
 * @param resolved     Absolute path the host resolved it to.
 * @param old_string   Text to find; NULL when the call gave none.
 * @param new_string   Replacement; NULL when the call gave none.
 * @param replace_all  Replace every occurrence instead of requiring one.
 * @param write        Performs the authorised write of the new content.
 * @param ctx          Context of write.
 * @param changed      Receives whether the file changed.
 * @return The JSON the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

char *tools_patch(sp_val *state, const char *display, const char *resolved,
		  const char *old_string, const char *new_string, bool replace_all,
		  tools_write_fn write, void *ctx, bool *changed)
{
	const char *warning;
	sp_val *result, *error;

	*changed = false;

	if (!display || !*display)
		return tools_tool_error("path required", NULL);

	if (!old_string || !new_string)
		return tools_tool_error("old_string and new_string required", NULL);

	warning = check_stale(state, resolved);
	if (!warning)
		warning = staleness(state, display, resolved);

	if (!sp_fs_is_file(resolved)) {
		result = spv_dict_of("success", spv_bool(false),
				     "error", spv_str(sp_fmt("Failed to read file: %s", resolved)),
				     NULL);
	} else {
		struct fuzzy_match_fuzzy_find_and_replace_result r;
		const char *raw = read_raw(resolved);
		const char *content, *new_content;

		if (!raw)
			return NULL;

		content = file_helpers_strip_bom(raw, NULL);
		r = patch_guard_find_and_replace(content, old_string, new_string, replace_all);
		new_content = r.new_content;

		if (r.error || r.match_count == 0) {
			if (fuzzy_match_is_already_applied(content, old_string, new_string)) {
				result = spv_dict_of(
					"success", spv_bool(true), "no_change", spv_bool(true),
					"note", spv_str(sp_fmt("File already contains the target "
							       "text — the edit appears to be "
							       "already applied to %s. No write "
							       "performed; do not re-send this "
							       "patch.", resolved)),
					NULL);
			} else {
				const char *message, *hint;

				message = r.error ? r.error
						  : sp_fmt("Could not find match for old_string "
							   "in %s", resolved);
				hint = fuzzy_match_format_no_match_hint(message, r.match_count,
									old_string, content);
				if (hint)
					message = sp_cat(message, hint, NULL);
				else
					sp_err_clear();

				result = spv_dict_of("success", spv_bool(false),
						     "error", spv_str(message), NULL);
			}
		} else {
			const char *ending = file_helpers_detect_line_ending(content);
			const char *failure;

			if (ending)
				new_content = file_helpers_normalize_line_endings(new_content,
										  ending);

			failure = write(ctx, new_content);
			if (!failure && sp_err())
				return NULL;

			if (failure) {
				result = spv_dict_of("success", spv_bool(false),
						     "error", spv_str(sp_fmt("Failed to write "
									     "changes: %s",
									     failure)),
						     NULL);
			} else {
				result = spv_dict_of(
					"success", spv_bool(true),
					"diff", spv_str(tools_unified_diff(content, new_content,
									   resolved)),
					"files_modified", spv_list_of(1, spv_str(resolved)),
					"lint", tools_lint_delta(resolved, content, new_content),
					NULL);

				if (warning)
					spv_set_str(result, "_warning", warning);

				spv_set_str(result, "resolved_path", resolved);
				after_write(state, resolved);
				spv_pop_key(spv_get(state, "patch_failures"), resolved);
			}
		}
	}

	if (warning)
		spv_set_str(result, "_warning", warning);

	error = spv_get(result, "error");
	if (spv_truthy(error) && sp_contains(spv_to_str(error), "Could not find")) {
		sp_val *counts = spv_get(state, "patch_failures");
		int64_t failures = spv_get_int(counts, resolved, 0) + 1;

		spv_set_int(counts, resolved, failures);

		if (failures >= 3)
			spv_set_str(result, "_hint",
				    sp_fmt("This is failure #%lld patching %s. Stop retrying with "
					   "variations of the same old_string. Either: (1) re-read "
					   "the file fresh to verify current content, (2) use a "
					   "longer / more unique old_string with surrounding "
					   "context lines, or (3) use write_file to replace the "
					   "entire file if the targeted region is hard to anchor.",
					   (long long)failures, sp_repr(display)));
		else if (!sp_contains(spv_to_str(error), "Did you mean one of these sections?"))
			spv_set_str(result, "_hint",
				    "old_string not found. Use read_file to verify the current "
				    "content, or search_files to locate the text.");
	}

	*changed = spv_truthy(spv_get(result, "diff"));

	return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);
}

/* ----------------------------------------------------------- write_file */

/**
 * @brief The first lone surrogate of a text that UTF-8 cannot encode.
 *
 * The range of escaped undecodable bytes (U+DC80 to U+DCFF) is left out.
 *
 * @param content  Text.
 * @return The code point, or 0 when there is none.
 */

static uint32_t lone_surrogate(const char *content)
{
	const char *p = content;

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);

		if ((cp >= 0xD800 && cp <= 0xDC7F) || (cp >= 0xDD00 && cp <= 0xDFFF))
			return cp;
	}

	return 0;
}

/**
 * @brief The write_file tool: replaces a file's whole content.
 *
 * Refuses read_file display text, content that cannot be encoded and
 * structured data that does not parse, before anything is written.
 *
 * @param state     The turn's tool state.
 * @param display   Path as the model gave it.
 * @param resolved  Absolute path the host resolved it to.
 * @param content   New content; NULL when the call gave no string.
 * @param write     Creates the parent directories and writes.
 * @param ctx       Context of write.
 * @param written   Receives whether the file was written.
 * @return The JSON the model reads; NULL with a pending error.
 */

char *tools_write_file(sp_val *state, const char *display, const char *resolved,
		       const char *content, tools_write_fn write, void *ctx, bool *written)
{
	const char *warning, *failure, *pre = NULL;
	file_helpers_lint_fn linter;
	sp_val *result;
	uint32_t surrogate;
	bool dirs_created;
	char *ext;

	*written = false;

	if (!content)
		return tools_tool_error("content must be a string", NULL);

	if (file_helpers_is_internal_file_tool_content(content))
		return tools_tool_error("Refusing to write internal read_file display text as file "
					"content. Strip read_file line-number prefixes or "
					"reconstruct the intended file contents before writing.",
					NULL);

	surrogate = lone_surrogate(content);
	if (surrogate)
		return sp_json_dumps_ex(
			spv_dict_of("bytes_written", spv_int(0), "dirs_created", spv_bool(false),
				    "error", spv_str(sp_fmt("Refusing to write '%s': content "
							    "contains a lone surrogate character "
							    "('\\u%04x') that cannot be encoded as "
							    "UTF-8. The file was NOT created or "
							    "modified.", display, surrogate)),
				    NULL),
			SP_JSON_UNICODE, -1);

	sp_path_splitext(resolved, NULL, &ext);
	ext = sp_lower(ext);

	if (sp_set_has(file_helpers_fail_closed_inproc_exts(), ext)) {
		const char *err = "";

		linter = file_helpers_linters_inproc(ext);
		if (!linter(content, &err) && !sp_streq(err, "__SKIP__"))
			return sp_json_dumps_ex(
				spv_dict_of("bytes_written", spv_int(0),
					    "dirs_created", spv_bool(false),
					    "error", spv_str(sp_fmt(
						    "Refusing to write '%s': candidate content "
						    "fails %s syntax validation (%s). The file was "
						    "NOT created or modified. Fix the content and "
						    "retry.", display, ext, err)),
					    NULL),
				SP_JSON_UNICODE, -1);
	}

	warning = check_stale(state, resolved);
	if (!warning)
		warning = staleness(state, display, resolved);

	if (sp_fs_is_file(resolved)) {
		pre = sp_fs_read_text_ex(resolved, SP_DECODE_REPLACE, true);
		if (!pre) {
			if (!sp_err_is(&OSError))
				return NULL;
			sp_err_clear();
		}

		if (pre && sp_streq(file_helpers_detect_line_ending(pre), "\r\n"))
			content = file_helpers_normalize_line_endings(content, "\r\n");
	}

	/* "Parent dirs ensured": true for any path with a directory part. */

	dirs_created = *sp_path_dirname(resolved) != '\0';
	failure = write(ctx, content);
	if (!failure && sp_err())
		return NULL;

	if (failure) {
		result = spv_dict_of("bytes_written", spv_int(0), "dirs_created", spv_bool(false),
				     "error", spv_str(failure), NULL);

		if (warning)
			spv_set_str(result, "_warning", warning);
	} else {
		result = spv_dict_of("bytes_written", spv_int((int64_t)strlen(content)),
				     "dirs_created", spv_bool(dirs_created),
				     "verified", spv_bool(true),
				     "lint", tools_lint_delta(resolved, pre, content), NULL);

		if (warning)
			spv_set_str(result, "_warning", warning);

		spv_set_str(result, "resolved_path", resolved);
		spv_set(result, "files_modified", spv_list_of(1, spv_str(resolved)));
		after_write(state, resolved);
	}

	*written = !failure;

	return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);
}

/* ------------------------------------------------------------- terminal */

/**
 * @brief The JSON a terminal call returns, from its output-shaping steps.
 *
 * The head/tail cut is made inside the session script; this applies the
 * rest in Hermes' order: ANSI strip, strip, exit-code interpretation, then a
 * failure or masked-success hint.
 *
 * @param command      Command as the model wrote it.
 * @param output       What it printed; NULL reads as "".
 * @param exit_code    An int value, or NULL when there is none.
 * @param error        Error reported instead of an interpretation, or NULL.
 * @param cwd_changed  Directory the session moved to, or NULL.
 * @return The JSON text.
 */

char *tools_terminal_result(const char *command, const char *output, const sp_val *exit_code,
			    const char *error, const char *cwd_changed)
{
	sp_val *result;

	output = output && *output ? sp_strip(ansi_strip_strip_ansi(output)) : "";
	result = spv_dict_of("output", spv_str(output), "exit_code", spv_copy(exit_code),
			     "error", spv_str(error), NULL);

	if (cwd_changed && *cwd_changed)
		spv_set_str(result, "cwd", cwd_changed);

	if (exit_code && !error) {
		int64_t code = spv_as_int(exit_code, 0);
		const char *note = exit_codes_interpret_exit_code(command, code);

		if (note) {
			spv_set_str(result, "exit_code_meaning", note);
		} else {
			const char *hint;

			if (code != 0)
				hint = terminal_hints_annotate_failure(command, code, output);
			else
				hint = terminal_hints_annotate_masked_success(command, output);

			if (hint)
				spv_set_str(result, "hint", hint);
		}
	}

	return sp_json_dumps_ex(result, SP_JSON_UNICODE, -1);
}

/**
 * @brief The timeout of a terminal call, in seconds.
 *
 * @param value  The call's "timeout" argument, of any kind; None, "" and a
 *               value that is not a number give the default.
 * @return An int of at least 1; NULL when it exceeds
 *         TOOLS_TERMINAL_MAX_TIMEOUT.
 */

sp_val *tools_terminal_timeout(const sp_val *value)
{
	int64_t timeout = TOOLS_TERMINAL_DEFAULT_TIMEOUT;

	if (value && !(spv_is_str(value) && !*spv_as_str(value)))
		timeout = coerce_int(value, TOOLS_TERMINAL_DEFAULT_TIMEOUT);

	if (timeout > TOOLS_TERMINAL_MAX_TIMEOUT)
		return NULL;

	return spv_int(timeout < 1 ? 1 : timeout);
}

/**
 * @brief Refuses a workdir that does not look like a path.
 *
 * An allowlist of characters, so no shell metacharacter reaches the `cd`
 * even before it is quoted.
 *
 * @param workdir  Directory the call asked to run in.
 * @return NULL when acceptable, else the refusal naming the character.
 */

char *tools_workdir_refusal(const char *workdir)
{
	const char *p = workdir;

	while (*p) {
		const char *start = p;
		uint32_t cp = sp_utf8_next(&p);
		char *ch = sp_strndup(start, (size_t)(p - start));

		if (cp < 32 || cp == 127 ||
		    !(sp_isalnum(ch) || (cp < 128 && strchr(WORKDIR_SAFE_ASCII, (int)cp))))
			return sp_fmt("Blocked: workdir contains disallowed character %s. Use a "
				      "simple filesystem path without shell metacharacters.",
				      sp_repr(ch));
	}

	return NULL;
}

/**
 * @brief The terminal's answer to a call refused before it runs.
 *
 * @param error  The refusal.
 * @return The JSON text, with exit code -1 and status "blocked".
 */

char *tools_terminal_blocked(const char *error)
{
	return sp_json_dumps_ex(spv_dict_of("output", spv_str(""), "exit_code", spv_int(-1),
					    "error", spv_str(error), "status", spv_str("blocked"),
					    NULL),
				SP_JSON_UNICODE, -1);
}

/**
 * @brief Quotes a directory for `cd`, with `~` and `~/...` still expanded.
 *
 * @param cwd  Directory as recorded or as given.
 * @return The shell word.
 */

const char *tools_quote_cwd_for_cd(const char *cwd)
{
	if (sp_streq(cwd, "~"))
		return cwd;

	if (sp_streq(cwd, "~/"))
		return "$HOME";

	if (sp_startswith(cwd, "~/"))
		return sp_cat("$HOME/", sp_shlex_quote(cwd + 2), NULL);

	return sp_shlex_quote(cwd);
}

/**
 * @brief Whether a directory exists and can be entered.
 *
 * @param path  Directory.
 * @return true when it can.
 */

static bool enterable(const char *path)
{
	return sp_fs_is_dir(path) && sp_fs_access(path, X_OK);
}

/**
 * @brief A directory, or its nearest ancestor that can be entered.
 *
 * Where the shell starts: the directory the last command finished in, or
 * above it once that directory has been deleted. A relative workdir is
 * resolved from here.
 *
 * @param path  Absolute directory.
 * @return path, an ancestor of it, or the temporary directory when none
 *         can be entered.
 */

const char *tools_usable_dir(const char *path)
{
	char *parent;

	if (enterable(path))
		return path;

	parent = sp_path_dirname(path);
	while (*parent) {
		char *up;

		if (enterable(parent))
			return parent;

		up = sp_path_dirname(parent);
		if (sp_streq(up, parent))
			break;
		parent = up;
	}

	return sp_fs_gettempdir();
}

/**
 * @brief The sandboxed script that runs a command in the carried-over session.
 *
 * The command runs in an inner shell under `timeout`, so a timeout keeps the
 * partial output. The script prints the state header between two
 * TOOLS_MARK lines before the output, so the sandbox's own output cap can
 * never cut the state off.
 *
 * @param command  Command as the model wrote it.
 * @param cwd      What the command's `cd` enters, as given; NULL = ".".
 * @param exports  `declare -x` lines of the previous command; "" for none.
 * @param timeout  Seconds the command may run.
 * @param start    Where the shell starts, which a relative cwd is resolved
 *                 from; NULL to stay where the sandbox starts.
 * @return The script.
 */

char *tools_session_script(const char *command, const char *cwd, const char *exports,
			   int64_t timeout, const char *start)
{
	char *escaped = sp_replace(command, "'", "'\\''");
	char *tag = sp_cat("__SPEAR_INNER_", sp_token_hex(8), NULL);
	char *snap_tag = sp_cat("__SPEAR_SNAP_", sp_token_hex(8), NULL);
	int head = (int)(TOOLS_MAX_OUTPUT_CHARS * 0.4);
	int tail = TOOLS_MAX_OUTPUT_CHARS - head;
	struct sp_strv *s = sp_strv_new();

	/*
	 * The command runs exactly as Hermes runs it: `bash -c <wrapper>`,
	 * non-login, with `eval` on the wrapper's line 5, so that bash's own
	 * diagnostics read "/usr/bin/bash: line 5: ..." as Hermes' do. Line by
	 * line: the session snapshot (exports carried over), sourced; AI_AGENT
	 * and HERMES_AGENT; GIT_PAGER and PAGER; the session cwd; the command.
	 */

	sp_strv_push(s, "__SPEAR_D=$(mktemp -d)");
	sp_strv_push(s, sp_fmt("cat > \"$__SPEAR_D/snap\" <<'%s'", snap_tag));
	if (exports && *exports)
		sp_strv_push(s, exports);
	sp_strv_push(s, snap_tag);
	sp_strv_push(s, sp_fmt("cat > \"$__SPEAR_D/inner\" <<'%s'", tag));
	sp_strv_push(s, "source \"$__SPEAR_D/snap\" >/dev/null 2>&1 || true");
	sp_strv_push(s, "export AI_AGENT=\"${AI_AGENT:-hermes-agent}\" "
			"HERMES_AGENT=\"${HERMES_AGENT:-true}\"");
	sp_strv_push(s, "export GIT_PAGER=\"${GIT_PAGER:-cat}\" PAGER=\"${PAGER:-cat}\"");
	sp_strv_push(s, sp_fmt("builtin cd -- %s || exit 126",
			       cwd && *cwd ? tools_quote_cwd_for_cd(cwd) : "."));
	sp_strv_push(s, sp_fmt("eval '%s'", escaped));
	sp_strv_push(s, "__spear_ec=$?");
	sp_strv_push(s, "pwd -P > \"$__SPEAR_D/cwd\"");
	sp_strv_push(s, "export -p > \"$__SPEAR_D/env\"");
	sp_strv_push(s, "exit $__spear_ec");
	sp_strv_push(s, tag);
	sp_strv_push(s, "export __SPEAR_D");
	if (start && *start)
		sp_strv_push(s, sp_fmt("builtin cd -- %s 2>/dev/null", sp_shlex_quote(start)));
	sp_strv_push(s, sp_fmt("timeout -k 2 %lld \"$(command -v bash)\" -c "
			       "\"$(cat \"$__SPEAR_D/inner\")\" > \"$__SPEAR_D/out\" "
			       "2>&1 < /dev/null", (long long)timeout));
	sp_strv_push(s, "__spear_ec=$?");
	sp_strv_push(s, "__spear_size=$(wc -c < \"$__SPEAR_D/out\")");
	sp_strv_push(s, "printf '%s\\n' '" TOOLS_MARK "'");
	sp_strv_push(s, "printf 'exit %s\\nsize %s\\n' \"$__spear_ec\" \"$__spear_size\"");
	sp_strv_push(s, "printf 'cwd %s\\n' \"$(cat \"$__SPEAR_D/cwd\" 2>/dev/null)\"");
	sp_strv_push(s, "cat \"$__SPEAR_D/env\" 2>/dev/null");
	sp_strv_push(s, "printf '%s\\n' '" TOOLS_MARK "'");
	sp_strv_push(s, sp_fmt("if [ \"$__spear_size\" -gt %d ]; then", TOOLS_MAX_OUTPUT_CHARS));
	sp_strv_push(s, sp_fmt("  head -c %d \"$__SPEAR_D/out\"; printf '%%s' '" TOOLS_MARK "'; "
			       "tail -c %d \"$__SPEAR_D/out\"", head, tail));
	sp_strv_push(s, "else cat \"$__SPEAR_D/out\"; fi");
	sp_strv_push(s, "exit $__spear_ec");

	return sp_join("\n", s);
}

/**
 * @brief Reads back what a session script printed.
 *
 * @param text  Output of the script; NULL reads as "".
 * @return The parsed session; NULL when the output does not carry a
 *         complete state header.
 */

struct tools_parse_session_result *tools_parse_session(const char *text)
{
	const char *mark_nl = TOOLS_MARK "\n";
	struct tools_parse_session_result *r;
	struct sp_strv *lines, *exports;
	char *header, *body;
	sp_val *fields;
	int64_t code, size;
	size_t i;

	if (!text || !sp_startswith(text, mark_nl))
		return NULL;

	if (!sp_partition(text + strlen(mark_nl), mark_nl, &header, &body))
		return NULL;

	lines = sp_split(header, "\n");
	fields = spv_dict();
	for (i = 0; i < lines->len && i < 3; i++) {
		char *k, *v;

		if (sp_partition(lines->items[i], " ", &k, &v))
			spv_set_str(fields, k, v);
	}

	exports = sp_strv_new();
	for (i = 3; i < lines->len; i++)
		if (sp_startswith(lines->items[i], "declare -x ") &&
		    !sp_re_match_p(SESSION_VARS, 0, lines->items[i]))
			sp_strv_push(exports, lines->items[i]);

	if (!sp_parse_int(spv_str_or(spv_get(fields, "exit"), ""), &code) ||
	    !sp_parse_int(spv_str_or(spv_get(fields, "size"), "0"), &size))
		return NULL;

	if (sp_contains(body, TOOLS_MARK)) {
		char *head, *tail;
		int64_t omitted;

		sp_partition(body, TOOLS_MARK, &head, &tail);
		omitted = size - (int64_t)sp_cplen(head) - (int64_t)sp_cplen(tail);
		body = sp_fmt("%s\n\n... [OUTPUT TRUNCATED - %s chars omitted out of %s total] "
			      "...\n\n%s", head, sp_thousands(omitted), sp_thousands(size), tail);
	}

	r = SP_NEW(struct tools_parse_session_result);
	r->code = code;
	r->size = size;
	r->cwd = sp_strip(spv_str_or(spv_get(fields, "cwd"), ""));
	r->exports = sp_join("\n", exports);
	r->output = body;

	return r;
}

/**
 * @brief os.path.realpath, which never fails: an unreadable link leaves the
 *        normalised absolute path.
 *
 * @param path  Path to resolve.
 * @return The canonical path.
 */

static char *realpath_quiet(const char *path)
{
	char *real = sp_path_realpath(path);

	if (!real) {
		sp_err_clear();
		real = sp_path_abspath(path);
	}

	return real;
}

/**
 * @brief Turns a command's outcome into the terminal tool's answer.
 *
 * The session keeps two directories: "cwd", the one later commands enter,
 * and "last", the one the last command finished in. A command given a
 * workdir moves only "last": the override is for that command alone.
 *
 * @param command    Command as the model wrote it.
 * @param outcome    What the host's sandbox reported.
 * @param session    The shell session dict of the tool state, updated.
 * @param root       Workspace root.
 * @param timeout    Seconds the command was given.
 * @param workdir    The call's workdir, or NULL.
 * @param exit_code  Receives the exit code reported to the model.
 * @param timed_out  Receives whether the command timed out.
 * @return The JSON the model reads.
 */

char *tools_terminal_from_outcome(const char *command, const struct command_outcome *outcome,
				  sp_val *session, const char *root, int64_t timeout,
				  const char *workdir, int64_t *exit_code, bool *timed_out)
{
	struct tools_parse_session_result *parsed;
	const char *output, *before, *moved = NULL;
	int64_t code;

	*exit_code = -1;
	*timed_out = false;

	if (sp_streq(outcome->status, "denied"))
		return sp_json_dumps_ex(
			spv_dict_of("output", spv_str(""), "exit_code", spv_int(-1),
				    "error", spv_str(outcome->summary && *outcome->summary
						     ? outcome->summary : "refused"),
				    "status", spv_str("blocked"), NULL),
			SP_JSON_UNICODE, -1);

	if (sp_streq(outcome->status, "cancelled")) {
		*exit_code = 130;

		return tools_terminal_result(command, "[Command interrupted]", spv_int(130), NULL,
					     NULL);
	}

	parsed = tools_parse_session(outcome->output);

	if (!parsed) {
		/*
		 * The sandbox itself ended the run (its own limit, or a failure
		 * to start): Hermes' outer backstop answers the same way.
		 */

		if (sp_streq(outcome->status, "timeout")) {
			*exit_code = 124;
			*timed_out = true;

			return tools_terminal_result(command,
						     sp_fmt("[Command timed out after %llds]",
							    (long long)timeout),
						     spv_int(124), NULL, NULL);
		}

		return sp_json_dumps_ex(
			spv_dict_of("output", spv_str(sp_strip(outcome->output ? outcome->output
									       : "")),
				    "exit_code", spv_int(-1),
				    "error", spv_str(sp_fmt("Command execution failed: %s",
							    outcome->summary && *outcome->summary
							    ? outcome->summary : "no result")),
				    NULL),
			SP_JSON_UNICODE, -1);
	}

	code = parsed->code;
	output = parsed->output;
	*timed_out = code == 124 || code == 137;

	if (*timed_out) {
		code = 124;
		output = sp_lstrip_chars(sp_fmt("%s\n[Command timed out after %llds]", output,
						(long long)timeout),
					 "\n");
	}

	/*
	 * The directory the command was sent to, as Hermes compares it: a
	 * relative workdir is taken from Hermes' own process directory, the
	 * workspace root.
	 */

	if (workdir && *workdir)
		before = sp_path_join(root, workdir, NULL);
	else if (spv_truthy(spv_get(session, "cwd")))
		before = spv_as_str(spv_get(session, "cwd"));
	else
		before = root;

	if (*parsed->cwd && !*timed_out) {
		spv_set_str(session, "env", parsed->exports);
		spv_set_str(session, "last", parsed->cwd);

		if (!workdir || !*workdir)
			spv_set_str(session, "cwd", parsed->cwd);

		if (!sp_streq(realpath_quiet(parsed->cwd), realpath_quiet(before)))
			moved = parsed->cwd;
	}

	*exit_code = code;

	return tools_terminal_result(command, output, spv_int(code), NULL, moved);
}

/* ------------------------------------------------------------ workspace */

/**
 * @brief Adds one to a count of a dict.
 *
 * @param counts  Dict of int counts.
 * @param key     Count to increase.
 */

static void bump(sp_val *counts, const char *key)
{
	spv_set_int(counts, key, spv_get_int(counts, key, 0) + 1);
}

/**
 * @brief Reads `git status --porcelain=2 --branch` into branch facts and counts.
 *
 * @param porcelain  Output of the command.
 * @param counts     Receives the dict of "staged", "modified", "untracked"
 *                   and "conflicts" counts.
 * @return The dict of "head", "upstream", "ahead" and "behind", as present.
 */

static sp_val *parse_status(const char *porcelain, sp_val **counts)
{
	struct sp_strv *lines = sp_splitlines(porcelain, false);
	sp_val *branch = spv_dict();
	size_t i;

	*counts = spv_dict_of("staged", spv_int(0), "modified", spv_int(0),
			      "untracked", spv_int(0), "conflicts", spv_int(0), NULL);

	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		struct sp_strv *parts;

		if (sp_startswith(line, "# branch.head")) {
			parts = sp_split_n(line, NULL, 2);
			spv_set_str(branch, "head", parts->items[parts->len - 1]);
		} else if (sp_startswith(line, "# branch.upstream")) {
			parts = sp_split_n(line, NULL, 2);
			spv_set_str(branch, "upstream", parts->items[parts->len - 1]);
		} else if (sp_startswith(line, "# branch.ab")) {
			parts = sp_split(line, NULL);
			if (parts->len >= 4) {
				spv_set_str(branch, "ahead",
					    sp_lstrip_chars(parts->items[2], "+"));
				spv_set_str(branch, "behind",
					    sp_lstrip_chars(parts->items[3], "-"));
			}
		} else if (sp_startswith(line, "1 ") || sp_startswith(line, "2 ")) {
			const char *xy;

			parts = sp_split_n(line, NULL, 2);
			xy = parts->len > 1 ? parts->items[1] : "";
			if (xy[0] && xy[0] != '.')
				bump(*counts, "staged");
			if (xy[0] && xy[1] && xy[1] != '.')
				bump(*counts, "modified");
		} else if (sp_startswith(line, "u ")) {
			bump(*counts, "conflicts");
		} else if (sp_startswith(line, "? ")) {
			bump(*counts, "untracked");
		}
	}

	return branch;
}

/**
 * @brief Runs git in a directory.
 *
 * @param root  Directory given to `git -C`.
 * @param args  git's arguments.
 * @return Its stripped output; "" when it fails or cannot run.
 */

static char *git(const char *root, struct sp_strv *args)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_strv *argv = sp_strv_of("git", "-C", root, NULL);
	struct sp_proc_result *done;

	sp_strv_extend(argv, args);
	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	opts.timeout = 5;
	done = sp_proc_run(argv, &opts);
	if (!done) {
		sp_err_clear();

		return (char*)"";
	}
	if (done->timed_out || done->returncode != 0)
		return (char*)"";

	return sp_strip(done->out);
}

/**
 * @brief The workspace lines of the system prompt, from git.
 *
 * Root, branch and upstream, linked worktree, status counts and the last
 * three commits, as a snapshot taken when the session starts.
 *
 * @param cwd  Directory of the session.
 * @return The block; "" outside a git work tree.
 */

char *tools_workspace_block(const char *cwd)
{
	static const char *const labels[] = { "staged", "modified", "untracked", "conflicts" };
	char *root = git(cwd, sp_strv_of("rev-parse", "--show-toplevel", NULL));
	struct sp_strv *lines, *dirty;
	char *head, *git_dir, *common_dir, *recent;
	sp_val *branch, *counts;
	size_t i;

	if (!*root)
		return (char*)"";

	lines = sp_strv_of("Workspace (snapshot at session start — re-check with `git` before "
			   "acting on it):", sp_fmt("- Root: %s", root), NULL);
	branch = parse_status(git(root, sp_strv_of("status", "--porcelain=2", "--branch", NULL)),
			      &counts);
	head = (char *)spv_str_or(spv_get(branch, "head"), "");

	if (*head && !sp_streq(head, "(detached)")) {
		char *line = sp_fmt("- Branch: %s", head);
		const char *upstream = spv_get_str(branch, "upstream");

		if (upstream && *upstream) {
			const char *ahead = spv_str_or(spv_get(branch, "ahead"), "0");
			const char *behind = spv_str_or(spv_get(branch, "behind"), "0");

			line = sp_fmt("%s → %s", line, upstream);
			if (!sp_streq(ahead, "0") || !sp_streq(behind, "0"))
				line = sp_fmt("%s (ahead %s, behind %s)", line, ahead, behind);
		}

		sp_strv_push(lines, line);
	} else if (sp_streq(head, "(detached)")) {
		sp_strv_push(lines, "- Branch: (detached HEAD)");
	}

	git_dir = git(root, sp_strv_of("rev-parse", "--git-dir", NULL));
	common_dir = git(root, sp_strv_of("rev-parse", "--git-common-dir", NULL));

	if (*git_dir && *common_dir &&
	    !sp_streq(realpath_quiet(sp_path_join(root, git_dir, NULL)),
		      realpath_quiet(sp_path_join(root, common_dir, NULL))))
		sp_strv_push(lines, "- Worktree: linked (git state shared with primary tree)");

	dirty = sp_strv_new();
	for (i = 0; i < SP_ARRAY_LEN(labels); i++) {
		int64_t n = spv_get_int(counts, labels[i], 0);

		if (n)
			sp_strv_push(dirty, sp_fmt("%lld %s", (long long)n, labels[i]));
	}
	sp_strv_push(lines, sp_fmt("- Status: %s", dirty->len ? sp_join(", ", dirty) : "clean"));

	recent = git(root, sp_strv_of("log", "-3", "--pretty=%h %s", NULL));
	if (*recent) {
		struct sp_strv *commits = sp_splitlines(recent, false);

		sp_strv_push(lines, "- Recent commits:");
		for (i = 0; i < commits->len; i++)
			sp_strv_push(lines, sp_fmt("    %s", commits->items[i]));
	}

	return sp_join("\n", lines);
}
