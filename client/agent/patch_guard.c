/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Refuses the fuzzy matches that rewrite literal text instead of whitespace:
 * diff content is matched exactly or not at all, and no aligned line pair may
 * differ by a leading '+' or '-'.
 */

#include "agent/patch_guard.h"

#include "sp_re.h"

const struct sp_re *patch_guard_diff_hunk(void)
{
	return sp_re_compile("^@@ -\\d+(,\\d+)? \\+\\d+(,\\d+)? @@", SP_RE_M);
}

const struct sp_re *patch_guard_diff_file(void)
{
	return sp_re_compile("^(---|\\+\\+\\+) \\S", SP_RE_M);
}

bool patch_guard_is_unified_diff(const char *content)
{
	return sp_re_search(patch_guard_diff_hunk(), content) &&
	       sp_re_search(patch_guard_diff_file(), content);
}

/**
 * @brief The first character of a line once its spaces and tabs are skipped.
 *
 * @param line  One line.
 * @return That character, or "" for a blank line.
 */

static char *lead(const char *line)
{
	return sp_cpslice(sp_lstrip_chars(line, " \t"), 0, 1);
}

/**
 * @brief Whether a lead character is a diff marker.
 *
 * @param c  Lead character.
 * @return true for "+" and "-".
 */

static bool is_marker(const char *c)
{
	return sp_streq(c, "+") || sp_streq(c, "-");
}

char *patch_guard_marker_drift(const char *content, const struct sp_vec *matches,
			       const char *old_string)
{
	struct sp_strv *pattern_lines = sp_split(old_string, "\n");
	size_t i, j;

	for (i = 0; i < matches->len; i++) {
		const struct fuzzy_match_span *span = matches->items[i];
		struct sp_strv *found = sp_split(sp_slice(content, span->start, span->end), "\n");

		for (j = 0; j < pattern_lines->len && j < found->len; j++) {
			char *a = lead(pattern_lines->items[j]);
			char *b = lead(found->items[j]);

			if (!sp_streq(a, b) && (is_marker(a) || is_marker(b)))
				return sp_fmt(PATCH_GUARD_MARKER_DRIFT, (long long)(j + 1),
					      sp_repr(a), sp_repr(b));
		}
	}

	return NULL;
}

struct fuzzy_match_fuzzy_find_and_replace_result
patch_guard_find_and_replace(const char *content, const char *old_string,
			     const char *new_string, bool replace_all)
{
	struct fuzzy_match_fuzzy_find_and_replace_result r, refused;
	fuzzy_match_strategy_fn strategy;
	char *refusal;

	r = fuzzy_match_fuzzy_find_and_replace(content, old_string, new_string, replace_all);
	if (r.error || !r.match_count || sp_streq(r.strategy, "exact"))
		return r;

	refused.new_content = content;
	refused.match_count = 0;
	refused.strategy = NULL;

	if (patch_guard_is_unified_diff(content)) {
		refused.error = PATCH_GUARD_DIFF_EXACT_ONLY;

		return refused;
	}

	strategy = fuzzy_match_strategy_lookup(r.strategy);
	refusal = patch_guard_marker_drift(content, strategy(content, old_string), old_string);
	if (refusal) {
		refused.error = refusal;

		return refused;
	}

	return r;
}
