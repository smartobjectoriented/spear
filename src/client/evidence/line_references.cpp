/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

static const Set *keywords(void)
{
	static Set *words;

	if (!words)
		words = Set::of("the", "and", "for", "case", "line", "lines", "file", "at", "in",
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

static Set *candidates(const char *root, const Strv *tool_log)
{
	Set *found = Set::create();
	size_t i, j;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		Strv *tokens = Re::findall_p(PATH_TOKEN, 0, tool_log->items[i]);

		for (j = 0; tokens && j < tokens->len; j++) {
			const char *token = tokens->items[j];
			const char *path = sp_path_isabs(token) ?
						   token :
						   sp_path_join(sp_empty(root) ? "." : root, token, NULL);

			if (sp_fs_is_file(path))
				Set::add(found, sp_path_normpath(path));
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

static const char *resolve(const char *cited, const Set *candidates)
{
	const char *suffix, *match = NULL;
	Strv *paths = Set::items(candidates);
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

	return Re::search_p("[a-z][A-Z]", 0, name) != NULL;
}

/**
 * @brief Gives the identifiers the reference at `start` may be about, nearest last.
 *
 * @param text   The answer.
 * @param start  Byte offset of the reference in the answer.
 * @return The candidates (struct named_symbol *), in the order written.
 */

static Vec *symbols_before(const char *text, size_t start)
{
	char *window = sp_cpslice(sp_strndup(text, start), -80, SP_END);
	Vec *matches = Re::finditer_p(SYMBOL, 0, window);
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; i < matches->len; i++) {
		const Match *match = static_cast<const Match*>(matches->items[i]);
		const char *opening = Match::group(match, 1);
		const char *name = Match::group(match, 2);
		const char *closing = Match::group(match, 3);
		const char *call = Match::group(match, 4);
		struct named_symbol *item;

		if (Set::has(keywords(), sp_lower(name)))
			continue;

		if (!code_shaped(!sp_empty(opening) && !sp_empty(closing), name, !sp_empty(call)))
			continue;

		item = SP_NEW(struct named_symbol);
		item->name = name;
		item->gap = window + Match::end(match, 0);
		found->push(item);
	}

	return found;
}

/**
 * @brief Gives the lines of a file, read once per check.
 *
 * @param files  Cache of the files already read (Strv * per path).
 * @param path   File to read.
 * @return Its lines; empty when it cannot be read.
 */

static Strv *file_lines(Map *files, const char *path)
{
	Strv *lines = static_cast<Strv*>(files->get(path));
	char *text;

	if (lines)
		return lines;

	text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, false);

	if (text) {
		lines = sp_splitlines(text, false);
	} else {
		sp_err_clear();
		lines = Strv::create();
	}

	files->set(path, lines);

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

static bool holds(const Strv *content, int64_t n, const char *name)
{
	if (n <= 0 || n > (int64_t)content->len)
		return false;

	return Re::search_p(sp_cat("\\b", Re::escape(name), "\\b", NULL), 0,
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
				  const Strv *tool_log, Vec **corrections)
{
	Set *touched = candidates(root, tool_log);
	Vec *made = Vec::create();
	Map *files = Map::create();
	Buf *out = Buf::create();
	Strv *notes;
	Vec *matches;
	const char *current = NULL;
	size_t position = 0, i, j;

	if (corrections)
		*corrections = made;

	if (sp_empty(answer) || !Set::len(touched))
		return answer;

	matches = Re::finditer_p(REFERENCE, 0, answer);

	for (i = 0; i < matches->len; i++) {
		const Match *match = static_cast<const Match*>(matches->items[i]);
		const char *cited = Match::named(match, "path");
		const char *path = cited ? resolve(cited, touched) : current;
		const char *end_text, *symbol;
		struct line_references_correction *correction;
		struct named_symbol *last;
		Strv *content;
		Vec *named;
		int64_t number, end, n, near = 0;
		size_t found = 0;
		bool right = false;

		if (cited)
			current = path;

		if (!path)
			continue;

		number = sp_to_int(Match::named(match, "line"));
		end_text = Match::named(match, "end");
		end = sp_empty(end_text) ? number : sp_to_int(end_text);
		named = symbols_before(answer, (size_t)Match::start(match, 0));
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

		if (!Re::fullmatch_p(BESIDE, 0, last->gap))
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

		out->addn(answer + position,
			    (size_t)Match::start_named(match, "line") - position);
		out->addf("%lld", (long long)near);
		position = (size_t)Match::end_named(match, "line");

		correction = SP_NEW(struct line_references_correction);
		correction->name = cited ? cited : sp_path_basename(path);
		correction->old_line = number;
		correction->new_line = near;
		correction->symbol = symbol;
		made->push(correction);
	}

	if (!made->len)
		return answer;

	out->add(answer + position);
	notes = Strv::create();

	for (i = 0; i < made->len; i++) {
		const struct line_references_correction *item = static_cast<const struct line_references_correction*>(made->items[i]);

		notes->push(sp_fmt("%s:%lld \xE2\x86\x92 %lld (%s)", item->name,
					   (long long)item->old_line, (long long)item->new_line,
					   item->symbol));
	}

	out->add("\n\nLine references corrected against the files: ");
	out->add(sp_join(", ", notes));
	out->add(".");

	return out->str();
}
