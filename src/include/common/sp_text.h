/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Text layout and markup escaping: paragraph wrapping and filling, shortening
 * with a placeholder, common-indentation removal, line prefixing, tab
 * expansion, and HTML escaping with the full HTML5 character references.
 *
 * Widths and lengths count code points.
 */

#ifndef SP_TEXT_H
#define SP_TEXT_H

#include <common/sp_core.h>
#include <common/sp_str.h>

/** Wrapping options. Start from SP_TEXT_WRAP_DEFAULTS and change what differs. */

struct sp_text_wrap_opts {
	int64_t width;                 /**< Longest line allowed, indent included (70). */
	const char *initial_indent;    /**< Prefix of the first line; NULL reads as "". */
	const char *subsequent_indent; /**< Prefix of the other lines; NULL reads as "". */
	bool expand_tabs;              /**< Turn tabs into spaces up to the next tab stop (true). */
	bool replace_whitespace;       /**< ASCII whitespace becomes spaces (true). */
	bool fix_sentence_endings;     /**< Two spaces after "x." "x!" "x?" (false). */
	bool break_long_words;         /**< Cut words longer than a line (true). */
	bool drop_whitespace;          /**< Drop whitespace at both ends of every line (true). */
	bool break_on_hyphens;         /**< Break after a compound's hyphen (true). */
	int64_t tabsize;               /**< Distance between tab stops (8). */
	int64_t max_lines;             /**< Lines kept; negative: no limit (-1). */
	const char *placeholder;       /**< Ends a truncation; NULL: " [...]". */
};

#define SP_TEXT_WRAP_DEFAULTS                                                           \
	{                                                                               \
		.width = 70, .expand_tabs = true, .replace_whitespace = true,           \
		.break_long_words = true, .drop_whitespace = true,                      \
		.break_on_hyphens = true, .tabsize = 8, .max_lines = -1,                \
	}

/**
 * @brief Decides whether a line receives the prefix.
 *
 * @param ctx   Caller's context.
 * @param line  One line, its end of line included.
 * @return true to prefix the line.
 */

typedef bool (*sp_text_line_fn)(void *ctx, const char *line);

/**
 * @brief Wraps one paragraph into lines no longer than the width.
 *
 * @param text  Paragraph.
 * @param opts  Options; NULL for the defaults.
 * @return The lines, without ends of line; NULL with a pending error.
 * @exception ValueError when the width is not positive, or when the
 *            placeholder does not fit on a line.
 */

Strv *sp_text_wrap(const char *text, const struct sp_text_wrap_opts *opts);

/**
 * @brief Wraps one paragraph at a given width, everything else by default.
 *
 * @param text   Paragraph.
 * @param width  Longest line allowed.
 * @return The lines; NULL with a pending error.
 * @exception ValueError when the width is not positive.
 */

Strv *sp_text_wrap_width(const char *text, int64_t width);

/**
 * @brief Wraps one paragraph and joins the lines with newlines.
 *
 * @param text  Paragraph.
 * @param opts  Options; NULL for the defaults.
 * @return The filled paragraph; NULL with a pending error.
 * @exception ValueError as sp_text_wrap().
 */

char *sp_text_fill(const char *text, const struct sp_text_wrap_opts *opts);

/**
 * @brief Collapses whitespace and truncates to one line of at most width.
 *
 * Whole words are kept as far as they fit, then the placeholder is appended.
 *
 * @param text   Text to shorten.
 * @param width  Longest result allowed.
 * @param opts   Options (placeholder, break rules); width and max_lines are
 *               ignored. NULL for the defaults.
 * @return The shortened text; NULL with a pending error.
 * @exception ValueError when the placeholder is longer than the width.
 */

char *sp_text_shorten(const char *text, int64_t width, const struct sp_text_wrap_opts *opts);

/**
 * @brief Removes the leading whitespace common to every non-blank line.
 *
 * Tabs and spaces are distinct. Lines made only of spaces and tabs become
 * empty and do not count.
 *
 * @param text  Text to dedent.
 * @return The dedented text.
 */

char *sp_text_dedent(const char *text);

/**
 * @brief Adds a prefix at the start of the selected lines.
 *
 * @param text       Text to indent.
 * @param prefix     Prefix to add.
 * @param predicate  Selects the lines; NULL selects those that are not
 *                   only whitespace.
 * @param ctx        Context of the predicate.
 * @return The indented text.
 */

char *sp_text_indent(const char *text, const char *prefix, sp_text_line_fn predicate, void *ctx);

/**
 * @brief Replaces tabs by spaces up to the next tab stop.
 *
 * The column restarts after each line feed or carriage return.
 *
 * @param text     Text to expand.
 * @param tabsize  Distance between tab stops; 0 or less removes the tabs.
 * @return The expanded text.
 */

char *sp_text_expandtabs(const char *text, int64_t tabsize);

/**
 * @brief Replaces "&", "<" and ">" by character references.
 *
 * @param s      Text to escape.
 * @param quote  Also replace the double quote and the apostrophe.
 * @return The escaped text.
 */

char *sp_html_escape(const char *s, bool quote);

/**
 * @brief Replaces named and numeric character references by their characters.
 *
 * Follows the HTML5 rules, including references without a final ";", the
 * longest known name at the start of an unknown one, and the remapping of
 * invalid numbers.
 *
 * @param s  Text to unescape.
 * @return The unescaped text.
 */

char *sp_html_unescape(const char *s);

#endif
