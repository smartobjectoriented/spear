/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Refuses the fuzzy matches that rewrite literal text instead of whitespace:
 * diff content is matched exactly or not at all, and no aligned line pair may
 * differ by a leading '+' or '-'.
 */

#include <client/agent/patch_guard.h>

#include <common/sp_re.h>

/**
 * @brief Pattern of a hunk header at the start of a line ("@@ -1,2 +3,4 @@").
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *patch_guard_diff_hunk(void)
{
	return Re::compile("^@@ -\\d+(,\\d+)? \\+\\d+(,\\d+)? @@", SP_RE_M);
}

/**
 * @brief Pattern of a file header at the start of a line ("--- x", "+++ x").
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *patch_guard_diff_file(void)
{
	return Re::compile("^(---|\\+\\+\\+) \\S", SP_RE_M);
}

/**
 * @brief Whether a content is a unified diff.
 *
 * @param content  Content of a file.
 * @return true when it holds both a hunk header and a file header.
 */

bool patch_guard_is_unified_diff(const char *content)
{
	return patch_guard_diff_hunk()->search(content) &&
	       patch_guard_diff_file()->search(content);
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

/**
 * @brief The refusal for a match whose lines differ by a leading +/- marker.
 *
 * Each matched region is aligned line by line with old_string; the first
 * character after spaces and tabs is compared, and a pair that differs with
 * a '+' or a '-' on either side is refused.
 *
 * @param content     Content the match was found in.
 * @param matches     Vector of struct fuzzy_match_span *, as a strategy
 *                    returned it.
 * @param old_string  Text that was searched for.
 * @return The refusal for the first such pair; NULL when there is none.
 */

char *patch_guard_marker_drift(const char *content, const Vec *matches,
			       const char *old_string)
{
	Strv *pattern_lines = sp_split(old_string, "\n");
	size_t i, j;

	for (i = 0; i < matches->len; i++) {
		const struct fuzzy_match_span *span = static_cast<const struct fuzzy_match_span*>(matches->items[i]);
		Strv *found = sp_split(sp_slice(content, span->start, span->end), "\n");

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

/**
 * @brief Fuzzy find and replace, with the two literal-text rules on top.
 *
 * An error, no match and an exact match are returned as the chain gave
 * them. A match through another strategy is refused when the content is a
 * unified diff or when a matched line drifts by a marker: the result then
 * holds the original content, a count of 0, no strategy and the refusal.
 *
 * @param content      Content of the file.
 * @param old_string   Text to find.
 * @param new_string   Replacement text.
 * @param replace_all  Replace every occurrence instead of requiring one.
 * @return The edited content, the count and the strategy, or the error.
 */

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
