/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Tracks repeated observations across tools, for advisory reasoning.
 *
 * Equivalent unchanged reads and searches may indicate circling, but a
 * re-read can be legitimate: the coding runtime never refuses a read merely
 * because this ledger has seen it before.
 */

#include <client/harness/observation_ledger.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#define SHELL_SYNTAX "[|;&<>`$(){}\\n]"
#define SED_RANGE "^(\\d+)(?:,(\\d+|\\$))?p$"
#define GREP_MEANING "ivwxFEPr"

/**
 * @brief How many times one turn may be sent back to the evidence it already holds.
 *
 * Read once from SPEAR_EVIDENCE_REDIRECTS, 2 by default; 0 disables the
 * redirect. Any integer is a valid result: test sp_err() after the first
 * call.
 *
 * @return The configured number of redirects.
 * @exception ValueError when the variable is not an integer.
 */

int64_t observation_ledger_redirects(void)
{
	static bool known;
	static int64_t redirects;
	int64_t value;

	if (known)
		return redirects;

	value = sp_to_int(sp_env_get("SPEAR_EVIDENCE_REDIRECTS", "2"));

	if (sp_err())
		return -1;

	redirects = value;
	known = true;

	return redirects;
}

/**
 * @brief Number of lines of a file.
 *
 * @param path  The file.
 * @return The count; 0 when the file cannot be read.
 */

static int64_t lines(const char *path)
{
	struct sp_bytes *data = sp_fs_read_bytes(path);
	int64_t count = 0;
	size_t i;

	if (!data) {
		sp_err_clear();

		return 0;
	}

	for (i = 0; i < data->len; i++) {
		if (data->data[i] == '\n')
			count++;
	}

	if (data->len && data->data[data->len - 1] != '\n')
		count++;

	return count;
}

/**
 * @brief What tells one state of a target from the next.
 *
 * @param path  The target.
 * @return [size, mtime_ns] for a file, "dir" for anything else that exists;
 *         NULL when the target does not exist.
 */

static sp_val *state(const char *path)
{
	struct sp_stat status;

	if (sp_fs_stat(path, &status) < 0) {
		sp_err_clear();

		return NULL;
	}

	if (!sp_fs_is_file(path))
		return spv_str("dir");

	return spv_list_of(2, spv_int(status.size), spv_int(status.mtime_ns));
}

/**
 * @brief The canonical form of a path, or the path itself when it has none.
 *
 * @param path  The path.
 * @return The resolved path.
 */

static const char *real(const char *path)
{
	const char *resolved = sp_path_realpath(path);

	if (!resolved) {
		sp_err_clear();

		return path;
	}

	return resolved;
}

/**
 * @brief The key of a read of some lines of a file.
 *
 * @param path     The file.
 * @param start    First line read.
 * @param to_end   The read runs to the end of the file.
 * @param end      Last line read, when not to_end.
 * @return The key; NULL when the target is not a file.
 */

static sp_val *span(const char *path, int64_t start, bool to_end, int64_t end)
{
	sp_val *found = state(path);
	int64_t total;

	if (!found || spv_is_str(found))
		return NULL;

	total = lines(path);

	return spv_list_of(5, spv_str("lines"), spv_str(real(path)), found,
			   spv_int(start > 1 ? start : 1),
			   spv_int(to_end ? total : (end < total ? end : total)));
}

/**
 * @brief The distinct characters of a string, in code point order.
 *
 * @param text  The string.
 * @return The characters, each once.
 */

static char *sorted_chars(const char *text)
{
	struct sp_strv *chars = sp_strv_new();
	const char *p = text ? text : "";

	while (*p) {
		const char *begin = p;

		sp_utf8_next(&p);
		sp_strv_push(chars, sp_strndup(begin, (size_t)(p - begin)));
	}

	chars = sp_strv_unique(chars);
	sp_strv_sort(chars);

	return sp_join("", chars);
}

/**
 * @brief The key of a search of a target.
 *
 * A directory is as stale as the workspace's last change; a file as its own
 * size and modification time.
 *
 * @param pattern     What is searched for.
 * @param path        The file or directory searched.
 * @param flags       Characters that change the search's meaning.
 * @param generation  The ledger's change generation.
 * @return The key; NULL when the target does not exist.
 */

static sp_val *search(const char *pattern, const char *path, const char *flags,
		      int64_t generation)
{
	sp_val *found = state(path);

	if (!found)
		return NULL;

	return spv_list_of(5, spv_str("search"), spv_str(pattern), spv_str(real(path)),
			   spv_str(sorted_chars(flags)),
			   spv_is_str(found) ? spv_int(generation) : found);
}

/**
 * @brief A command's path, from the directory the command runs in.
 *
 * @param cwd   Directory the command runs in.
 * @param path  Path as the command wrote it.
 * @return The path, absolute when cwd is.
 */

static const char *at(const char *cwd, const char *path)
{
	return sp_path_isabs(path) ? path : sp_path_join(cwd, path, NULL);
}

/**
 * @brief The observations a terminal command would make.
 *
 * @param command     The command line.
 * @param cwd         Directory the command runs in.
 * @param generation  The ledger's change generation.
 * @return A list of keys; NULL when the command is not a plain read of
 *         existing targets.
 */

static sp_val *terminal(const char *command, const char *cwd, int64_t generation)
{
	struct sp_strv *words, *args;
	const char *program;
	sp_val *keys = spv_list();
	sp_val *key;
	size_t i;

	if (sp_empty(command) || sp_re_search_p(SHELL_SYNTAX, 0, command))
		return NULL;

	words = sp_shlex_split(command);

	if (!words) {
		sp_err_clear();

		return NULL;
	}

	if (!words->len)
		return NULL;

	program = sp_path_basename(words->items[0]);
	args = sp_strv_slice(words, 1, SP_END);

	if (sp_streq(program, "cat") || sp_streq(program, "nl")) {
		for (i = 0; i < args->len; i++) {
			const char *word = args->items[i];

			if (sp_startswith(word, "-") && !sp_streq(word, "-n") &&
			    !sp_streq(word, "-b") && !sp_streq(word, "-ba") &&
			    !sp_streq(word, "--"))
				return NULL;
		}

		for (i = 0; i < args->len; i++) {
			if (!sp_startswith(args->items[i], "-"))
				spv_append(keys, span(at(cwd, args->items[i]), 1, true, 0));
		}
	} else if (sp_streq(program, "sed") && args->len == 3 && sp_streq(args->items[0], "-n")) {
		struct sp_match *match = sp_re_match_p(SED_RANGE, 0, args->items[1]);
		const char *last;
		int64_t start, end = 0;
		bool to_end;

		if (!match)
			return NULL;

		if (!sp_parse_int(sp_match_group(match, 1), &start))
			return NULL;

		last = sp_match_group(match, 2);
		to_end = sp_streq(last, "$");

		if (!to_end) {
			if (sp_empty(last))
				end = start;
			else if (!sp_parse_int(last, &end))
				return NULL;
		}

		spv_append(keys, span(at(cwd, args->items[2]), start, to_end, end));
	} else if (sp_streq(program, "head")) {
		struct sp_strv *rest = sp_strv_copy(args);
		int64_t count = 10;

		if (rest->len && sp_re_fullmatch_p("-\\d+", 0, rest->items[0])) {
			if (!sp_parse_int(rest->items[0] + 1, &count))
				return NULL;

			rest = sp_strv_slice(rest, 1, SP_END);
		} else if (rest->len > 1 && sp_streq(rest->items[0], "-n") &&
			   sp_isdigit(rest->items[1])) {
			if (!sp_parse_int(rest->items[1], &count))
				return NULL;

			rest = sp_strv_slice(rest, 2, SP_END);
		}

		if (!rest->len)
			return NULL;

		for (i = 0; i < rest->len; i++) {
			if (sp_startswith(rest->items[i], "-"))
				return NULL;
		}

		for (i = 0; i < rest->len; i++)
			spv_append(keys, span(at(cwd, rest->items[i]), 1, false, count));
	} else if (sp_streq(program, "grep") || sp_streq(program, "rg") ||
		   sp_streq(program, "egrep") || sp_streq(program, "fgrep")) {
		struct sp_buf *flags = sp_buf_new();
		struct sp_strv *operands = sp_strv_new();

		for (i = 0; i < args->len; i++) {
			const char *word = args->items[i];

			if (sp_startswith(word, "--"))
				return NULL;

			if (sp_startswith(word, "-") && !operands->len) {
				const char *c;

				for (c = word + 1; *c; c++) {
					if (strchr(GREP_MEANING, *c))
						sp_buf_addc(flags, *c);
				}
			} else {
				sp_strv_push(operands, word);
			}
		}

		if (operands->len < 2)
			return NULL;

		for (i = 1; i < operands->len; i++)
			spv_append(keys, search(operands->items[0], at(cwd, operands->items[i]),
						sp_buf_str(flags), generation));
	} else {
		return NULL;
	}

	if (!spv_len(keys))
		return NULL;

	SPV_LIST_FOREACH(keys, key) {
		if (!key)
			return NULL;
	}

	return keys;
}

/**
 * @brief An argument as text, the way a call that omits it reads.
 *
 * @param arguments  The call's arguments.
 * @param name       Name of the argument.
 * @param dflt       Text of a missing or empty argument.
 * @return The text.
 */

static const char *text_arg(const sp_val *arguments, const char *name, const char *dflt)
{
	const sp_val *value = spv_get(arguments, name);

	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief An argument as an integer.
 *
 * @param arguments  The call's arguments.
 * @param name       Name of the argument.
 * @param dflt       Value of a missing or zero argument.
 * @param out        Receives the integer.
 * @return false when the argument has no integer value.
 */

static bool int_arg(const sp_val *arguments, const char *name, int64_t dflt, int64_t *out)
{
	const sp_val *value = spv_get(arguments, name);

	if (!spv_truthy(value)) {
		*out = dflt;

		return true;
	}

	if (spv_is_bool(value) || spv_is_int(value)) {
		*out = spv_as_int(value, dflt);

		return true;
	}

	if (spv_is_float(value)) {
		*out = (int64_t)spv_as_float(value, 0);

		return true;
	}

	if (spv_is_str(value))
		return sp_parse_int(spv_as_str(value), out);

	return false;
}

/**
 * @brief The observations one call would make.
 *
 * Understands read_file, search_files on content, and terminal commands
 * that are a plain cat, nl, sed -n range, head or grep of named targets.
 * Never leaves an error pending: a path the resolver refuses is not this
 * module's to judge.
 *
 * @param name        Tool name.
 * @param arguments   The call's arguments, a dict.
 * @param cwd         Directory a terminal command's relative paths start from.
 * @param resolve     Resolver of read_file and search_files paths.
 * @param ctx         Context passed to resolve.
 * @param generation  The ledger's change generation.
 * @return A list of keys; NULL when the call is not a pure read of known targets.
 */

sp_val *observation_ledger_observations(const char *name, const sp_val *arguments,
					const char *cwd,
					observation_ledger_resolve_fn resolve, void *ctx,
					int64_t generation)
{
	sp_val *key;

	/* A policy refusal of the path is not this module's to judge. */

	if (!spv_is_dict(arguments))
		return NULL;

	if (sp_streq(name, "read_file")) {
		const char *path = resolve(ctx, text_arg(arguments, "path", ""));
		int64_t offset, limit;

		if (!path) {
			sp_err_clear();

			return NULL;
		}

		if (!int_arg(arguments, "offset", 1, &offset) ||
		    !int_arg(arguments, "limit", 500, &limit))
			return NULL;

		offset = offset > 1 ? offset : 1;
		limit = limit > 1 ? limit : 1;
		key = span(path, offset, false, offset + limit - 1);

		return key ? spv_list_of(1, key) : NULL;
	}

	if (sp_streq(name, "search_files")) {
		const char *path;

		if (!sp_streq(text_arg(arguments, "target", "content"), "content"))
			return NULL;

		path = resolve(ctx, text_arg(arguments, "path", "."));

		if (!path) {
			sp_err_clear();

			return NULL;
		}

		key = search(text_arg(arguments, "pattern", ""), path,
			     text_arg(arguments, "file_glob", ""), generation);

		return key ? spv_list_of(1, key) : NULL;
	}

	if (sp_streq(name, "terminal")) {
		key = terminal(text_arg(arguments, "command", ""), cwd, generation);
		sp_err_clear();

		return key;
	}

	return NULL;
}

/**
 * @brief Builds an empty ledger.
 *
 * @param redirects  Redirects allowed, clamped to 0; callers wanting the
 *                   default pass observation_ledger_redirects().
 * @return The ledger.
 */

struct ledger *ledger_new(int64_t redirects)
{
	struct ledger *self = SP_NEW(struct ledger);

	self->redirects = redirects > 0 ? redirects : 0;
	self->seen = sp_map_new();
	self->generation = 0;
	self->stale = 0;
	self->redirected = 0;

	return self;
}

/**
 * @brief What an observation was of, in words.
 *
 * @param key  The observation's key.
 * @return The description.
 */

static char *describe(const sp_val *key)
{
	const char *what = spv_as_str(spv_at(key, 0));

	if (sp_streq(what, "lines"))
		return sp_fmt("lines %s-%s of %s", spv_to_str(spv_at(key, 3)),
			      spv_to_str(spv_at(key, 4)), spv_to_str(spv_at(key, 1)));

	if (sp_streq(what, "search"))
		return sp_fmt("a search for '%s' in %s",
			      sp_cpslice(spv_to_str(spv_at(key, 1)), 0, 80),
			      spv_to_str(spv_at(key, 2)));

	return sp_strdup("this target");
}

/**
 * @brief Records one call's observations.
 *
 * A call that showed anything the turn did not hold is fresh and resets the
 * run of stale calls; a call whose every key was already seen counts
 * towards the redirect.
 *
 * @param self  The ledger.
 * @param keys  Keys from observation_ledger_observations(); NULL for none.
 * @param tool  Name of the tool that made the call.
 */

void ledger_observed(struct ledger *self, const sp_val *keys, const char *tool)
{
	bool fresh = false;
	sp_val *key;

	SPV_LIST_FOREACH(keys, key) {
		struct ledger_seen *entry = static_cast<struct ledger_seen*>(sp_map_get(self->seen, spv_repr(key)));

		if (!entry || entry->count == 0)
			fresh = true;
	}

	self->stale = fresh ? 0 : self->stale + 1;

	SPV_LIST_FOREACH(keys, key) {
		const char *name = spv_repr(key);
		struct ledger_seen *entry = static_cast<struct ledger_seen*>(sp_map_get(self->seen, name));

		if (!entry) {
			entry = SP_NEW(struct ledger_seen);
			entry->key = key;
			entry->tools = sp_set_new();
			sp_map_set(self->seen, name, entry);
		}

		entry->count++;
		sp_set_add(entry->tools, tool);
	}
}

/**
 * @brief Orders two observations by their keys.
 *
 * @param a    A struct ledger_seen.
 * @param b    Another.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int by_key(const void *a, const void *b, void *ctx)
{
	const struct ledger_seen *left = static_cast<const struct ledger_seen*>(a), *right = static_cast<const struct ledger_seen*>(b);

	return spv_cmp(left->key, right->key);
}

/**
 * @brief The evidence the turn already holds, as an advisory reminder.
 *
 * Given after OBSERVATION_LEDGER_STALE stale calls in a row, at most
 * `redirects` times a turn.
 *
 * @param self  The ledger.
 * @return The reminder; "" when none is due.
 */

const char *ledger_redirect(struct ledger *self)
{
	struct sp_vec *entries;
	struct sp_strv *known = sp_strv_new();
	size_t i;

	if (self->stale < OBSERVATION_LEDGER_STALE || self->redirects < 1 ||
	    self->redirected >= self->redirects)
		return "";

	self->redirected++;
	self->stale = 0;

	entries = sp_map_values(self->seen);
	sp_vec_sort(entries, by_key, NULL);

	for (i = 0; i < entries->len && i < 6; i++)
		sp_strv_push(known, describe(SP_VEC_AT(struct ledger_seen, entries, i)->key));

	return sp_fmt("Recent successful observations repeat unchanged ground: "
		      "%s. Reassess whether another read is useful. If a specific "
		      "fact remains unclear, read it or choose a more discriminating "
		      "experiment; otherwise use the evidence already obtained. "
		      "This is advisory: reading remains available and no edit is "
		      "required merely to demonstrate progress.",
		      sp_join(", ", known));
}

/**
 * @brief Notes a change to the workspace: earlier observations of trees are stale.
 *
 * @param self  The ledger.
 */

void ledger_changed(struct ledger *self)
{
	self->generation++;
	self->stale = 0;
}
