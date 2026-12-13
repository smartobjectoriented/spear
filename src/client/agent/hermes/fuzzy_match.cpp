/* SPDX-License-Identifier: MIT */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/fuzzy_match.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Fuzzy matching for file edits: a chain of matching strategies that
 * tolerate the whitespace, indentation and escaping differences common in
 * model-written code.
 *
 * Regions are byte offsets into the content. Every computation that the
 * strategies make on lengths and positions gives the same regions whether it
 * counts bytes or code points, except where a length is shown or compared to
 * a limit, which counts code points.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/fuzzy_match module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/fuzzy_match.h>

#include <common/sp_difflib.h>

/** A growable list of integers. */

struct int_list {
	int64_t *items;
	size_t len;
	size_t cap;
};

/** One typographic character and its ASCII reading. */

struct unicode_repl {
	uint32_t cp;
	const char *repl;
};

static const struct unicode_repl unicode_map_table[] = {
	{ 0x201c, "\"" }, { 0x201d, "\"" },
	{ 0x2018, "'" }, { 0x2019, "'" },
	{ 0x2014, "--" }, { 0x2013, "-" },
	{ 0x2026, "..." }, { 0x00a0, " " },
	{ 0x2212, "-" },
	{ 0x2000, " " }, { 0x2001, " " },
	{ 0x2002, " " }, { 0x2003, " " },
	{ 0x2004, " " }, { 0x2005, " " }, { 0x2006, " " },
	{ 0x2007, " " }, { 0x2008, " " },
	{ 0x2009, " " }, { 0x200a, " " },
	{ 0x202f, " " },
	{ 0x205f, " " },
	{ 0x3000, " " },
};

static struct sp_vec *map_normalized_positions(const char *original, const char *normalized,
					       const struct sp_vec *normalized_matches);
static struct sp_vec *find_normalized_matches(const char *content,
					      const struct sp_strv *content_lines,
					      const struct sp_strv *content_normalized_lines,
					      const char *pattern, const char *pattern_normalized);
static void calculate_line_positions(const struct sp_strv *content_lines, int64_t start_line,
				     int64_t end_line, int64_t content_length, int64_t *start_pos,
				     int64_t *end_pos);

/**
 * @brief Appends an integer to a list.
 *
 * @param l      List.
 * @param value  Integer to append.
 */

static void int_list_push(struct int_list *l, int64_t value)
{
	if (l->len == l->cap) {
		size_t cap = l->cap ? l->cap * 2 : 8;
		int64_t *items = SP_NEW_N(int64_t, cap);

		if (l->len)
			memcpy(items, l->items, l->len * sizeof(*items));
		l->items = items;
		l->cap = cap;
	}

	l->items[l->len++] = value;
}

/**
 * @brief Whether two integer lists are equal.
 *
 * @param a  First list.
 * @param b  Second list.
 * @return true when they have the same items in the same order.
 */

static bool int_list_eq(const struct int_list *a, const struct int_list *b)
{
	return a->len == b->len &&
	       (!a->len || memcmp(a->items, b->items, a->len * sizeof(*a->items)) == 0);
}

/**
 * @brief A new region.
 *
 * @param start  First byte.
 * @param end    One past the last byte.
 * @return The region.
 */

static struct fuzzy_match_span *span_new(int64_t start, int64_t end)
{
	struct fuzzy_match_span *span = SP_NEW(struct fuzzy_match_span);

	span->start = start;
	span->end = end;

	return span;
}

/**
 * @brief The ASCII reading of one typographic character.
 *
 * @param cp  Code point.
 * @return The replacement, or NULL when the character reads as itself.
 */

static const char *unicode_map_get(uint32_t cp)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(unicode_map_table); i++) {
		if (unicode_map_table[i].cp == cp)
			return unicode_map_table[i].repl;
	}

	return NULL;
}

/**
 * @brief The typographic characters read as their ASCII equivalent.
 *
 * Smart quotes, dashes, the ellipsis, the minus sign and the space separators
 * other than the plain space. A replacement may be longer than one character
 * (the em dash gives "--").
 *
 * @return A map from one character to its replacement (const char *), which
 *         must not be modified.
 */

const struct sp_map *fuzzy_match_unicode_map(void)
{
	static struct sp_map *map;
	struct sp_map *m;
	size_t i;

	if (map)
		return map;

	m = sp_map_new();
	for (i = 0; i < SP_ARRAY_LEN(unicode_map_table); i++) {
		struct sp_buf *key = sp_buf_new();

		sp_buf_addcp(key, unicode_map_table[i].cp);
		sp_map_set(m, sp_buf_str(key), (void *)unicode_map_table[i].repl);
	}
	map = m;

	return map;
}

/**
 * @brief Replaces the typographic characters of a text by their ASCII reading.
 *
 * One pass gives the same text as one replacement per character: every
 * replacement is ASCII and never forms another typographic character.
 *
 * @param text  Text to normalise.
 * @return The normalised text.
 */

static char *unicode_normalize(const char *text)
{
	struct sp_buf *out = sp_buf_new();
	const char *p = text;

	while (*p) {
		const char *start = p;
		uint32_t cp = sp_utf8_next(&p);
		const char *repl = unicode_map_get(cp);

		if (repl)
			sp_buf_add(out, repl);
		else
			sp_buf_addn(out, start, (size_t)(p - start));
	}

	return sp_buf_str(out);
}

/**
 * @brief Whether the requested edit is already present in the file.
 *
 * The usual patch failure is an edit sent again after it landed. Conservative
 * on purpose: new_string must hold at least 8 characters once stripped and be
 * in the content exactly, and old_string, when it differs, must be gone.
 *
 * @param content     Current content of the file.
 * @param old_string  Text the edit wanted to replace.
 * @param new_string  Text the edit wanted in its place.
 * @return true when the edit can be reported as an already applied no-op.
 */

bool fuzzy_match_is_already_applied(const char *content, const char *old_string,
				    const char *new_string)
{
	if (sp_empty(new_string) || sp_cplen(sp_strip(new_string)) < 8)
		return false;

	if (!sp_contains(content, new_string))
		return false;

	if (sp_streq(old_string, new_string))
		return true;

	return !sp_contains(content, old_string);
}

/**
 * @brief Lists the lines of the first matches, to disambiguate an old_string.
 *
 * Gives the model what it needs to add context or choose replace_all in one
 * follow-up, without reading the file again.
 *
 * @param content  Content of the file.
 * @param matches  The regions, struct fuzzy_match_span *.
 * @param cap      Number of regions shown.
 * @return One "  L<line>: <snippet>" row per region, then the count of the
 *         others.
 */

static char *format_match_locations(const char *content, const struct sp_vec *matches,
				    int64_t cap)
{
	struct sp_strv *rows = sp_strv_new();
	int64_t extra;
	size_t i;

	for (i = 0; i < matches->len && (int64_t)i < cap; i++) {
		const struct fuzzy_match_span *span = static_cast<const struct fuzzy_match_span*>(matches->items[i]);
		char *before = sp_strndup(content, (size_t)span->start);
		int64_t line_no = (int64_t)sp_count(before, "\n") + 1;
		int64_t line_start = sp_rfind(before, "\n") + 1;
		ssize_t line_end = sp_find_from(content, "\n", (size_t)line_start);
		char *snippet;

		if (line_end == -1)
			line_end = (ssize_t)strlen(content);

		snippet = sp_strip(sp_slice(content, line_start, line_end));
		if (sp_cplen(snippet) > 80)
			snippet = sp_cat(sp_cpslice(snippet, 0, 77), "...", NULL);

		sp_strv_push(rows, sp_fmt("  L%lld: %s", (long long)line_no, snippet));
	}

	extra = (int64_t)matches->len - cap;
	if (extra > 0)
		sp_strv_push(rows, sp_fmt("  ... and %lld more", (long long)extra));

	return sp_join("\n", rows);
}

static char *detect_escape_drift(const char *content, const struct sp_vec *matches,
				 const char *old_string, const char *new_string);
static const char *maybe_unescape_new_string(const char *new_string, const char *content,
					     const struct sp_vec *matches);
static const char *preserve_unicode_in_replacement(const char *content,
						   const struct sp_vec *matches,
						   const char *old_string, const char *new_string);
static char *apply_replacements(const char *content, const struct sp_vec *matches,
				const char *new_string, const char *old_string);

/** A strategy and the name the result reports for it. */

struct named_strategy {
	const char *name;
	fuzzy_match_strategy_fn fn;
};

static const struct named_strategy strategies[] = {
	{ "exact", fuzzy_match_strategy_exact },
	{ "line_trimmed", fuzzy_match_strategy_line_trimmed },
	{ "whitespace_normalized", fuzzy_match_strategy_whitespace_normalized },
	{ "indentation_flexible", fuzzy_match_strategy_indentation_flexible },
	{ "escape_normalized", fuzzy_match_strategy_escape_normalized },
	{ "trimmed_boundary", fuzzy_match_strategy_trimmed_boundary },
	{ "unicode_normalized", fuzzy_match_strategy_unicode_normalized },
	{ "block_anchor", fuzzy_match_strategy_block_anchor },
	{ "context_aware", fuzzy_match_strategy_context_aware },
};

/**
 * @brief The failure result: content untouched, no count, the error.
 *
 * @param content  Original content.
 * @param error    Why nothing was replaced.
 * @return The result.
 */

static struct fuzzy_match_fuzzy_find_and_replace_result failed(const char *content,
							       const char *error)
{
	struct fuzzy_match_fuzzy_find_and_replace_result r;

	r.new_content = content;
	r.match_count = 0;
	r.strategy = NULL;
	r.error = error;

	return r;
}

/**
 * @brief Finds and replaces text through the chain of strategies.
 *
 * Refuses, with an error and the content untouched: an empty or blank
 * old_string, identical strings, several matches without replace_all (the
 * error lists their lines), several approximate matches under replace_all,
 * and a new_string whose backslashes show an escaping artifact of the tool
 * call. After a non-exact match the replacement is re-indented to the file's
 * indentation, its literal \t and \r become the characters where the matched
 * region has them, and after unicode_normalized the file's typographic
 * characters are kept in the unchanged parts.
 *
 * @param content      Content of the file.
 * @param old_string   Text to find.
 * @param new_string   Replacement text.
 * @param replace_all  Replace every occurrence instead of requiring one.
 * @return The edited content, the count and the strategy, or the error.
 */

struct fuzzy_match_fuzzy_find_and_replace_result
fuzzy_match_fuzzy_find_and_replace(const char *content, const char *old_string,
				   const char *new_string, bool replace_all)
{
	struct fuzzy_match_fuzzy_find_and_replace_result r;
	size_t i;

	if (sp_empty(old_string))
		return failed(content, "old_string cannot be empty");

	/*
	 * A blank old_string matches trivially and is never a meaningful
	 * anchor: make the caller provide real context.
	 */

	if (sp_empty(sp_strip(old_string)))
		return failed(content,
			      "old_string is only whitespace — provide non-blank text to match");

	if (sp_streq(old_string, new_string))
		return failed(content, FUZZY_MATCH_IDENTICAL_STRINGS_ERROR);

	for (i = 0; i < SP_ARRAY_LEN(strategies); i++) {
		const char *strategy_name = strategies[i].name;
		struct sp_vec *matches = strategies[i].fn(content, old_string);
		const char *effective_new;

		if (!matches->len)
			continue;

		if (matches->len > 1 && !replace_all)
			return failed(content,
				      sp_fmt("Found %zu matches for old_string. "
					     "Provide more context to make it unique, or use "
					     "replace_all=True. Matches:\n%s",
					     matches->len,
					     format_match_locations(content, matches, 5)));

		/*
		 * Similarity strategies accept regions that only resemble
		 * old_string: replacing every one of them is never safe.
		 */

		if (replace_all && matches->len > 1 &&
		    (sp_streq(strategy_name, "block_anchor") ||
		     sp_streq(strategy_name, "context_aware")))
			return failed(content,
				      sp_fmt("Found %zu approximate matches via the "
					     "'%s' strategy; replace_all only applies to exact "
					     "matches. Provide the precise text (whitespace "
					     "included) so an exact/line-trimmed match can be made.",
					     matches->len, strategy_name));

		/*
		 * After a normalising match, escapes in new_string that the
		 * matched region lacks are a serialisation artifact of the
		 * tool call: writing them would corrupt the file.
		 */

		if (!sp_streq(strategy_name, "exact")) {
			char *drift_err = detect_escape_drift(content, matches, old_string,
							      new_string);

			if (drift_err)
				return failed(content, drift_err);
		}

		effective_new = maybe_unescape_new_string(new_string, content, matches);

		/*
		 * The file holds typographic characters where the model sent
		 * ASCII: keep them in the parts the edit does not change.
		 */

		if (sp_streq(strategy_name, "unicode_normalized"))
			effective_new = preserve_unicode_in_replacement(content, matches,
									old_string,
									effective_new);

		r.new_content = apply_replacements(content, matches, effective_new,
						   sp_streq(strategy_name, "exact") ? NULL
										    : old_string);
		r.match_count = (int64_t)matches->len;
		r.strategy = strategy_name;
		r.error = NULL;

		return r;
	}

	return failed(content, "Could not find a match for old_string in the file");
}

/**
 * @brief The text of all the matched regions, concatenated.
 *
 * @param content  Content of the file.
 * @param matches  The regions, struct fuzzy_match_span *.
 * @return The concatenation.
 */

static char *matched_regions_of(const char *content, const struct sp_vec *matches)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; i < matches->len; i++) {
		const struct fuzzy_match_span *span = static_cast<const struct fuzzy_match_span*>(matches->items[i]);

		sp_buf_add(buf, sp_slice(content, span->start, span->end));
	}

	return sp_buf_str(buf);
}

static char *detect_backslash_doubling(const char *matched_regions, const char *old_string,
				       const char *new_string);

/**
 * @brief Detects escape artifacts of the tool call in new_string.
 *
 * A \' or \" present in both old_string and new_string but absent from the
 * matched region was added by the transport around a quote; writing it would
 * put a backslash into the source. Backslash runs doubled by an extra JSON
 * escaping are detected too.
 *
 * @param content     Content of the file.
 * @param matches     The regions, struct fuzzy_match_span *.
 * @param old_string  Text that was matched.
 * @param new_string  Replacement text.
 * @return The error, or NULL when no drift is seen.
 */

static char *detect_escape_drift(const char *content, const struct sp_vec *matches,
				 const char *old_string, const char *new_string)
{
	static const char *const suspects[] = { "\\'", "\\\"" };
	bool has_quote_suspects = sp_contains(new_string, "\\'") ||
				  sp_contains(new_string, "\\\"");
	char *matched_regions;
	size_t i;

	if (!has_quote_suspects && !sp_contains(old_string, "\\"))
		return NULL;

	/* Escapes the region already has are being preserved on purpose. */

	matched_regions = matched_regions_of(content, matches);

	if (has_quote_suspects) {
		for (i = 0; i < SP_ARRAY_LEN(suspects); i++) {
			const char *suspect = suspects[i];

			if (sp_contains(new_string, suspect) && sp_contains(old_string, suspect) &&
			    !sp_contains(matched_regions, suspect))
				return sp_fmt("Escape-drift detected: old_string and new_string "
					      "contain the literal sequence %s but the matched "
					      "region of the file does not. This is almost always "
					      "a tool-call serialization artifact where an "
					      "apostrophe or quote got prefixed with a spurious "
					      "backslash. Re-read the file with read_file and pass "
					      "old_string/new_string without backslash-escaping %s "
					      "characters.",
					      sp_repr(suspect), sp_repr(suspect + 1));
		}
	}

	return detect_backslash_doubling(matched_regions, old_string, new_string);
}

/**
 * @brief The lengths of the maximal backslash runs of a text, in order.
 *
 * @param s    Text.
 * @param out  Receives the lengths; must be zeroed.
 */

static void backslash_runs(const char *s, struct int_list *out)
{
	int64_t n = 0;

	for (; *s; s++) {
		if (*s == '\\') {
			n++;
		} else if (n) {
			int_list_push(out, n);
			n = 0;
		}
	}

	if (n)
		int_list_push(out, n);
}

/**
 * @brief Detects backslashes doubled by an extra JSON escaping.
 *
 * Fires when every backslash run of old_string is exactly twice its
 * counterpart in the matched region, with as many runs, at least one file run
 * of two or more or at least two runs, and new_string showing the doubling
 * too: writing it would double every backslash of the file.
 *
 * @param matched_regions  Text of the matched regions.
 * @param old_string       Text that was matched.
 * @param new_string       Replacement text.
 * @return The error, or NULL.
 */

static char *detect_backslash_doubling(const char *matched_regions, const char *old_string,
				       const char *new_string)
{
	struct int_list old_runs = { 0 }, file_runs = { 0 }, new_runs = { 0 };
	bool strong = false;
	size_t i;

	backslash_runs(old_string, &old_runs);
	backslash_runs(matched_regions, &file_runs);
	if (!old_runs.len || !file_runs.len || old_runs.len != file_runs.len)
		return NULL;

	if (int_list_eq(&old_runs, &file_runs))
		return NULL;

	for (i = 0; i < old_runs.len; i++) {
		if (old_runs.items[i] != file_runs.items[i] * 2)
			return NULL;
	}

	for (i = 0; i < file_runs.len; i++) {
		if (file_runs.items[i] >= 2)
			strong = true;
	}

	if (!(strong || file_runs.len >= 2))
		return NULL;

	backslash_runs(new_string, &new_runs);
	if (int_list_eq(&new_runs, &file_runs))
		return NULL;

	return (char*)"Escape-drift detected: every backslash run in old_string is exactly "
	       "twice as long as in the matched region of the file (e.g. the file "
	       "has `\\\\` where old_string has `\\\\\\\\`). The tool-call arguments "
	       "were JSON-escaped one extra time; applying new_string verbatim would "
	       "double every backslash in the file. Re-read the file with read_file "
	       "and resend old_string/new_string with the backslash counts exactly "
	       "as they appear in the file.";
}

/**
 * @brief The leading run of spaces and tabs of a line.
 *
 * @param line  Line.
 * @return The prefix.
 */

static char *leading_whitespace(const char *line)
{
	size_t i = 0;

	while (line[i] == ' ' || line[i] == '\t')
		i++;

	return sp_strndup(line, i);
}

/**
 * @brief The first line of a text that is not blank.
 *
 * @param text  Text.
 * @return The line, or NULL when every line is blank.
 */

static const char *first_meaningful_line(const char *text)
{
	struct sp_strv *lines = sp_split(text, "\n");
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (!sp_empty(sp_strip(lines->items[i])))
			return lines->items[i];
	}

	return NULL;
}

/**
 * @brief Re-indents new_string to the indentation of the matched region.
 *
 * After a non-exact match the model's indentation may differ from the file's
 * (two spaces sent, four on disk). The model's base indentation, taken from
 * old_string's first non-blank line, is replaced on every non-blank line by
 * the file's, so that the relative nesting is kept; a line indented less
 * than that base is anchored on the file's base. Blank lines stay as they
 * are.
 *
 * @param file_region  Text of the matched region.
 * @param old_string   Text that was matched.
 * @param new_string   Replacement text.
 * @return The re-indented replacement, or new_string itself when there is
 *         nothing to adjust.
 */

static const char *reindent_replacement(const char *file_region, const char *old_string,
					const char *new_string)
{
	const char *old_first, *file_first;
	char *old_indent, *file_indent;
	struct sp_strv *lines, *out_lines;
	size_t i;

	if (sp_empty(new_string))
		return new_string;

	old_first = first_meaningful_line(old_string);
	file_first = first_meaningful_line(file_region);
	if (!old_first || !file_first)
		return new_string;

	old_indent = leading_whitespace(old_first);
	file_indent = leading_whitespace(file_first);

	if (sp_streq(old_indent, file_indent))
		return new_string;

	lines = sp_split(new_string, "\n");
	out_lines = sp_strv_new();
	for (i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];

		if (sp_empty(sp_strip(line))) {
			sp_strv_push(out_lines, line);
			continue;
		}

		if (sp_startswith(leading_whitespace(line), old_indent))
			sp_strv_push(out_lines, sp_cat(file_indent, line + strlen(old_indent), NULL));
		else
			sp_strv_push(out_lines, sp_cat(file_indent, sp_lstrip_chars(line, " \t"),
						       NULL));
	}

	return sp_join("\n", out_lines);
}

/**
 * @brief Turns the literal \t and \r of new_string into the characters.
 *
 * Models often send those two-character sequences where they meant a tab or
 * a carriage return. Each one is converted only when the matched region holds
 * the real character: a file that contains the literal sequence keeps it. \n
 * is left alone, newlines surviving the JSON transport.
 *
 * @param new_string  Replacement text.
 * @param content     Content of the file.
 * @param matches     The regions, struct fuzzy_match_span *.
 * @return The replacement to write.
 */

static const char *maybe_unescape_new_string(const char *new_string, const char *content,
					     const struct sp_vec *matches)
{
	char *matched_regions;
	const char *out;

	if (!sp_contains(new_string, "\\t") && !sp_contains(new_string, "\\r"))
		return new_string;

	matched_regions = matched_regions_of(content, matches);
	out = new_string;
	if (sp_contains(out, "\\t") && sp_contains(matched_regions, "\t"))
		out = sp_replace(out, "\\t", "\t");

	if (sp_contains(out, "\\r") && sp_contains(matched_regions, "\r"))
		out = sp_replace(out, "\\r", "\r");

	return out;
}

/**
 * @brief Keeps the file's typographic characters in a replacement.
 *
 * After a unicode_normalized match the file has em dashes or smart quotes
 * where the model wrote ASCII. The edit from old_string to new_string is
 * diffed and only its changes are applied to the file's own text, the
 * unchanged spans keeping their original characters.
 *
 * @param content     Content of the file.
 * @param matches     The regions, struct fuzzy_match_span *.
 * @param old_string  Text that was matched.
 * @param new_string  Replacement text.
 * @return The aligned replacement, or new_string when the normalised forms
 *         differ.
 */

static const char *preserve_unicode_in_replacement(const char *content,
						   const struct sp_vec *matches,
						   const char *old_string, const char *new_string)
{
	char *file_region = matched_regions_of(content, matches);
	char *norm_old = unicode_normalize(old_string);
	char *norm_file = unicode_normalize(file_region);
	size_t n = sp_cplen(file_region);
	size_t norm_len = sp_cplen(norm_file);
	int64_t *orig_to_norm, *norm_to_orig;
	size_t *offsets;
	const struct sp_opcodes *opcodes;
	struct sp_buf *result;
	const char *p;
	int64_t norm_pos = 0;
	size_t i;

	if (!sp_streq(norm_old, norm_file))
		return new_string;

	/*
	 * Position maps between the normalised and the original region, in
	 * code points: a replacement may expand a character.
	 */

	orig_to_norm = SP_NEW_N(int64_t, n + 1);
	offsets = SP_NEW_N(size_t, n + 1);
	norm_to_orig = SP_NEW_N(int64_t, norm_len + 1);
	for (i = 0; i <= norm_len; i++)
		norm_to_orig[i] = -1;

	p = file_region;
	for (i = 0; i < n; i++) {
		const char *repl;

		offsets[i] = (size_t)(p - file_region);
		orig_to_norm[i] = norm_pos;
		repl = unicode_map_get(sp_utf8_next(&p));
		norm_pos += repl ? (int64_t)strlen(repl) : 1;
	}
	offsets[n] = (size_t)(p - file_region);
	orig_to_norm[n] = norm_pos;

	for (i = 0; i < n; i++) {
		if (norm_to_orig[orig_to_norm[i]] == -1)
			norm_to_orig[orig_to_norm[i]] = (int64_t)i;
	}

	opcodes = sp_matcher_get_opcodes(sp_matcher_new(norm_old, new_string));
	result = sp_buf_new();
	for (i = 0; i < opcodes->len; i++) {
		const struct sp_opcode *op = &opcodes->items[i];
		int64_t orig_start, orig_end;

		switch (op->tag) {
		case SP_DIFF_EQUAL:
			orig_start = op->i1 >= 0 && op->i1 <= (int64_t)norm_len &&
						     norm_to_orig[op->i1] != -1
					     ? norm_to_orig[op->i1]
					     : 0;
			orig_end = orig_start;
			while (orig_end < (int64_t)n && orig_to_norm[orig_end] < op->i2)
				orig_end++;

			sp_buf_addn(result, file_region + offsets[orig_start],
				    offsets[orig_end] - offsets[orig_start]);
			break;
		case SP_DIFF_REPLACE:
		case SP_DIFF_INSERT:
			sp_buf_add(result, sp_cpslice(new_string, op->j1, op->j2));
			break;
		case SP_DIFF_DELETE:
			break;
		}
	}

	return sp_buf_str(result);
}

/**
 * @brief Compares two regions by decreasing start.
 *
 * @param a    First region.
 * @param b    Second region.
 * @param ctx  Unused.
 * @return Negative when a starts after b.
 */

static int span_cmp_start_desc(const void *a, const void *b, void *ctx)
{
	const struct fuzzy_match_span *x = static_cast<const struct fuzzy_match_span*>(a), *y = static_cast<const struct fuzzy_match_span*>(b);

	return (y->start > x->start) - (y->start < x->start);
}

/**
 * @brief The number of code points in the first bytes of a text.
 *
 * @param s        Text.
 * @param n_bytes  Byte offset, on a character boundary.
 * @return The code point index of that offset.
 */

static int64_t cp_index(const char *s, int64_t n_bytes)
{
	return (int64_t)sp_cplen(sp_strndup(s, (size_t)n_bytes));
}

/**
 * @brief Replaces the regions of a content, from the last one to the first.
 *
 * Working backwards keeps the positions of the earlier regions valid. Each
 * substitution happens at the code point positions of its region, so that
 * overlapping regions give the same text as they always did.
 *
 * @param content     Original content.
 * @param matches     The regions, struct fuzzy_match_span *.
 * @param new_string  Replacement text.
 * @param old_string  Non-NULL after a non-exact match: new_string is then
 *                    re-indented to each region's indentation.
 * @return The content with the replacements.
 */

static char *apply_replacements(const char *content, const struct sp_vec *matches,
				const char *new_string, const char *old_string)
{
	struct sp_vec *sorted_matches = sp_vec_copy(matches);
	char *result = sp_strdup(content);
	size_t i;

	sp_vec_sort(sorted_matches, span_cmp_start_desc, NULL);

	for (i = 0; i < sorted_matches->len; i++) {
		const struct fuzzy_match_span *span = static_cast<const struct fuzzy_match_span*>(sorted_matches->items[i]);
		const char *adjusted;
		int64_t start = cp_index(content, span->start);
		int64_t end = cp_index(content, span->end);

		if (old_string)
			adjusted = reindent_replacement(sp_slice(content, span->start, span->end),
							old_string, new_string);
		else
			adjusted = new_string;

		result = sp_cat(sp_cpslice(result, 0, start), adjusted,
				sp_cpslice(result, end, SP_END), NULL);
	}

	return result;
}

/**
 * @brief Strategy 1: exact occurrences, not overlapping.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_exact(const char *content, const char *pattern)
{
	struct sp_vec *matches = sp_vec_new();
	size_t len = strlen(pattern);
	size_t start = 0;
	ssize_t pos;

	/* An empty pattern would match at every position without advancing. */

	if (!len)
		return matches;

	/*
	 * Advancing past the whole match keeps self-overlapping patterns from
	 * giving overlapping regions, as a plain replace does.
	 */

	while ((pos = sp_find_from(content, pattern, start)) != -1) {
		sp_vec_push(matches, span_new(pos, pos + (int64_t)len));
		start = (size_t)pos + len;
	}

	return matches;
}

/**
 * @brief Applies a strip function to every line of a list.
 *
 * @param lines  Lines.
 * @param strip  sp_strip or sp_lstrip.
 * @return The stripped lines.
 */

static struct sp_strv *strip_lines(const struct sp_strv *lines, char *(*strip)(const char *))
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; i < lines->len; i++)
		sp_strv_push(out, strip(lines->items[i]));

	return out;
}

/**
 * @brief Strategy 2: blocks of lines equal once each line is stripped.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_line_trimmed(const char *content, const char *pattern)
{
	char *pattern_normalized = sp_join("\n", strip_lines(sp_split(pattern, "\n"), sp_strip));
	struct sp_strv *content_lines = sp_split(content, "\n");

	return find_normalized_matches(content, content_lines, strip_lines(content_lines, sp_strip),
				       pattern, pattern_normalized);
}

/**
 * @brief Collapses the runs of spaces and tabs of a text to one space.
 *
 * @param s  Text; newlines are kept.
 * @return The normalised text.
 */

static char *collapse_blanks(const char *s)
{
	struct sp_buf *out = sp_buf_new();

	while (*s) {
		if (*s == ' ' || *s == '\t') {
			while (*s == ' ' || *s == '\t')
				s++;
			sp_buf_addc(out, ' ');
		} else {
			sp_buf_addc(out, *s++);
		}
	}

	return sp_buf_str(out);
}

/**
 * @brief Strategy 3: occurrences once runs of spaces and tabs are one space.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_whitespace_normalized(const char *content,
							  const char *pattern)
{
	char *pattern_normalized = collapse_blanks(pattern);
	char *content_normalized = collapse_blanks(content);
	struct sp_vec *matches_in_normalized = fuzzy_match_strategy_exact(content_normalized,
									  pattern_normalized);

	if (!matches_in_normalized->len)
		return sp_vec_new();

	return map_normalized_positions(content, content_normalized, matches_in_normalized);
}

/**
 * @brief Strategy 4: blocks of lines equal once their indentation is removed.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_indentation_flexible(const char *content,
							 const char *pattern)
{
	struct sp_strv *content_lines = sp_split(content, "\n");
	struct sp_strv *pattern_lines = strip_lines(sp_split(pattern, "\n"), sp_lstrip);

	return find_normalized_matches(content, content_lines,
				       strip_lines(content_lines, sp_lstrip), pattern,
				       sp_join("\n", pattern_lines));
}

/**
 * @brief Strategy 5: exact occurrences of the pattern with its escapes decoded.
 *
 * The two-character sequences \n, \t and \r become the characters. Finds
 * nothing when the pattern has none.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_escape_normalized(const char *content, const char *pattern)
{
	char *pattern_unescaped = sp_replace(sp_replace(sp_replace(pattern, "\\n", "\n"), "\\t",
							"\t"),
					     "\\r", "\r");

	if (sp_streq(pattern_unescaped, pattern))
		return sp_vec_new();

	return fuzzy_match_strategy_exact(content, pattern_unescaped);
}

/**
 * @brief Strips the first and the last line of a block, in place.
 *
 * @param lines  Lines of the block; a single line is stripped once.
 */

static void strip_boundary_lines(struct sp_strv *lines)
{
	lines->items[0] = sp_strip(lines->items[0]);
	if (lines->len > 1)
		lines->items[lines->len - 1] = sp_strip(lines->items[lines->len - 1]);
}

/**
 * @brief Strategy 6: blocks equal once their first and last lines are stripped.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_trimmed_boundary(const char *content, const char *pattern)
{
	struct sp_strv *pattern_lines = sp_split(pattern, "\n");
	struct sp_strv *content_lines;
	struct sp_vec *matches = sp_vec_new();
	char *modified_pattern;
	int64_t pattern_line_count;
	int64_t i;

	strip_boundary_lines(pattern_lines);
	modified_pattern = sp_join("\n", pattern_lines);
	content_lines = sp_split(content, "\n");
	pattern_line_count = (int64_t)pattern_lines->len;

	for (i = 0; i < (int64_t)content_lines->len - pattern_line_count + 1; i++) {
		struct sp_strv *check_lines = sp_strv_slice(content_lines, i,
							    i + pattern_line_count);

		strip_boundary_lines(check_lines);
		if (sp_streq(sp_join("\n", check_lines), modified_pattern)) {
			int64_t start_pos, end_pos;

			calculate_line_positions(content_lines, i, i + pattern_line_count,
						 (int64_t)strlen(content), &start_pos, &end_pos);
			sp_vec_push(matches, span_new(start_pos, end_pos));
		}
	}

	return matches;
}

/**
 * @brief Maps each character of a text to its offset in the normalised text.
 *
 * Offsets are bytes; a replacement may be longer than its character.
 *
 * @param original  Text before normalisation.
 * @param starts    Receives the byte offset of each character, plus one entry
 *                  for the end of the text.
 * @param n         Receives the number of characters.
 * @return One entry per character, then a sentinel one past the last.
 */

static int64_t *build_orig_to_norm_map(const char *original, int64_t **starts, size_t *n)
{
	size_t count = sp_cplen(original);
	int64_t *result = SP_NEW_N(int64_t, count + 1);
	int64_t *offsets = SP_NEW_N(int64_t, count + 1);
	const char *p = original;
	int64_t norm_pos = 0;
	size_t i;

	for (i = 0; i < count; i++) {
		const char *repl;

		offsets[i] = p - original;
		result[i] = norm_pos;
		repl = unicode_map_get(sp_utf8_next(&p));
		norm_pos += repl ? (int64_t)strlen(repl) : (int64_t)(p - original) - offsets[i];
	}
	offsets[count] = p - original;
	result[count] = norm_pos;

	*starts = offsets;
	*n = count;

	return result;
}

/**
 * @brief Converts regions of the normalised text to regions of the original.
 *
 * A region that starts inside the expansion of one character is dropped.
 *
 * @param orig_to_norm  Map built by build_orig_to_norm_map().
 * @param starts        Byte offset of each original character, and the end.
 * @param n             Number of original characters.
 * @param norm_len      Length of the normalised text, in bytes.
 * @param norm_matches  Regions of the normalised text.
 * @return Regions of the original text, struct fuzzy_match_span *.
 */

static struct sp_vec *map_positions_norm_to_orig(const int64_t *orig_to_norm,
						 const int64_t *starts, size_t n, size_t norm_len,
						 const struct sp_vec *norm_matches)
{
	int64_t *norm_to_orig_start = SP_NEW_N(int64_t, norm_len + 1);
	struct sp_vec *results = sp_vec_new();
	size_t i;

	for (i = 0; i <= norm_len; i++)
		norm_to_orig_start[i] = -1;

	for (i = 0; i < n; i++) {
		if (norm_to_orig_start[orig_to_norm[i]] == -1)
			norm_to_orig_start[orig_to_norm[i]] = (int64_t)i;
	}

	for (i = 0; i < norm_matches->len; i++) {
		const struct fuzzy_match_span *m = static_cast<const struct fuzzy_match_span*>(norm_matches->items[i]);
		int64_t orig_start, orig_end;

		if (m->start < 0 || m->start > (int64_t)norm_len ||
		    norm_to_orig_start[m->start] == -1)
			continue;

		orig_start = norm_to_orig_start[m->start];
		orig_end = orig_start;
		while (orig_end < (int64_t)n && orig_to_norm[orig_end] < m->end)
			orig_end++;

		sp_vec_push(results, span_new(starts[orig_start], starts[orig_end]));
	}

	return results;
}

/**
 * @brief Strategy 7: exact, then line-trimmed, on ASCII-normalised copies.
 *
 * Both sides go through fuzzy_match_unicode_map(). Finds nothing when the
 * normalisation changes neither. The regions are mapped back to the original
 * content, a replacement being possibly longer than its character.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_unicode_normalized(const char *content,
						       const char *pattern)
{
	char *norm_pattern = unicode_normalize(pattern);
	char *norm_content = unicode_normalize(content);
	struct sp_vec *norm_matches;
	int64_t *orig_to_norm, *starts;
	size_t n;

	/* Either side may carry the typographic variants. */

	if (sp_streq(norm_content, content) && sp_streq(norm_pattern, pattern))
		return sp_vec_new();

	norm_matches = fuzzy_match_strategy_exact(norm_content, norm_pattern);
	if (!norm_matches->len)
		norm_matches = fuzzy_match_strategy_line_trimmed(norm_content, norm_pattern);

	if (!norm_matches->len)
		return sp_vec_new();

	orig_to_norm = build_orig_to_norm_map(content, &starts, &n);

	return map_positions_norm_to_orig(orig_to_norm, starts, n, strlen(norm_content),
					  norm_matches);
}

/**
 * @brief Lines start..end-1 of a list joined by newlines.
 *
 * @param lines  Lines.
 * @param start  First line.
 * @param end    One past the last line.
 * @return The joined text.
 */

static char *join_lines(const struct sp_strv *lines, int64_t start, int64_t end)
{
	return sp_join("\n", sp_strv_slice(lines, start, end));
}

/**
 * @brief Strategy 8: blocks anchored on the pattern's first and last lines.
 *
 * The middle lines are compared by similarity: at least 0.50 for a single
 * candidate, 0.70 when there are several. Needs a pattern of two lines or
 * more.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_block_anchor(const char *content, const char *pattern)
{
	char *norm_pattern = unicode_normalize(pattern);
	char *norm_content = unicode_normalize(content);
	struct sp_strv *pattern_lines = sp_split(norm_pattern, "\n");
	struct sp_strv *norm_content_lines, *orig_content_lines;
	struct sp_vec *matches = sp_vec_new();
	struct int_list potential_matches = { 0 };
	const char *first_line, *last_line;
	int64_t pattern_line_count;
	double threshold;
	int64_t i;
	size_t k;

	if (pattern_lines->len < 2)
		return matches;

	first_line = sp_strip(pattern_lines->items[0]);
	last_line = sp_strip(sp_strv_at(pattern_lines, -1));

	/*
	 * Normalised lines decide the match, original lines give the offsets,
	 * a replacement possibly being longer than its character.
	 */

	norm_content_lines = sp_split(norm_content, "\n");
	orig_content_lines = sp_split(content, "\n");
	pattern_line_count = (int64_t)pattern_lines->len;

	for (i = 0; i < (int64_t)norm_content_lines->len - pattern_line_count + 1; i++) {
		if (sp_streq(sp_strip(norm_content_lines->items[i]), first_line) &&
		    sp_streq(sp_strip(norm_content_lines->items[i + pattern_line_count - 1]),
			     last_line))
			int_list_push(&potential_matches, i);
	}

	/* 0.50 for a single candidate, 0.70 when there are several. */

	threshold = potential_matches.len == 1 ? 0.50 : 0.70;

	for (k = 0; k < potential_matches.len; k++) {
		double similarity;

		i = potential_matches.items[k];
		if (pattern_line_count <= 2) {
			similarity = 1.0;
		} else {
			char *content_middle = join_lines(norm_content_lines, i + 1,
							  i + pattern_line_count - 1);
			char *pattern_middle = join_lines(pattern_lines, 1, -1);

			similarity = sp_ratio(content_middle, pattern_middle);
		}

		if (similarity >= threshold) {
			int64_t start_pos, end_pos;

			calculate_line_positions(orig_content_lines, i, i + pattern_line_count,
						 (int64_t)strlen(content), &start_pos, &end_pos);
			sp_vec_push(matches, span_new(start_pos, end_pos));
		}
	}

	return matches;
}

/**
 * @brief Similarity of two lines, 1.0 when they are equal.
 *
 * @param a  First line.
 * @param b  Second line.
 * @return The ratio.
 */

static double sim(const char *a, const char *b)
{
	if (sp_streq(a, b))
		return 1.0;

	return sp_ratio(a, b);
}

/**
 * @brief Strategy 9: blocks whose every line resembles its pattern line.
 *
 * The first and last lines must reach a similarity of 0.80, then every
 * non-blank pattern line too: one line that does not match disqualifies the
 * block.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_context_aware(const char *content, const char *pattern)
{
	const double anchor_threshold = 0.80;
	struct sp_strv *pattern_lines = sp_split(pattern, "\n");
	struct sp_strv *content_lines = sp_split(content, "\n");
	struct sp_vec *matches = sp_vec_new();
	int64_t pattern_line_count = (int64_t)pattern_lines->len;
	const char *first_pat, *last_pat;
	int64_t i, j;

	if (pattern_line_count > (int64_t)content_lines->len)
		return matches;

	/*
	 * The first and last lines must match strongly before the interior
	 * is scored: the cheap gate that avoids scoring every window.
	 */

	first_pat = sp_strip(pattern_lines->items[0]);
	last_pat = sp_strip(sp_strv_at(pattern_lines, -1));

	for (i = 0; i < (int64_t)content_lines->len - pattern_line_count + 1; i++) {
		bool all_match = true;

		if (sim(first_pat, sp_strip(content_lines->items[i])) < anchor_threshold)
			continue;

		if (sim(last_pat, sp_strip(content_lines->items[i + pattern_line_count - 1])) <
		    anchor_threshold)
			continue;

		/* Every non-blank pattern line must match: one bad line disqualifies. */

		for (j = 0; j < pattern_line_count; j++) {
			const char *p_stripped = sp_strip(pattern_lines->items[j]);

			if (sp_empty(p_stripped))
				continue;

			if (sim(p_stripped, sp_strip(content_lines->items[i + j])) < 0.80) {
				all_match = false;
				break;
			}
		}

		if (all_match) {
			int64_t start_pos, end_pos;

			calculate_line_positions(content_lines, i, i + pattern_line_count,
						 (int64_t)strlen(content), &start_pos, &end_pos);
			sp_vec_push(matches, span_new(start_pos, end_pos));
		}
	}

	return matches;
}

/**
 * @brief The strategy of a name, as the result's strategy field gives it.
 *
 * @param name  "exact", "line_trimmed", ... "context_aware".
 * @return The strategy; NULL for an unknown name.
 */

fuzzy_match_strategy_fn fuzzy_match_strategy_lookup(const char *name)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(strategies); i++) {
		if (sp_streq(strategies[i].name, name))
			return strategies[i].fn;
	}

	return NULL;
}

/**
 * @brief The offsets of a block of lines in the content they were split from.
 *
 * @param content_lines   Lines of the content, without their newlines.
 * @param start_line      First line of the block.
 * @param end_line        One past its last line.
 * @param content_length  Length of the content.
 * @param start_pos       Receives the offset of the block.
 * @param end_pos         Receives the offset just past it, newline excluded.
 */

static void calculate_line_positions(const struct sp_strv *content_lines, int64_t start_line,
				     int64_t end_line, int64_t content_length, int64_t *start_pos,
				     int64_t *end_pos)
{
	int64_t start = 0, end = 0;
	int64_t i;

	for (i = 0; i < start_line && i < (int64_t)content_lines->len; i++)
		start += (int64_t)strlen(content_lines->items[i]) + 1;

	for (i = 0; i < end_line && i < (int64_t)content_lines->len; i++)
		end += (int64_t)strlen(content_lines->items[i]) + 1;
	end -= 1;

	*start_pos = start;
	*end_pos = end < content_length ? end : content_length;
}

/**
 * @brief Finds a normalised pattern among normalised lines.
 *
 * @param content                   Original content.
 * @param content_lines             Its lines.
 * @param content_normalized_lines  The same lines, normalised.
 * @param pattern                   Original pattern.
 * @param pattern_normalized        Normalised pattern.
 * @return Regions of the original content, struct fuzzy_match_span *.
 */

static struct sp_vec *find_normalized_matches(const char *content,
					      const struct sp_strv *content_lines,
					      const struct sp_strv *content_normalized_lines,
					      const char *pattern, const char *pattern_normalized)
{
	struct sp_strv *pattern_norm_lines = sp_split(pattern_normalized, "\n");
	int64_t num_pattern_lines = (int64_t)pattern_norm_lines->len;
	struct sp_vec *matches = sp_vec_new();
	int64_t i, j;

	/* Lines hold no newline: comparing them one by one equals comparing the joined blocks. */

	for (i = 0; i < (int64_t)content_normalized_lines->len - num_pattern_lines + 1; i++) {
		bool equal = true;

		for (j = 0; j < num_pattern_lines; j++) {
			if (!sp_streq(content_normalized_lines->items[i + j],
				      pattern_norm_lines->items[j])) {
				equal = false;
				break;
			}
		}

		if (equal) {
			int64_t start_pos, end_pos;

			calculate_line_positions(content_lines, i, i + num_pattern_lines,
						 (int64_t)strlen(content), &start_pos, &end_pos);
			sp_vec_push(matches, span_new(start_pos, end_pos));
		}
	}

	return matches;
}

/**
 * @brief Whether a byte is a space or a tab.
 *
 * @param c  Byte.
 * @return true for ' ' and '\t'.
 */

static bool is_blank(char c)
{
	return c == ' ' || c == '\t';
}

/**
 * @brief Maps regions of the blank-collapsed text back to the original.
 *
 * A best-effort mapping for the collapse of space and tab runs. A region
 * whose normalised text ends with a space is extended over the rest of the
 * original run; one that ends with another character is not, the following
 * blank being a word boundary.
 *
 * @param original            Original text.
 * @param normalized          Its blank-collapsed form.
 * @param normalized_matches  Regions of the normalised text.
 * @return Regions of the original text, struct fuzzy_match_span *.
 */

static struct sp_vec *map_normalized_positions(const char *original, const char *normalized,
					       const struct sp_vec *normalized_matches)
{
	int64_t orig_len = (int64_t)strlen(original);
	int64_t norm_len = (int64_t)strlen(normalized);
	int64_t *orig_to_norm, *norm_to_orig_start, *norm_to_orig_end;
	struct sp_vec *original_matches = sp_vec_new();
	int64_t orig_idx = 0, norm_idx = 0;
	int64_t i;
	size_t k;

	if (!normalized_matches->len)
		return original_matches;

	orig_to_norm = SP_NEW_N(int64_t, orig_len + 1);

	while (orig_idx < orig_len && norm_idx < norm_len) {
		if (original[orig_idx] == normalized[norm_idx]) {
			orig_to_norm[orig_idx] = norm_idx;
			orig_idx++;
			norm_idx++;
		} else if (is_blank(original[orig_idx]) && normalized[norm_idx] == ' ') {
			/* Advance in the normalised text once the whole run is consumed. */

			orig_to_norm[orig_idx] = norm_idx;
			orig_idx++;
			if (orig_idx < orig_len && !is_blank(original[orig_idx]))
				norm_idx++;
		} else {
			orig_to_norm[orig_idx] = norm_idx;
			orig_idx++;
		}
	}

	while (orig_idx < orig_len)
		orig_to_norm[orig_idx++] = norm_len;

	norm_to_orig_start = SP_NEW_N(int64_t, norm_len + 1);
	norm_to_orig_end = SP_NEW_N(int64_t, norm_len + 1);
	for (i = 0; i <= norm_len; i++) {
		norm_to_orig_start[i] = -1;
		norm_to_orig_end[i] = -1;
	}

	for (i = 0; i < orig_len; i++) {
		if (norm_to_orig_start[orig_to_norm[i]] == -1)
			norm_to_orig_start[orig_to_norm[i]] = i;
		norm_to_orig_end[orig_to_norm[i]] = i;
	}

	for (k = 0; k < normalized_matches->len; k++) {
		const struct fuzzy_match_span *m = static_cast<const struct fuzzy_match_span*>(normalized_matches->items[k]);
		int64_t norm_start = m->start, norm_end = m->end;
		int64_t orig_start, orig_end;

		if (norm_to_orig_start[norm_start] != -1) {
			orig_start = norm_to_orig_start[norm_start];
		} else {
			orig_start = orig_len;
			for (i = 0; i < orig_len; i++) {
				if (orig_to_norm[i] >= norm_start) {
					orig_start = i;
					break;
				}
			}
		}

		if (norm_end - 1 >= 0 && norm_to_orig_end[norm_end - 1] != -1)
			orig_end = norm_to_orig_end[norm_end - 1] + 1;
		else
			orig_end = orig_start + (norm_end - norm_start);

		if (norm_end < norm_len && normalized[norm_end - 1] == ' ') {
			while (orig_end < orig_len && is_blank(original[orig_end]))
				orig_end++;
		}

		sp_vec_push(original_matches,
			    span_new(orig_start, orig_end < orig_len ? orig_end : orig_len));
	}

	return original_matches;
}

/**
 * @brief Makes the leading whitespace of a line visible.
 *
 * Only the leading run: a tab becomes "→" and a space "·".
 *
 * @param line  Line.
 * @return The rendered line.
 */

static char *visualize_whitespace(const char *line)
{
	struct sp_buf *out = sp_buf_new();
	size_t i = 0;

	while (line[i] == ' ' || line[i] == '\t') {
		sp_buf_add(out, line[i] == '\t' ? "→" : "·");
		i++;
	}
	sp_buf_add(out, line + i);

	return sp_buf_str(out);
}

/** A content line and its similarity to the anchor. */

struct scored_line {
	double ratio;
	int64_t index;
};

/**
 * @brief Compares two scored lines by decreasing similarity.
 *
 * @param a    First line.
 * @param b    Second line.
 * @param ctx  Unused.
 * @return Negative when a is the more similar.
 */

static int scored_cmp(const void *a, const void *b, void *ctx)
{
	const struct scored_line *x = static_cast<const struct scored_line*>(a), *y = static_cast<const struct scored_line*>(b);

	return (y->ratio > x->ratio) - (y->ratio < x->ratio);
}

/**
 * @brief Shows the lines of a content closest to an old_string that did not match.
 *
 * The first non-blank line of old_string is the anchor; the lines whose
 * similarity to it exceeds 0.3 are shown with their context, numbered, best
 * first. When the best line differs from the anchor by whitespace only, both
 * are added with their leading whitespace made visible.
 *
 * @param old_string     Text that was not found.
 * @param content        Content of the file.
 * @param context_lines  Lines shown around each candidate; 2 by default.
 * @param max_results    Number of candidates kept; 3 by default.
 * @return The formatted sections, "" when nothing is close enough.
 */

const char *fuzzy_match_find_closest_lines(const char *old_string, const char *content,
					   int64_t context_lines, int64_t max_results)
{
	struct sp_strv *old_lines, *content_lines, *parts;
	struct sp_vec *scored, *top;
	struct sp_set *seen_ranges;
	const char *anchor;
	const char *best_line;
	char *result;
	size_t i;

	if (sp_empty(old_string) || sp_empty(content))
		return "";

	old_lines = sp_splitlines(old_string, false);
	content_lines = sp_splitlines(content, false);

	if (!old_lines->len || !content_lines->len)
		return "";

	anchor = sp_strip(old_lines->items[0]);
	if (sp_empty(anchor)) {
		anchor = NULL;
		for (i = 0; i < old_lines->len && !anchor; i++) {
			if (!sp_empty(sp_strip(old_lines->items[i])))
				anchor = sp_strip(old_lines->items[i]);
		}

		if (!anchor)
			return "";
	}

	scored = sp_vec_new();
	for (i = 0; i < content_lines->len; i++) {
		char *stripped = sp_strip(content_lines->items[i]);
		double ratio;

		if (sp_empty(stripped))
			continue;

		ratio = sp_ratio(anchor, stripped);
		if (ratio > 0.3) {
			struct scored_line *s = SP_NEW(struct scored_line);

			s->ratio = ratio;
			s->index = (int64_t)i;
			sp_vec_push(scored, s);
		}
	}

	if (!scored->len)
		return "";

	sp_vec_sort(scored, scored_cmp, NULL);
	top = sp_vec_slice(scored, 0, max_results);

	parts = sp_strv_new();
	seen_ranges = sp_set_new();
	for (i = 0; i < top->len; i++) {
		const struct scored_line *s = static_cast<const struct scored_line*>(top->items[i]);
		int64_t start = s->index - context_lines > 0 ? s->index - context_lines : 0;
		int64_t end = s->index + (int64_t)old_lines->len + context_lines;
		struct sp_strv *snippet;
		int64_t j;

		if (end > (int64_t)content_lines->len)
			end = (int64_t)content_lines->len;

		if (!sp_set_add(seen_ranges, sp_fmt("%lld:%lld", (long long)start, (long long)end)))
			continue;

		snippet = sp_strv_new();
		for (j = 0; j < end - start; j++)
			sp_strv_push(snippet, sp_fmt("%4lld| %s", (long long)(start + j + 1),
						     content_lines->items[start + j]));
		sp_strv_push(parts, sp_join("\n", snippet));
	}

	if (!parts->len)
		return "";

	result = sp_join("\n---\n", parts);

	/*
	 * When the best line equals the anchor once stripped but not raw, the
	 * failure is whitespace: show both lines with their leading whitespace
	 * visible so that the model copies the file's indentation.
	 */

	best_line = content_lines->items[((const struct scored_line *)top->items[0])->index];
	if (sp_streq(sp_strip(best_line), anchor) && !sp_streq(best_line, old_lines->items[0]))
		result = sp_fmt("%s\n\nWhitespace difference detected (→ = tab, · = space):\n"
				"  file has: %s\n"
				"  you sent: %s\n"
				"Use the exact whitespace shown in 'file has'.",
				result, visualize_whitespace(best_line),
				visualize_whitespace(old_lines->items[0]));

	return result;
}

/**
 * @brief The "Did you mean" suffix of a plain no-match error.
 *
 * Only for an error that starts with "Could not find" and a count of 0: the
 * other failures with no replacement (ambiguity, escape drift, identical
 * strings) have another cause and the snippet would mislead.
 *
 * @param error        Error of the failed edit; may be NULL.
 * @param match_count  Its match count.
 * @param old_string   Text that was not found.
 * @param content      Content of the file.
 * @return Text to append to the error, "" when there is nothing useful.
 */

const char *fuzzy_match_format_no_match_hint(const char *error, int64_t match_count,
					     const char *old_string, const char *content)
{
	const char *hint;

	if (match_count != 0)
		return "";

	if (sp_empty(error) || !sp_startswith(error, "Could not find"))
		return "";

	hint = fuzzy_match_find_closest_lines(old_string, content, 2, 3);
	if (sp_empty(hint))
		return "";

	return sp_cat("\n\nDid you mean one of these sections?\n", hint, NULL);
}
