/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Shell-like lexing: splits a command line into words with POSIX quoting
 * rules, and quotes words so a shell reads them back unchanged.
 *
 * The lexer always runs in POSIX mode with whitespace splitting: a word ends
 * at a blank, never at a character that is merely unusual.
 */

#ifndef SP_SHLEX_H
#define SP_SHLEX_H

#include <common/sp_core.h>
#include <common/sp_str.h>

/**
 * @brief Splits a command line into words: shlex.split(s).
 *
 * Quotes and backslashes are interpreted and removed; `#` is an ordinary
 * character.
 *
 * @param s  Command line.
 * @return The words; NULL with a pending error on failure.
 * @exception ValueError "No closing quotation" for an unbalanced quote,
 *            "No escaped character" for a trailing backslash, and
 *            "s argument must not be None" when s is NULL.
 */

Strv *sp_shlex_split(const char *s);

/**
 * @brief Splits a command line and drops comments: shlex.split(s, comments=True).
 *
 * A `#` outside quotes starts a comment that runs to the end of the line,
 * even in the middle of a word.
 *
 * @param s  Command line.
 * @return The words; NULL with a pending error on failure.
 * @exception ValueError as sp_shlex_split().
 */

Strv *sp_shlex_split_comments(const char *s);

/**
 * @brief Tokens of a lexer built with punctuation characters.
 *
 * This is list(lexer) for shlex.shlex(s, posix=True, punctuation_chars=...)
 * with whitespace_split set: a run of punctuation characters is a token of
 * its own (`a&&b` gives `a`, `&&`, `b`), and `#` starts a comment.
 *
 * @param s                  Command line; NULL reads as "".
 * @param punctuation_chars  ASCII characters that form operator tokens, e.g.
 *                           ";&|"; NULL or "" for none.
 * @return The tokens; NULL with a pending error on failure.
 * @exception ValueError "No closing quotation" or "No escaped character".
 */

Strv *sp_shlex_tokens(const char *s, const char *punctuation_chars);

/**
 * @brief Quotes one word for a POSIX shell: shlex.quote(s).
 *
 * A word made only of ASCII letters, digits and `_@%+=:,./-` is returned as
 * it is; anything else, the empty word included, goes in single quotes.
 *
 * @param s  Word; NULL reads as "".
 * @return The quoted word.
 */

char *sp_shlex_quote(const char *s);

/**
 * @brief Builds a command line from its words: shlex.join(argv).
 *
 * @param argv  Words; NULL reads as an empty list.
 * @return The quoted words separated by one space.
 */

char *sp_shlex_join(const Strv *argv);

#endif
