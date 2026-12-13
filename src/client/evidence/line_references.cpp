/* SPDX-License-Identifier: Apache-2.0 */
/*
 * File:line references in an answer, checked against the files they name.
 *
 * A reference is examined only when the answer names the symbol it points at,
 * beside it, and only files this turn touched are opened. A wrong correction
 * would be worse than none.
 */

#include <client/evidence/line_references.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>

/* How far a counted line number is allowed to have drifted. */

#define WINDOW 3

/*
 * `path/to/file.c:123`, or `:123` continuing the file named last: the bare
 * form only after a space or a bracket, so that a bit range such as [47:44]
 * is never read as one. A range `:123-130` is one reference.
 */

#define REFERENCE                                                        \
	"(?:(?P<path>(?:[\\w.+-]+/)*[\\w.+-]+\\.[A-Za-z]{1,4})|(?<=[\\s(]))" \
	":(?P<line>\\d{1,6})(?:\\s*[-\xE2\x80\x93]\\s*(?P<end>\\d{1,6}))?(?![\\d:\\]])"

/* The symbol a reference is about: the identifier closest before it. */

#define SYMBOL "(`?)([A-Za-z_][A-Za-z0-9_]{2,})(`?)(\\(\\))?(?![\\w-])"

#define PATH_TOKEN "(?:[\\w.+-]+/)+[\\w.+-]+\\.[A-Za-z]{1,4}"

/*
 * What may stand between a name and a reference that locates the name
 * itself. "spindle_fsm_active sees the overheat (spindle.c:802)" locates the
 * test inside the function, not the function, and must not be moved.
 */

#define BESIDE "[\\s`(),]*(?:(?:at|in|on|line)\\s+)?[\\s`(]*"

/**
 * @brief One identifier a reference may be about.
 */

struct named_symbol {
	const char *name;
	const char *gap; /**< The text between the identifier and the reference. */
};

/**
 * @brief Gives the words that are never taken for the symbol of a reference.
 *
 * @return The shared set.
 */

static const struct sp_set *keywords(void)
{
	static struct sp_set *words;

	if (!words)
		words = sp_set_of("the", "and", "for", "case", "line", "lines", "file", "at", "in",
				  "see", "from", "with", "via", "then", "which", "calls", "call",
				  "defined", "registered", "static", "void", "int", "return",
				  "struct", "const", "unsigned", NULL);

	return words;
}

/**
 * @brief Gives the files this turn touched, as absolute paths that exist.
 *
 * @param root      Directory relative tokens are read against; NULL or "" is ".".
 * @param tool_log  The turn's tool log; NULL reads as empty.
 * @return The normalised paths.
 */

static struct sp_set *candidates(const char *root, const struct sp_strv *tool_log)
{
	struct sp_set *found = sp_set_new();
	size_t i, j;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		struct sp_strv *tokens = sp_re_findall_p(PATH_TOKEN, 0, tool_log->items[i]);

		for (j = 0; tokens && j < tokens->len; j++) {
			const char *token = tokens->items[j];
			const char *path = sp_path_isabs(token) ?
						   token :
						   sp_path_join(sp_empty(root) ? "." : root, token, NULL);

			if (sp_fs_is_file(path))
				sp_set_add(found, sp_path_normpath(path));
		}
	}

	return found;
}

/**
 * @brief Gives the one touched file a cited path designates.
 *
 * @param cited       The path as the answer wrote it.
 * @param candidates  The touched files.
 * @return The file; NULL when none or several match.
 */

static const char *resolve(const char *cited, const struct sp_set *candidates)
{
	const char *suffix, *match = NULL;
	struct sp_strv *paths = sp_set_items(candidates);
	size_t count = 0, i;

	cited = sp_lstrip_chars(cited, "./");
	suffix = sp_cat("/", cited, NULL);

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];

		if (sp_endswith(path, suffix) || sp_streq(sp_path_basename(path), cited)) {
			if (!match)
				match = path;

			count++;
		}
	}

	return count == 1 ? match : NULL;
}

/**
 * @brief Tells whether a name is one only code would spell.
 *
 * `program` or QEMU in a sentence is a word, and a line holding the word is
 * no evidence of where the code is.
 *
 * @param quote  The name was quoted with backticks on both sides.
 * @param name   The identifier.
 * @param call   The name was followed by "()".
 * @return true when the name is code-shaped.
 */

static bool code_shaped(bool quote, const char *name, bool call)
{
	const char *c;

	if (quote || call || strchr(name, '_'))
		return true;

	for (c = name; *c; c++) {
		if (*c >= '0' && *c <= '9')
			return true;
	}

	return sp_re_search_p("[a-z][A-Z]", 0, name) != NULL;
}

/**
 * @brief Gives the identifiers the reference at `start` may be about, nearest last.
 *
 * @param text   The answer.
 * @param start  Byte offset of the reference in the answer.
 * @return The candidates (struct named_symbol *), in the order written.
 */

static struct sp_vec *symbols_before(const char *text, size_t start)
{
	char *window = sp_cpslice(sp_strndup(text, start), -80, SP_END);
	struct sp_vec *matches = sp_re_finditer_p(SYMBOL, 0, window);
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
		const char *opening = sp_match_group(match, 1);
		const char *name = sp_match_group(match, 2);
		const char *closing = sp_match_group(match, 3);
		const char *call = sp_match_group(match, 4);
		struct named_symbol *item;

		if (sp_set_has(keywords(), sp_lower(name)))
			continue;

		if (!code_shaped(!sp_empty(opening) && !sp_empty(closing), name, !sp_empty(call)))
			continue;

		item = SP_NEW(struct named_symbol);
		item->name = name;
		item->gap = window + sp_match_end(match, 0);
		sp_vec_push(found, item);
	}

	return found;
}

/**
 * @brief Gives the lines of a file, read once per check.
 *
 * @param files  Cache of the files already read (struct sp_strv * per path).
 * @param path   File to read.
 * @return Its lines; empty when it cannot be read.
 */

static struct sp_strv *file_lines(struct sp_map *files, const char *path)
{
	struct sp_strv *lines = static_cast<struct sp_strv*>(sp_map_get(files, path));
	char *text;

	if (lines)
		return lines;

	text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

	if (text) {
		lines = sp_splitlines(text, false);
	} else {
		sp_err_clear();
		lines = sp_strv_new();
	}

	sp_map_set(files, path, lines);

	return lines;
}

/**
 * @brief Tells whether line n of a file holds a name as a whole word.
 *
 * @param content  The file's lines.
 * @param n        Line number, from 1.
 * @param name     The identifier.
 * @return true when it does.
 */

static bool holds(const struct sp_strv *content, int64_t n, const char *name)
{
	if (n <= 0 || n > (int64_t)content->len)
		return false;

	return sp_re_search_p(sp_cat("\\b", sp_re_escape(name), "\\b", NULL), 0,
			      content->items[n - 1]) != NULL;
}

/**
 * @brief Gives the answer with drifted references corrected, and what was corrected.
 *
 * A corrected answer ends with a note listing each correction.
 *
 * @param answer       The answer; NULL or "" is returned as it is.
 * @param root         Root relative paths of the tool log are read against;
 *                     NULL or "" reads as ".".
 * @param tool_log     The turn's tool log, whose path tokens name the files
 *                     that may be opened; NULL reads as empty.
 * @param corrections  Receives the corrections (struct line_references_correction *),
 *                     in the order made; empty when nothing changed. May be NULL.
 * @return The corrected answer, or `answer` itself when nothing was corrected.
 */

const char *line_references_check(const char *answer, const char *root,
				  const struct sp_strv *tool_log, struct sp_vec **corrections)
{
	struct sp_set *touched = candidates(root, tool_log);
	struct sp_vec *made = sp_vec_new();
	struct sp_map *files = sp_map_new();
	struct sp_buf *out = sp_buf_new();
	struct sp_strv *notes;
	struct sp_vec *matches;
	const char *current = NULL;
	size_t position = 0, i, j;

	if (corrections)
		*corrections = made;

	if (sp_empty(answer) || !sp_set_len(touched))
		return answer;

	matches = sp_re_finditer_p(REFERENCE, 0, answer);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
		const char *cited = sp_match_named(match, "path");
		const char *path = cited ? resolve(cited, touched) : current;
		const char *end_text, *symbol;
		struct line_references_correction *correction;
		struct named_symbol *last;
		struct sp_strv *content;
		struct sp_vec *named;
		int64_t number, end, n, near = 0;
		size_t found = 0;
		bool right = false;

		if (cited)
			current = path;

		if (!path)
			continue;

		number = sp_to_int(sp_match_named(match, "line"));
		end_text = sp_match_named(match, "end");
		end = sp_empty(end_text) ? number : sp_to_int(end_text);
		named = symbols_before(answer, (size_t)sp_match_start(match, 0));
		content = file_lines(files, path);

		if (!named->len || !content->len || !(number > 0 &&
						       number <= (int64_t)content->len + WINDOW))
			continue;

		/*
		 * A call quoted whole names its callee first and its last
		 * argument nearest; the statement can span lines. Any name the
		 * answer put beside the reference that the cited lines hold
		 * makes it right.
		 */

		for (j = 0; j < named->len && !right; j++) {
			for (n = number; n <= (end > number ? end : number) && !right; n++)
				right = holds(content, n,
					      ((struct named_symbol *)named->items[j])->name);
		}

		if (right)
			continue;

		last = static_cast<struct named_symbol*>(named->items[named->len - 1]);
		symbol = last->name;

		if (!sp_re_fullmatch_p(BESIDE, 0, last->gap))
			continue;

		for (n = number - WINDOW; n <= number + WINDOW; n++) {
			if (holds(content, n, symbol)) {
				if (!found)
					near = n;

				found++;
			}
		}

		if (found != 1 || end != number)
			continue;

		sp_buf_addn(out, answer + position,
			    (size_t)sp_match_start_named(match, "line") - position);
		sp_buf_addf(out, "%lld", (long long)near);
		position = (size_t)sp_match_end_named(match, "line");

		correction = SP_NEW(struct line_references_correction);
		correction->name = cited ? cited : sp_path_basename(path);
		correction->old_line = number;
		correction->new_line = near;
		correction->symbol = symbol;
		sp_vec_push(made, correction);
	}

	if (!made->len)
		return answer;

	sp_buf_add(out, answer + position);
	notes = sp_strv_new();

	for (i = 0; i < made->len; i++) {
		const struct line_references_correction *item = static_cast<const struct line_references_correction*>(made->items[i]);

		sp_strv_push(notes, sp_fmt("%s:%lld \xE2\x86\x92 %lld (%s)", item->name,
					   (long long)item->old_line, (long long)item->new_line,
					   item->symbol));
	}

	sp_buf_add(out, "\n\nLine references corrected against the files: ");
	sp_buf_add(out, sp_join(", ", notes));
	sp_buf_add(out, ".");

	return sp_buf_str(out);
}
