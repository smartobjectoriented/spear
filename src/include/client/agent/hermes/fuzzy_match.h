/* SPDX-License-Identifier: MIT */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/fuzzy_match.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Fuzzy matching for file edits.
 *
 * Finds and replaces text through a chain of matching strategies that
 * tolerate the differences in whitespace, indentation and escaping common in
 * model-written code. The strategies are tried in this order, the first one
 * that matches deciding:
 *
 * 1. exact: plain string comparison;
 * 2. line_trimmed: leading and trailing whitespace of each line ignored;
 * 3. whitespace_normalized: runs of spaces and tabs collapsed to one space;
 * 4. indentation_flexible: indentation ignored entirely;
 * 5. escape_normalized: literal \n, \t and \r read as the characters;
 * 6. trimmed_boundary: whitespace of the first and last lines ignored;
 * 7. unicode_normalized: typographic quotes, dashes and spaces read as ASCII;
 * 8. block_anchor: first and last lines anchored, the middle by similarity;
 * 9. context_aware: every line similar enough to its aligned line.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/fuzzy_match module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#ifndef AGENT_HERMES_FUZZY_MATCH_H
#define AGENT_HERMES_FUZZY_MATCH_H

#include <common/sp.h>

/** @brief Error of an edit whose old_string and new_string are the same. */

#define FUZZY_MATCH_IDENTICAL_STRINGS_ERROR \
	"No edit was applied because old_string and new_string are identical. Provide the " \
	"existing text to replace in old_string and the changed replacement text in new_string."

/**
 * @brief One matched region of a content.
 *
 * Offsets are bytes into the content the strategy was given: take the region
 * with sp_slice(content, start, end).
 */

struct fuzzy_match_span {
	int64_t start; /**< First byte of the region. */
	int64_t end;   /**< One past its last byte. */
};

/** @brief What fuzzy_match_fuzzy_find_and_replace() returns. */

struct fuzzy_match_fuzzy_find_and_replace_result {
	const char *new_content; /**< Edited content; the original one on failure. */
	int64_t match_count;     /**< Number of replacements made; 0 on failure. */
	const char *strategy;    /**< Name of the strategy that matched; NULL on failure. */
	const char *error;       /**< Why nothing was replaced; NULL on success. */
};

/**
 * @brief A matching strategy.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return The matched regions as a vector of struct fuzzy_match_span *, in
 *         order of position; empty when the strategy finds nothing.
 */

typedef struct sp_vec *(*fuzzy_match_strategy_fn)(const char *content, const char *pattern);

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

const struct sp_map *fuzzy_match_unicode_map(void);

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
				    const char *new_string);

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
				   const char *new_string, bool replace_all);

/**
 * @brief Strategy 1: exact occurrences, not overlapping.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_exact(const char *content, const char *pattern);

/**
 * @brief Strategy 2: blocks of lines equal once each line is stripped.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_line_trimmed(const char *content, const char *pattern);

/**
 * @brief Strategy 3: occurrences once runs of spaces and tabs are one space.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_whitespace_normalized(const char *content,
							  const char *pattern);

/**
 * @brief Strategy 4: blocks of lines equal once their indentation is removed.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_indentation_flexible(const char *content,
							 const char *pattern);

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

struct sp_vec *fuzzy_match_strategy_escape_normalized(const char *content, const char *pattern);

/**
 * @brief Strategy 6: blocks equal once their first and last lines are stripped.
 *
 * @param content  Text to search in.
 * @param pattern  Text to find.
 * @return Vector of struct fuzzy_match_span *.
 */

struct sp_vec *fuzzy_match_strategy_trimmed_boundary(const char *content, const char *pattern);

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
						       const char *pattern);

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

struct sp_vec *fuzzy_match_strategy_block_anchor(const char *content, const char *pattern);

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

struct sp_vec *fuzzy_match_strategy_context_aware(const char *content, const char *pattern);

/**
 * @brief The strategy of a name, as the result's strategy field gives it.
 *
 * @param name  "exact", "line_trimmed", ... "context_aware".
 * @return The strategy; NULL for an unknown name.
 */

fuzzy_match_strategy_fn fuzzy_match_strategy_lookup(const char *name);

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
					   int64_t context_lines, int64_t max_results);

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
					     const char *old_string, const char *content);

#endif
