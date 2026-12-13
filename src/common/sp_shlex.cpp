/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shell-like lexing. The lexer is a character-driven state machine; it works
 * on bytes, which is exact for UTF-8 because every character it gives a
 * meaning to is ASCII.
 */

#include <common/sp_shlex.h>

/* Lexer states that are not the quote or escape character being processed. */

#define STATE_EOF 0
#define STATE_BLANK ' '
#define STATE_WORD 'a'
#define STATE_PUNCT 'c'

/**
 * @brief Lexer over one command line.
 */

struct lexer {
	const char *next;       /**< Next unread byte. */
	const char *commenters; /**< Characters that start a comment. */
	const char *punct;      /**< Characters that form operator tokens. */
	int state;              /**< STATE_*, or the open quote or escape character. */
	int pushback;           /**< Character read ahead, -1 when there is none. */
};

/**
 * @brief Tells whether a character belongs to a set.
 *
 * @param set  Characters of the set.
 * @param c    Character, never 0.
 * @return true when c is in set.
 */

static bool in_set(const char *set, int c)
{
	return strchr(set, c) != NULL;
}

/**
 * @brief Tells whether a character separates words.
 *
 * @param c  Character.
 * @return true for a space, a tab, a carriage return and a newline.
 */

static bool is_blank(int c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/**
 * @brief Tells whether a character opens or closes a quoted section.
 *
 * @param c  Character.
 * @return true for a single and a double quote.
 */

static bool is_quote(int c)
{
	return c == '\'' || c == '"';
}

/**
 * @brief Reads the next character.
 *
 * @param lx  Lexer.
 * @return The character, 0 at the end of the input.
 */

static int next_char(struct lexer *lx)
{
	int c;

	if (lx->pushback >= 0) {
		c = lx->pushback;
		lx->pushback = -1;

		return c;
	}

	if (!*lx->next)
		return 0;

	return (unsigned char)*lx->next++;
}

/**
 * @brief Skips the rest of the current line, its newline included.
 *
 * @param lx  Lexer.
 */

static void skip_line(struct lexer *lx)
{
	while (*lx->next && *lx->next != '\n')
		lx->next++;

	if (*lx->next)
		lx->next++;
}

/**
 * @brief Reads one token.
 *
 * @param lx     Lexer.
 * @param token  Receives the token.
 * @return 1 when a token was read, 0 at the end of the input, -1 with a
 *         pending error.
 * @exception ValueError for an unbalanced quote or a trailing backslash.
 */

static int read_token(struct lexer *lx, char **token)
{
	struct sp_buf *buf = sp_buf_new();
	bool quoted = false;
	int escaped_state = STATE_BLANK;
	int c;

	for (;;) {
		c = next_char(lx);

		if (lx->state == STATE_EOF) {
			break;
		} else if (lx->state == STATE_BLANK) {
			if (!c) {
				lx->state = STATE_EOF;
				break;
			} else if (is_blank(c)) {
				if (buf->len || quoted)
					break;
			} else if (in_set(lx->commenters, c)) {
				skip_line(lx);
			} else if (c == '\\') {
				escaped_state = STATE_WORD;
				lx->state = c;
			} else if (in_set(lx->punct, c)) {
				sp_buf_addc(buf, (char)c);
				lx->state = STATE_PUNCT;
			} else if (is_quote(c)) {
				lx->state = c;
			} else {
				sp_buf_addc(buf, (char)c);
				lx->state = STATE_WORD;
			}
		} else if (is_quote(lx->state)) {
			quoted = true;

			if (!c)
				return SP_RAISE_INT(&ValueError, "No closing quotation");

			if (c == lx->state) {
				lx->state = STATE_WORD;
			} else if (c == '\\' && lx->state == '"') {
				escaped_state = lx->state;
				lx->state = c;
			} else {
				sp_buf_addc(buf, (char)c);
			}
		} else if (lx->state == '\\') {
			if (!c)
				return SP_RAISE_INT(&ValueError, "No escaped character");

			/* Inside quotes only the quote and the backslash can be escaped. */

			if (is_quote(escaped_state) && c != lx->state && c != escaped_state)
				sp_buf_addc(buf, (char)lx->state);

			sp_buf_addc(buf, (char)c);
			lx->state = escaped_state;
		} else {
			if (!c) {
				lx->state = STATE_EOF;
				break;
			} else if (is_blank(c)) {
				lx->state = STATE_BLANK;

				if (buf->len || quoted)
					break;
			} else if (in_set(lx->commenters, c)) {
				skip_line(lx);
				lx->state = STATE_BLANK;

				if (buf->len || quoted)
					break;
			} else if (lx->state == STATE_PUNCT) {
				if (in_set(lx->punct, c)) {
					sp_buf_addc(buf, (char)c);
				} else {
					lx->pushback = c;
					lx->state = STATE_BLANK;
					break;
				}
			} else if (is_quote(c)) {
				lx->state = c;
			} else if (c == '\\') {
				escaped_state = STATE_WORD;
				lx->state = c;
			} else if (!in_set(lx->punct, c)) {
				sp_buf_addc(buf, (char)c);
			} else {
				lx->pushback = c;
				lx->state = STATE_BLANK;

				if (buf->len || quoted)
					break;
			}
		}
	}

	if (!quoted && !buf->len)
		return 0;

	*token = sp_strdup(sp_buf_str(buf));

	return 1;
}

/**
 * @brief Reads every token of a command line.
 *
 * @param s           Command line.
 * @param commenters  Characters that start a comment.
 * @param punct       Characters that form operator tokens.
 * @return The tokens; NULL with a pending error.
 * @exception ValueError for an unbalanced quote or a trailing backslash.
 */

static struct sp_strv *lex(const char *s, const char *commenters, const char *punct)
{
	struct lexer lx = { s, commenters, punct, STATE_BLANK, -1 };
	struct sp_strv *tokens = sp_strv_new();
	char *token = NULL;
	int rc;

	while ((rc = read_token(&lx, &token)) > 0)
		sp_strv_push(tokens, token);

	return rc < 0 ? NULL : tokens;
}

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

struct sp_strv *sp_shlex_split(const char *s)
{
	if (!s)
		return static_cast<sp_strv*>(sp_raise(&ValueError, "s argument must not be None"));

	return lex(s, "", "");
}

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

struct sp_strv *sp_shlex_split_comments(const char *s)
{
	if (!s)
		return static_cast<sp_strv*>(sp_raise(&ValueError, "s argument must not be None"));

	return lex(s, "#", "");
}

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

struct sp_strv *sp_shlex_tokens(const char *s, const char *punctuation_chars)
{
	return lex(s ? s : "", "#", punctuation_chars ? punctuation_chars : "");
}

/**
 * @brief Quotes one word for a POSIX shell: shlex.quote(s).
 *
 * A word made only of ASCII letters, digits and `_@%+=:,./-` is returned as
 * it is; anything else, the empty word included, goes in single quotes.
 *
 * @param s  Word; NULL reads as "".
 * @return The quoted word.
 */

char *sp_shlex_quote(const char *s)
{
	struct sp_buf *buf;
	const char *p;
	bool safe = true;

	if (sp_empty(s))
		return sp_strdup("''");

	for (p = s; *p && safe; p++) {
		unsigned char c = (unsigned char)*p;

		safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		       strchr("_@%+=:,./-", c) != NULL;
	}

	if (safe)
		return sp_strdup(s);

	/* A single quote cannot be escaped inside single quotes: it goes in double ones. */

	buf = sp_buf_new();
	sp_buf_addc(buf, '\'');

	for (p = s; *p; p++) {
		if (*p == '\'')
			sp_buf_add(buf, "'\"'\"'");
		else
			sp_buf_addc(buf, *p);
	}

	sp_buf_addc(buf, '\'');

	return sp_strdup(sp_buf_str(buf));
}

/**
 * @brief Builds a command line from its words: shlex.join(argv).
 *
 * @param argv  Words; NULL reads as an empty list.
 * @return The quoted words separated by one space.
 */

char *sp_shlex_join(const struct sp_strv *argv)
{
	struct sp_strv *quoted = sp_strv_new();
	size_t i;

	for (i = 0; argv && i < argv->len; i++)
		sp_strv_push(quoted, sp_shlex_quote(argv->items[i]));

	return sp_join(" ", quoted);
}
