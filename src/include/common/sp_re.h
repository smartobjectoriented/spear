/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Regular expressions with the syntax and the matching rules of the `re`
 * module on text patterns, implemented on PCRE2.
 *
 * Patterns are written exactly as in the original sources: (?P<name>...),
 * (?P=name), \Z, \uXXXX, inline flags, {,n}, verbose mode. \d, \w, \s and \b
 * are Unicode-aware unless SP_RE_A is given.
 *
 * Naming: sp_re_<op>(re, ...) works on a compiled pattern and
 * sp_re_<op>_p(pattern, flags, ...) is the same operation on the pattern
 * text, the form of re.search(r"...", s). sp_re_<op>_at() takes a start
 * offset, as pattern.search(s, pos). Accessors of a match are sp_match_*().
 *
 * sp_re_compile() caches by (pattern, flags), so compiling a literal at each
 * use is cheap: a module-level constant becomes a call at the point of use.
 *
 * Offsets are bytes into the UTF-8 subject, never code points. A NULL
 * subject reads as "". A NULL pattern object or a NULL match is accepted
 * everywhere and gives the "nothing" answer (NULL, -1, 0), which lets calls
 * be chained: sp_match_group(sp_re_search_p("(\\d+)", 0, s), 1).
 *
 * A match is "not found" when a function returns NULL without a pending
 * error; an invalid pattern returns NULL with ReError pending.
 *
 * Differences that remain: a byte that is not valid UTF-8 in the subject is
 * matched by nothing and no match extends across it; SP_RE_A with SP_RE_I
 * still folds the case of non-ASCII letters (k matches U+212A); character
 * properties are those of the Unicode version PCRE2 was built with; a
 * repetition count is limited to 65535; a look-behind whose alternatives
 * have different fixed lengths is accepted; \N{...} and scoped (?a:...) /
 * (?u:...) are rejected.
 */

#ifndef SP_RE_H
#define SP_RE_H

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

#define SP_RE_I 2   /**< Case-insensitive matching (re.I, re.IGNORECASE). */
#define SP_RE_M 8   /**< ^ and $ match at every line (re.M, re.MULTILINE). */
#define SP_RE_S 16  /**< The dot matches a newline too (re.S, re.DOTALL). */
#define SP_RE_U 32  /**< Unicode classes: the default, accepted and ignored. */
#define SP_RE_X 64  /**< Verbose: white space and # comments are ignored. */
#define SP_RE_A 256 /**< \d, \w, \s and \b match ASCII only (re.A, re.ASCII). */

/** Raised for a pattern or a replacement template that is not valid. */

SP_EXC_DECLARE(ReError);

struct sp_re;
struct sp_match;

/**
 * @brief Computes the replacement of one match for sp_re_sub_fn().
 *
 * @param m    The match being replaced.
 * @param ctx  The pointer given with the callback.
 * @return The replacement text; NULL without a pending error reads as "",
 *         NULL with a pending error stops the substitution.
 */

typedef char *(*sp_re_repl_fn)(const struct sp_match *m, void *ctx);

/**
 * @brief Compiles a pattern, or returns the cached object of an earlier call.
 *
 * @param pattern  Pattern text; NULL reads as "".
 * @param flags    Bitwise or of SP_RE_*; inline flags of the pattern add to it.
 * @return The compiled pattern, shared and immutable; NULL with a pending
 *         error when the pattern is not valid.
 * @exception ReError with the message "<reason> at position <n>", the
 *            position counting characters.
 */

struct sp_re *sp_re_compile(const char *pattern, int flags);

/**
 * @brief The text the pattern was compiled from (pattern.pattern).
 *
 * @param re  Compiled pattern.
 * @return The pattern text, NULL when re is NULL.
 */

const char *sp_re_pattern(const struct sp_re *re);

/**
 * @brief The flags in effect, inline flags included (pattern.flags).
 *
 * @param re  Compiled pattern.
 * @return Bitwise or of SP_RE_*, with SP_RE_U unless SP_RE_A is set.
 */

int sp_re_flags(const struct sp_re *re);

/**
 * @brief Number of capturing groups (pattern.groups).
 *
 * @param re  Compiled pattern.
 * @return The count, 0 when re is NULL.
 */

size_t sp_re_groups(const struct sp_re *re);

/**
 * @brief Number of a named group (pattern.groupindex[name]).
 *
 * @param re    Compiled pattern.
 * @param name  Group name.
 * @return The group number, -1 when the pattern has no such group.
 */

ssize_t sp_re_group_index(const struct sp_re *re, const char *name);

/**
 * @brief First match anywhere in the subject (pattern.search).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_search(const struct sp_re *re, const char *s);

/**
 * @brief Match at the very start of the subject (pattern.match).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_match(const struct sp_re *re, const char *s);

/**
 * @brief Match of the whole subject (pattern.fullmatch).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_fullmatch(const struct sp_re *re, const char *s);

/**
 * @brief First match at or after a byte offset (pattern.search(s, pos)).
 *
 * The subject is not cut: ^ still means its real start and a lookbehind sees
 * the text before pos.
 *
 * @param re   Compiled pattern.
 * @param s    Subject.
 * @param pos  Byte offset where the search starts, clamped to the length.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_search_at(const struct sp_re *re, const char *s, size_t pos);

/**
 * @brief Match starting exactly at a byte offset (pattern.match(s, pos)).
 *
 * @param re   Compiled pattern.
 * @param s    Subject.
 * @param pos  Byte offset of the match, clamped to the length.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_match_at(const struct sp_re *re, const char *s, size_t pos);

/**
 * @brief Match from a byte offset to the end (pattern.fullmatch(s, pos)).
 *
 * @param re   Compiled pattern.
 * @param s    Subject.
 * @param pos  Byte offset of the match, clamped to the length.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_fullmatch_at(const struct sp_re *re, const char *s, size_t pos);

/**
 * @brief Every non-overlapping match, left to right (pattern.finditer).
 *
 * An empty match is reported wherever one is possible, including right
 * after a non-empty match.
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return A vector of struct sp_match *, empty when nothing matches; NULL
 *         only when re is NULL.
 */

struct sp_vec *sp_re_finditer(const struct sp_re *re, const char *s);

/**
 * @brief The text of every match (pattern.findall).
 *
 * Gives the whole match when the pattern has no group, and group 1 when it
 * has exactly one ("" where the group did not take part). A pattern with
 * several groups has no flat answer: use sp_re_finditer().
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The texts in order; NULL with a pending error.
 * @exception ValueError when the pattern has more than one group.
 */

struct sp_strv *sp_re_findall(const struct sp_re *re, const char *s);

/**
 * @brief Replaces the matches by a template (pattern.sub).
 *
 * The template takes \1 to \99, \g<1>, \g<name>, \g<0>, the escapes \n \r \t
 * \f \v \a \b \\ and octal escapes; a group that did not take part expands
 * to nothing. Any other backslash followed by a letter is an error.
 *
 * @param re     Compiled pattern.
 * @param repl   Replacement template; NULL reads as "".
 * @param s      Subject.
 * @param count  Maximum number of replacements, 0 for all of them.
 * @return The new text; NULL with a pending error.
 * @exception ReError for a template that is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_re_sub(const struct sp_re *re, const char *repl, const char *s, int64_t count);

/**
 * @brief sp_re_sub() that also reports how many replacements were made.
 *
 * @param re     Compiled pattern.
 * @param repl   Replacement template.
 * @param s      Subject.
 * @param count  Maximum number of replacements, 0 for all of them.
 * @param n      Receives the number of replacements; may be NULL.
 * @return The new text; NULL with a pending error.
 * @exception ReError for a template that is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_re_subn(const struct sp_re *re, const char *repl, const char *s, int64_t count,
		 size_t *n);

/**
 * @brief Replaces the matches by what a callback returns (sub with a function).
 *
 * @param re     Compiled pattern.
 * @param fn     Called once per match, in order.
 * @param ctx    Passed to fn.
 * @param s      Subject.
 * @param count  Maximum number of replacements, 0 for all of them.
 * @return The new text; NULL with the error fn left pending.
 */

char *sp_re_sub_fn(const struct sp_re *re, sp_re_repl_fn fn, void *ctx, const char *s,
		   int64_t count);

/**
 * @brief Splits the subject at the matches (pattern.split).
 *
 * The text of every capturing group is inserted after the piece that
 * precedes its match, as a NULL item when the group did not take part.
 *
 * @param re        Compiled pattern.
 * @param s         Subject.
 * @param maxsplit  Maximum number of splits, 0 for no limit.
 * @return The pieces, at least one; NULL only when re is NULL.
 */

struct sp_strv *sp_re_split(const struct sp_re *re, const char *s, int64_t maxsplit);

/**
 * @brief Backslash-escapes the characters that are special in a pattern.
 *
 * @param s  Any text.
 * @return The text matching s literally once used in a pattern (re.escape).
 */

char *sp_re_escape(const char *s);

/**
 * @brief re.search(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_search_p(const char *pattern, int flags, const char *s);

/**
 * @brief re.match(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_match_p(const char *pattern, int flags, const char *s);

/**
 * @brief re.fullmatch(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_fullmatch_p(const char *pattern, int flags, const char *s);

/**
 * @brief re.finditer(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return A vector of struct sp_match *; NULL with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_vec *sp_re_finditer_p(const char *pattern, int flags, const char *s);

/**
 * @brief re.findall(pattern, s, flags); see sp_re_findall().
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The texts in order; NULL with a pending error.
 * @exception ReError when the pattern is not valid.
 * @exception ValueError when the pattern has more than one group.
 */

struct sp_strv *sp_re_findall_p(const char *pattern, int flags, const char *s);

/**
 * @brief re.sub(pattern, repl, s, count, flags); see sp_re_sub().
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param repl     Replacement template.
 * @param s        Subject.
 * @param count    Maximum number of replacements, 0 for all of them.
 * @return The new text; NULL with a pending error.
 * @exception ReError when the pattern or the template is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_re_sub_p(const char *pattern, int flags, const char *repl, const char *s,
		  int64_t count);

/**
 * @brief re.subn(pattern, repl, s, count, flags); see sp_re_subn().
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param repl     Replacement template.
 * @param s        Subject.
 * @param count    Maximum number of replacements, 0 for all of them.
 * @param n        Receives the number of replacements; may be NULL.
 * @return The new text; NULL with a pending error.
 * @exception ReError when the pattern or the template is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_re_subn_p(const char *pattern, int flags, const char *repl, const char *s,
		   int64_t count, size_t *n);

/**
 * @brief re.sub(pattern, function, s, count, flags); see sp_re_sub_fn().
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param fn       Called once per match, in order.
 * @param ctx      Passed to fn.
 * @param s        Subject.
 * @param count    Maximum number of replacements, 0 for all of them.
 * @return The new text; NULL with a pending error.
 * @exception ReError when the pattern is not valid.
 */

char *sp_re_sub_fn_p(const char *pattern, int flags, sp_re_repl_fn fn, void *ctx,
		     const char *s, int64_t count);

/**
 * @brief re.split(pattern, s, maxsplit, flags); see sp_re_split().
 *
 * @param pattern   Pattern text.
 * @param flags     Bitwise or of SP_RE_*.
 * @param s         Subject.
 * @param maxsplit  Maximum number of splits, 0 for no limit.
 * @return The pieces; NULL with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_strv *sp_re_split_p(const char *pattern, int flags, const char *s, int64_t maxsplit);

/**
 * @brief Text of a group (m.group(index), m[index]).
 *
 * @param m      Match; NULL gives NULL.
 * @param index  0 for the whole match, else the group number.
 * @return The text; NULL when the group did not take part in the match or
 *         does not exist.
 */

const char *sp_match_group(const struct sp_match *m, size_t index);

/**
 * @brief Text of a named group (m.group("name")).
 *
 * @param m     Match; NULL gives NULL.
 * @param name  Group name.
 * @return The text; NULL when the group did not take part in the match or
 *         does not exist.
 */

const char *sp_match_named(const struct sp_match *m, const char *name);

/**
 * @brief Byte offset where a group starts (m.start(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @return The offset in the subject; -1 when the group did not take part,
 *         does not exist, or m is NULL.
 */

ssize_t sp_match_start(const struct sp_match *m, size_t index);

/**
 * @brief Byte offset just after a group (m.end(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @return The offset in the subject; -1 when the group did not take part,
 *         does not exist, or m is NULL.
 */

ssize_t sp_match_end(const struct sp_match *m, size_t index);

/**
 * @brief Byte offset where a named group starts (m.start("name")).
 *
 * @param m     Match.
 * @param name  Group name.
 * @return The offset, -1 as for sp_match_start().
 */

ssize_t sp_match_start_named(const struct sp_match *m, const char *name);

/**
 * @brief Byte offset just after a named group (m.end("name")).
 *
 * @param m     Match.
 * @param name  Group name.
 * @return The offset, -1 as for sp_match_end().
 */

ssize_t sp_match_end_named(const struct sp_match *m, const char *name);

/**
 * @brief Both offsets of a group (m.span(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @param start  Receives the start offset or -1; may be NULL.
 * @param end    Receives the end offset or -1; may be NULL.
 * @return True when the group took part in the match.
 */

bool sp_match_span(const struct sp_match *m, size_t index, ssize_t *start, ssize_t *end);

/**
 * @brief Number of capturing groups of the pattern that matched.
 *
 * @param m  Match.
 * @return The count, 0 when m is NULL.
 */

size_t sp_match_ngroups(const struct sp_match *m);

/**
 * @brief The text of groups 1 to n (m.groups()).
 *
 * @param m  Match.
 * @return One item per group, NULL where the group did not take part; NULL
 *         when m is NULL.
 */

struct sp_strv *sp_match_groups(const struct sp_match *m);

/**
 * @brief The named groups (m.groupdict()).
 *
 * @param m  Match.
 * @return A dict from group name to its text, None where the group did not
 *         take part, in the order of the pattern; NULL when m is NULL.
 */

sp_val *sp_match_groupdict(const struct sp_match *m);

/**
 * @brief Number of the capturing group that closed last (m.lastindex).
 *
 * Deduced from the offsets: when two groups end at the same place the
 * enclosing one wins, else the one written later in the pattern.
 *
 * @param m  Match.
 * @return The group number, 0 when no group took part or m is NULL.
 */

size_t sp_match_lastindex(const struct sp_match *m);

/**
 * @brief Name of the capturing group that closed last (m.lastgroup).
 *
 * @param m  Match.
 * @return The name; NULL when that group has no name or no group took part.
 */

const char *sp_match_lastgroup(const struct sp_match *m);

/**
 * @brief The subject the match was found in (m.string).
 *
 * @param m  Match.
 * @return The pointer given to the matching function, "" when that was NULL.
 */

const char *sp_match_string(const struct sp_match *m);

/**
 * @brief The pattern that produced the match (m.re).
 *
 * @param m  Match.
 * @return The compiled pattern, NULL when m is NULL.
 */

const struct sp_re *sp_match_re(const struct sp_match *m);

/**
 * @brief Expands a replacement template on one match (m.expand).
 *
 * @param m     Match.
 * @param repl  Template, in the syntax of sp_re_sub().
 * @return The expanded text; NULL with a pending error, or when m is NULL.
 * @exception ReError for a template that is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_match_expand(const struct sp_match *m, const char *repl);

#endif
