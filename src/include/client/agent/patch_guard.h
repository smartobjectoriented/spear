/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Refuses the fuzzy matches that rewrite literal text instead of whitespace.
 *
 * The Hermes matching chain (agent/hermes/fuzzy_match, kept unmodified) falls
 * back to strategies that strip leading whitespace or accept lines that are
 * only similar. In a unified diff the first column is a marker, not
 * indentation: a '+' line sent without its '+', or a ' ' context line sent as
 * an empty one, matched anyway, and the replacement dropped or grafted the
 * markers: a corrupt patch reported as a successful edit. The same similarity
 * let a model's diff-prefixed text match plain C lines and write the '+' into
 * the source.
 *
 * Two rules, applied only when the chain matched through a non-exact
 * strategy: diff content (hunk headers plus file headers) is matched exactly
 * or not at all, and no aligned line pair may differ by a leading '+' or '-'.
 * Both refuse the edit; nothing is repaired.
 */

#ifndef AGENT_PATCH_GUARD_H
#define AGENT_PATCH_GUARD_H

#include <common/sp.h>

#include <client/agent/hermes/fuzzy_match.h>

class Re;

/** @brief Refusal of an approximate match inside a unified diff. */

#define PATCH_GUARD_DIFF_EXACT_ONLY                                                          \
	"This file is a unified diff: old_string must match it exactly, first-column "       \
	"markers included (' ' for context, '+' for added, '-' for removed lines). "         \
	"Re-read the lines and copy them verbatim, or edit the source tree and "             \
	"regenerate the patch with the project's workflow."

/**
 * @brief Refusal of a match whose lines differ by a leading marker.
 *
 * A printf format taking, in this order: the 1-based line of old_string
 * (long long), then the quoted first character of that line and the quoted
 * first character of the file's line (both as sp_repr() gives them).
 */

#define PATCH_GUARD_MARKER_DRIFT                                                             \
	"old_string only resembles the file here: line %lld of old_string starts "           \
	"with %s where the file's line starts with %s. A leading "                           \
	"'+' or '-' is text, not indentation; copy the lines exactly as the file "           \
	"has them."

/**
 * @brief Pattern of a hunk header at the start of a line ("@@ -1,2 +3,4 @@").
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *patch_guard_diff_hunk(void);

/**
 * @brief Pattern of a file header at the start of a line ("--- x", "+++ x").
 *
 * @return The compiled pattern, shared and never modified.
 */

const Re *patch_guard_diff_file(void);

/**
 * @brief Whether a content is a unified diff.
 *
 * @param content  Content of a file.
 * @return true when it holds both a hunk header and a file header.
 */

bool patch_guard_is_unified_diff(const char *content);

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
			       const char *old_string);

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
			     const char *new_string, bool replace_all);

#endif
