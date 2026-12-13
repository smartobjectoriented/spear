/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Regular expressions on PCRE2: the pattern is first rewritten from the
 * syntax of the `re` module to PCRE2's, then compiled and cached. The scan
 * loops (finditer, findall, sub, split) apply the rule that an empty match
 * is allowed right after a non-empty one but never twice at the same place.
 */

#define PCRE2_CODE_UNIT_WIDTH 8

#include <common/sp_re.h>

#include <pcre2.h>
#include <pthread.h>
#include <stdlib.h>

SP_EXC_DEFINE(ReError, Exception);

#define CACHE_SLOTS 8192 /* power of two */
#define CACHE_MAX 4096

#define MD_PAIRS 32  /* offset pairs of a pooled match block */
#define MD_POOL 8
#define MD_USES 1024 /* a pooled block is dropped after that many uses */

/* What \s matches on text, and its complement, as the inside of a class. */

#define WS_ITEMS                                                               \
	"\\x09-\\x0D\\x1C-\\x20\\x{85}\\x{A0}\\x{1680}\\x{2000}-\\x{200A}"     \
	"\\x{2028}\\x{2029}\\x{202F}\\x{205F}\\x{3000}"
#define NOT_WS_ITEMS                                                           \
	"\\x00-\\x08\\x0E-\\x1B\\x21-\\x{84}\\x{86}-\\x{9F}\\x{A1}-\\x{167F}"  \
	"\\x{1681}-\\x{1FFF}\\x{200B}-\\x{2027}\\x{202A}-\\x{202E}"            \
	"\\x{2030}-\\x{205E}\\x{2060}-\\x{2FFF}\\x{3001}-\\x{10FFFF}"

/*
 * Letters that match each other when case is ignored although Unicode case
 * folding, which PCRE2 applies, keeps them apart.
 */

static const uint32_t fold_extra[][4] = {
	{ 0x49, 0x69, 0x130, 0x131 },
	{ 0x390, 0x1FD3 },
	{ 0x3B0, 0x1FE3 },
	{ 0xFB05, 0xFB06 },
};

/** A named group of a pattern. */

struct group_name {
	const char *name;
	size_t index;
};

/** A compiled pattern; immutable once built, hence shared between threads. */

struct sp_re {
	const char *pattern;
	int flags;      /**< As given to sp_re_compile(): part of the cache key. */
	int eff_flags;  /**< With the inline flags of the pattern. */
	uint64_t hash;
	pcre2_code *code;
	size_t ngroups;
	size_t *parent; /**< Enclosing capturing group of each group, 0 for none. */
	struct group_name *names;
	size_t nnames;
};

/** One match: offsets and texts of the groups, index 0 being the whole match. */

struct sp_match {
	const struct sp_re *re;
	const char *string;
	ssize_t *span;      /**< Start and end of each group, -1 when unset. */
	const char **text;  /**< NULL when unset. */
	size_t lastindex;
};

/** A PCRE2 match block and how often it served. */

struct md {
	pcre2_match_data *data;
	unsigned int uses;
	bool pooled;
};

/** What the translator saw last, which decides whether a quantifier may follow. */

enum prev {
	PREV_NONE,
	PREV_AT,
	PREV_REPEAT,
	PREV_ATOM,
};

/** An open parenthesis of the pattern being translated. */

struct frame {
	size_t start;   /**< Offset of the parenthesis in the source. */
	size_t group;   /**< Its group number, 0 when it does not capture. */
	bool verbose;   /**< Verbose mode to restore when it closes. */
	bool icase;     /**< Case-insensitivity to restore when it closes. */
};

/** State of one translation to PCRE2 syntax. */

struct xl {
	const char *src;
	size_t len;
	size_t i;
	int flags;
	bool verbose;
	bool icase;
	bool at_start;  /**< Nothing but global flags and comments so far. */
	enum prev prev;
	char *out;
	size_t *map;    /**< Source offset of each output byte, for error positions. */
	size_t out_len;
	size_t out_cap;
	struct frame *stack;
	size_t depth;
	size_t stack_cap;
	size_t ngroups;
	size_t *parent;
	size_t parent_cap;
	struct group_name *names;
	size_t nnames;
};

/** One item of a character class: a code point or a category such as \d. */

struct class_item {
	char category;  /**< The letter after the backslash, 0 for a code point. */
	uint32_t cp;
};

/** A piece of a replacement template: literal text or a group reference. */

struct tpl_part {
	const char *text;  /**< NULL for a group reference. */
	size_t group;
};

/** Cursor of the scan loops over the successive matches in a subject. */

struct scan {
	const struct sp_re *re;
	const char *s;
	size_t len;
	size_t pos;
	bool must_advance;  /**< The previous match was empty. */
	struct md *md;
	PCRE2_SIZE *ov;
};

static pthread_once_t ctx_once = PTHREAD_ONCE_INIT;
static pcre2_general_context *gctx;
static pcre2_compile_context *cctx;
static pcre2_match_context *mctx;

static pthread_rwlock_t cache_lock = PTHREAD_RWLOCK_INITIALIZER;
static struct sp_re **cache_slots;
static size_t cache_len;

static pthread_mutex_t md_lock = PTHREAD_MUTEX_INITIALIZER;
static struct md *md_pool[MD_POOL];
static size_t md_count;

/**
 * @brief Allocator handed to PCRE2: its objects become collected memory.
 *
 * @param size  Bytes wanted.
 * @param data  Unused.
 * @return The block.
 */

static void *re_malloc(PCRE2_SIZE size, void *data)
{
	return sp_alloc(size);
}

/**
 * @brief Release callback of PCRE2: nothing to do, the block is collected.
 *
 * @param ptr   Block PCRE2 no longer uses.
 * @param data  Unused.
 */

static void re_free(void *ptr, void *data)
{
}

/**
 * @brief Creates the PCRE2 contexts shared by every pattern and every match.
 *
 * Matching has no limit on backtracking, lines end with a line feed only, and
 * a pattern may name surrogate code points (which no valid subject contains).
 */

static void ctx_init(void)
{
	gctx = pcre2_general_context_create(re_malloc, re_free, NULL);
	cctx = pcre2_compile_context_create(gctx);
	mctx = pcre2_match_context_create(gctx);

	if (!gctx || !cctx || !mctx)
		sp_panic("sp_re: cannot create the PCRE2 contexts");

	pcre2_set_newline(cctx, PCRE2_NEWLINE_LF);
	pcre2_set_compile_extra_options(cctx, PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES);
	pcre2_set_match_limit(mctx, UINT32_MAX);
	pcre2_set_depth_limit(mctx, UINT32_MAX);
	pcre2_set_heap_limit(mctx, UINT32_MAX);
}

/**
 * @brief Formats the position part of an error message.
 *
 * @param text  Pattern or template the error is in.
 * @param byte  Byte offset of the error.
 * @return " at position N", counting characters, followed by the line and
 *         the column when the text has several lines.
 */

static char *where(const char *text, size_t byte)
{
	const char *p = text, *end = text + byte;
	ssize_t pos = 0, last_nl = -1;
	size_t line = 1;

	while (*p && p < end) {
		if (*p == '\n') {
			line++;
			last_nl = pos;
		}

		sp_utf8_next(&p);
		pos++;
	}

	if (!strchr(text, '\n'))
		return sp_fmt(" at position %zd", pos);

	return sp_fmt(" at position %zd (line %zu, column %zd)", pos, line, pos - last_nl);
}

/**
 * @brief Raises ReError for the pattern being translated.
 *
 * @param x    Translation state.
 * @param pos  Byte offset of the error in the source pattern.
 * @param fmt  printf format of the reason.
 * @return Always false.
 */

static bool SP_PRINTF(3, 4) xl_error(const struct xl *x, size_t pos, const char *fmt, ...)
{
	va_list ap;
	char *msg;

	va_start(ap, fmt);
	msg = sp_vfmt(fmt, ap);
	va_end(ap);
	sp_raise(&ReError, "%s%s", msg, where(x->src, pos));

	return false;
}

/**
 * @brief Appends translated text.
 *
 * @param x     Translation state.
 * @param text  PCRE2 syntax to append.
 * @param n     Its length.
 * @param pos   Source offset it comes from.
 */

static void emit(struct xl *x, const char *text, size_t n, size_t pos)
{
	size_t k;

	if (x->out_len + n + 1 > x->out_cap) {
		x->out_cap = (x->out_len + n + 1) * 2;
		x->out = static_cast<char*>(sp_realloc(x->out, x->out_cap));
		x->map = static_cast<size_t*>(sp_realloc(x->map, x->out_cap * sizeof(*x->map)));
	}

	memcpy(x->out + x->out_len, text, n);

	for (k = 0; k < n; k++)
		x->map[x->out_len + k] = pos;

	x->out_len += n;
	x->out[x->out_len] = '\0';
}

/**
 * @brief Appends a NUL-terminated piece of translated text.
 *
 * @param x     Translation state.
 * @param text  PCRE2 syntax to append.
 * @param pos   Source offset it comes from.
 */

static void emits(struct xl *x, const char *text, size_t pos)
{
	emit(x, text, strlen(text), pos);
}

/**
 * @brief Appends one literal code point in a form no context reinterprets.
 *
 * @param x    Translation state.
 * @param cp   Code point.
 * @param pos  Source offset it comes from.
 */

static void emit_cp(struct xl *x, uint32_t cp, size_t pos)
{
	char text[16];

	snprintf(text, sizeof(text), "\\x{%X}", (unsigned int)cp);
	emits(x, text, pos);
}

/**
 * @brief Finds the extra case-insensitive equivalences a range touches.
 *
 * @param lo  First code point of the range.
 * @param hi  Last code point of the range.
 * @return One bit per row of fold_extra holding a code point of the range.
 */

static unsigned int fold_mask(uint32_t lo, uint32_t hi)
{
	unsigned int mask = 0;
	size_t g, k;

	for (g = 0; g < SP_ARRAY_LEN(fold_extra); g++)
		for (k = 0; k < SP_ARRAY_LEN(fold_extra[g]); k++)
			if (fold_extra[g][k] && fold_extra[g][k] >= lo && fold_extra[g][k] <= hi)
				mask |= 1u << g;

	return mask;
}

/**
 * @brief Appends the members of the selected extra equivalences.
 *
 * @param x     Translation state.
 * @param mask  Rows of fold_extra, from fold_mask().
 * @param pos   Source offset they come from.
 */

static void emit_fold(struct xl *x, unsigned int mask, size_t pos)
{
	size_t g, k;

	for (g = 0; g < SP_ARRAY_LEN(fold_extra); g++)
		for (k = 0; k < SP_ARRAY_LEN(fold_extra[g]); k++)
			if ((mask & (1u << g)) && fold_extra[g][k])
				emit_cp(x, fold_extra[g][k], pos);
}

/**
 * @brief Appends a literal outside a class, given by its code point.
 *
 * @param x    Translation state.
 * @param cp   Code point.
 * @param pos  Source offset it comes from.
 */

static void emit_literal(struct xl *x, uint32_t cp, size_t pos)
{
	unsigned int mask = x->icase && !(x->flags & SP_RE_A) ? fold_mask(cp, cp) : 0;

	if (!mask) {
		emit_cp(x, cp, pos);

		return;
	}

	emits(x, "[", pos);
	emit_fold(x, mask, pos);
	emits(x, "]", pos);
}

/**
 * @brief Tells whether a byte is an ASCII letter or digit.
 *
 * @param c  Byte.
 * @return True for [0-9A-Za-z].
 */

static bool ascii_alnum(unsigned char c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/**
 * @brief Tells whether a byte is an ASCII letter.
 *
 * @param c  Byte.
 * @return True for [A-Za-z].
 */

static bool ascii_alpha(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/**
 * @brief Value of a hexadecimal digit.
 *
 * @param c  Byte.
 * @return 0 to 15, -1 when c is not a hexadecimal digit.
 */

static int hex_value(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';

	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;

	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;

	return -1;
}

/**
 * @brief Tells whether a byte is an octal digit.
 *
 * @param c  Byte.
 * @return True for [0-7].
 */

static bool octal_digit(unsigned char c)
{
	return c >= '0' && c <= '7';
}

/**
 * @brief Tells whether a text is made of ASCII digits only.
 *
 * @param s  Text.
 * @return True for one digit or more and nothing else.
 */

static bool all_digits(const char *s)
{
	if (!*s)
		return false;

	for (; *s; s++)
		if (*s < '0' || *s > '9')
			return false;

	return true;
}

/**
 * @brief Number of a named group during translation.
 *
 * @param x     Translation state.
 * @param name  Group name.
 * @return The group number, 0 when no group has this name yet.
 */

static size_t xl_group_index(const struct xl *x, const char *name)
{
	size_t k;

	for (k = 0; k < x->nnames; k++)
		if (!strcmp(x->names[k].name, name))
			return x->names[k].index;

	return 0;
}

/**
 * @brief Tells whether a group is still open at the current position.
 *
 * @param x      Translation state.
 * @param group  Group number.
 * @return True when its closing parenthesis has not been read yet.
 */

static bool xl_group_open(const struct xl *x, size_t group)
{
	size_t k;

	for (k = 0; k < x->depth; k++)
		if (x->stack[k].group == group)
			return true;

	return false;
}

/**
 * @brief Reads the fixed-length hexadecimal escapes \xHH, \uHHHH, \UHHHHHHHH.
 *
 * @param x     Translation state; x->i moves past the escape.
 * @param here  Offset of the backslash.
 * @param n     Number of digits required.
 * @param cp    Receives the code point.
 * @return False with a pending error when digits are missing.
 */

static bool xl_hex(struct xl *x, size_t here, size_t n, uint32_t *cp)
{
	size_t i = here + 2, k;
	uint64_t value = 0;

	for (k = 0; k < n && i < x->len && hex_value((unsigned char)x->src[i]) >= 0; k++, i++)
		value = value * 16 + (uint64_t)hex_value((unsigned char)x->src[i]);

	if (k < n)
		return xl_error(x, here, "incomplete escape %.*s", (int)(i - here), x->src + here);

	if (value > 0x10FFFF)
		return xl_error(x, here, "bad escape %.*s", (int)(i - here), x->src + here);

	x->i = i;
	*cp = (uint32_t)value;

	return true;
}

/**
 * @brief Records a backreference to a group that must already be closed.
 *
 * @param x      Translation state.
 * @param group  Group number.
 * @param here   Offset of the reference, for the error position.
 * @return False with a pending error when the group is still open.
 */

static bool xl_backref(struct xl *x, size_t group, size_t here)
{
	char text[32];

	if (xl_group_open(x, group))
		return xl_error(x, here, "cannot refer to an open group");

	snprintf(text, sizeof(text), "\\g{%zu}", group);
	emits(x, text, here);
	x->prev = PREV_ATOM;

	return true;
}

/**
 * @brief Translates a backslash escape outside a character class.
 *
 * Escapes PCRE2 reads differently are rewritten (\Z, \v, \s, numeric forms),
 * and the letters that are not escapes of the accepted syntax are refused
 * instead of being given PCRE2's meaning.
 *
 * @param x  Translation state, at the backslash.
 * @return False with a pending error.
 */

static bool xl_escape(struct xl *x)
{
	size_t here = x->i, i, group;
	bool unicode = !(x->flags & SP_RE_A);
	unsigned char c;
	uint32_t cp;
	char text[3] = { '\\', 0, 0 };

	if (here + 1 >= x->len)
		return xl_error(x, here, "bad escape (end of pattern)");

	c = (unsigned char)x->src[here + 1];
	text[1] = (char)c;
	x->i = here + 2;
	x->prev = PREV_ATOM;

	switch (c) {
	case 'A':
	case 'b':
		emits(x, text, here);
		x->prev = PREV_AT;
		break;
	case 'B':
		/* A non-boundary is never found in an empty subject. */

		emits(x, "(?!\\A\\z)\\B", here);
		x->prev = PREV_AT;
		break;
	case 'Z':
		emits(x, "\\z", here);
		x->prev = PREV_AT;
		break;
	case 'd':
	case 'D':
	case 'w':
	case 'W':
	case 'a':
	case 'f':
	case 'n':
	case 'r':
	case 't':
		emits(x, text, here);
		break;
	case 's':
		emits(x, unicode ? "[" WS_ITEMS "]" : "\\s", here);
		break;
	case 'S':
		emits(x, unicode ? "[^" WS_ITEMS "]" : "\\S", here);
		break;
	case 'v':
		emits(x, "\\x0B", here);
		break;
	case 'x':
	case 'u':
	case 'U':
		if (!xl_hex(x, here, c == 'x' ? 2 : c == 'u' ? 4 : 8, &cp))
			return false;

		emit_literal(x, cp, here);
		break;
	case 'N':
		return xl_error(x, here, "\\N{...} escapes are not supported");
	case '0':
		cp = 0;

		for (i = 0; i < 2 && x->i < x->len && octal_digit((unsigned char)x->src[x->i]); i++)
			cp = cp * 8 + (uint32_t)(x->src[x->i++] - '0');

		emit_literal(x, cp, here);
		break;
	default:
		if (c >= '1' && c <= '9') {
			const char *s = x->src + here;

			group = (size_t)(c - '0');

			if (x->i < x->len && s[2] >= '0' && s[2] <= '9') {
				x->i++;

				if (octal_digit(c) && octal_digit((unsigned char)s[2]) &&
				    x->i < x->len && octal_digit((unsigned char)s[3])) {
					x->i++;
					cp = (uint32_t)((c - '0') * 64 + (s[2] - '0') * 8 +
							(s[3] - '0'));

					if (cp > 0377)
						return xl_error(x, here, "octal escape value %.4s "
								"outside of range 0-0o377", s);

					emit_literal(x, cp, here);
					break;
				}

				group = group * 10 + (size_t)(s[2] - '0');
			}

			if (group > x->ngroups)
				return xl_error(x, here + 1, "invalid group reference %zu", group);

			return xl_backref(x, group, here);
		}

		if (ascii_alnum(c))
			return xl_error(x, here, "bad escape \\%c", c);

		/* An escaped character of several bytes is copied by the caller. */

		if (c >= 0x80) {
			x->i = here + 1;
			break;
		}

		emits(x, text, here);
		break;
	}

	return true;
}

/**
 * @brief Reads one item of a character class: an escape or a character.
 *
 * @param x     Translation state; x->i moves past the item.
 * @param item  Receives the code point or the category.
 * @return False with a pending error.
 */

static bool xl_class_item(struct xl *x, struct class_item *item)
{
	size_t here = x->i, k;
	const char *p = x->src + here;
	unsigned char c;
	uint32_t cp;

	item->category = 0;

	if (*p != '\\') {
		item->cp = sp_utf8_next(&p);
		x->i = (size_t)(p - x->src);

		return true;
	}

	if (here + 1 >= x->len)
		return xl_error(x, here, "bad escape (end of pattern)");

	c = (unsigned char)x->src[here + 1];
	x->i = here + 2;

	switch (c) {
	case 'a':
		item->cp = '\a';
		break;
	case 'b':
		item->cp = '\b';
		break;
	case 'f':
		item->cp = '\f';
		break;
	case 'n':
		item->cp = '\n';
		break;
	case 'r':
		item->cp = '\r';
		break;
	case 't':
		item->cp = '\t';
		break;
	case 'v':
		item->cp = '\v';
		break;
	case 'd':
	case 'D':
	case 's':
	case 'S':
	case 'w':
	case 'W':
		item->category = (char)c;
		break;
	case 'x':
	case 'u':
	case 'U':
		if (!xl_hex(x, here, c == 'x' ? 2 : c == 'u' ? 4 : 8, &item->cp))
			return false;

		break;
	case 'N':
		return xl_error(x, here, "\\N{...} escapes are not supported");
	default:
		if (octal_digit(c)) {
			cp = (uint32_t)(c - '0');

			for (k = 0; k < 2 && x->i < x->len &&
				    octal_digit((unsigned char)x->src[x->i]); k++)
				cp = cp * 8 + (uint32_t)(x->src[x->i++] - '0');

			if (cp > 0377)
				return xl_error(x, here,
						"octal escape value %.*s outside of range 0-0o377",
						(int)(x->i - here), x->src + here);

			item->cp = cp;
			break;
		}

		if (ascii_alnum(c))
			return xl_error(x, here, "bad escape \\%c", c);

		p = x->src + here + 1;
		item->cp = sp_utf8_next(&p);
		x->i = (size_t)(p - x->src);
		break;
	}

	return true;
}

/**
 * @brief Appends one class item.
 *
 * \s and \S are spelled out on text patterns because their PCRE2 sets differ.
 *
 * @param x     Translation state.
 * @param item  Item read by xl_class_item().
 * @param pos   Source offset it comes from.
 */

static void xl_class_emit(struct xl *x, const struct class_item *item, size_t pos)
{
	char text[3] = { '\\', item->category, 0 };

	if (!item->category)
		emit_cp(x, item->cp, pos);
	else if (item->category == 's' && !(x->flags & SP_RE_A))
		emits(x, WS_ITEMS, pos);
	else if (item->category == 'S' && !(x->flags & SP_RE_A))
		emits(x, NOT_WS_ITEMS, pos);
	else
		emits(x, text, pos);
}

/**
 * @brief Translates a character class.
 *
 * Every member is written as a numeric escape, so that nothing in the class
 * is read as PCRE2's own class syntax ([:alpha:] and the like).
 *
 * @param x  Translation state, at the opening bracket.
 * @return False with a pending error.
 */

static bool xl_class(struct xl *x)
{
	size_t here = x->i, a_start, b_start;
	struct class_item a, b;
	unsigned int fold = 0;
	bool first = true;

	emits(x, "[", here);
	x->i++;

	if (x->i < x->len && x->src[x->i] == '^') {
		emits(x, "^", x->i);
		x->i++;
	}

	for (;;) {
		if (x->i >= x->len)
			return xl_error(x, here, "unterminated character set");

		if (x->src[x->i] == ']' && !first) {
			x->i++;
			break;
		}

		first = false;
		a_start = x->i;

		if (!xl_class_item(x, &a))
			return false;

		if (!a.category)
			fold |= fold_mask(a.cp, a.cp);

		if (x->i >= x->len || x->src[x->i] != '-') {
			xl_class_emit(x, &a, a_start);
			continue;
		}

		if (x->i + 1 >= x->len)
			return xl_error(x, here, "unterminated character set");

		if (x->src[x->i + 1] == ']') {
			xl_class_emit(x, &a, a_start);
			emit_cp(x, '-', x->i);
			x->i += 2;
			break;
		}

		b_start = ++x->i;

		if (!xl_class_item(x, &b))
			return false;

		if (a.category || b.category || b.cp < a.cp)
			return xl_error(x, a_start, "bad character range %.*s-%.*s",
					(int)(b_start - 1 - a_start), x->src + a_start,
					(int)(x->i - b_start), x->src + b_start);

		emit_cp(x, a.cp, a_start);
		emits(x, "-", b_start - 1);
		emit_cp(x, b.cp, b_start);
		fold |= fold_mask(a.cp, b.cp);
	}

	if (x->icase && !(x->flags & SP_RE_A))
		emit_fold(x, fold, here);

	emits(x, "]", x->i - 1);
	x->prev = PREV_ATOM;

	return true;
}

/**
 * @brief Translates a quantifier: * + ? or a brace.
 *
 * A brace that is not a complete {m}, {m,}, {,n} or {m,n} is a literal, and
 * an omitted minimum is written out because PCRE2 requires it.
 *
 * @param x  Translation state, at the quantifier.
 * @return False with a pending error.
 */

static bool xl_repeat(struct xl *x)
{
	size_t here = x->i, i = here + 1, lo_start = 0, lo_len = 0, hi_start = 0, hi_len = 0;
	const char *src = x->src;
	uint64_t lo, hi;
	bool comma = false;

	if (src[here] == '{') {
		lo_start = i;

		while (i < x->len && src[i] >= '0' && src[i] <= '9')
			i++;

		lo_len = i - lo_start;

		if (i < x->len && src[i] == ',') {
			comma = true;
			hi_start = ++i;

			while (i < x->len && src[i] >= '0' && src[i] <= '9')
				i++;

			hi_len = i - hi_start;
		}

		if (i >= x->len || src[i] != '}' || (!lo_len && !comma)) {
			emits(x, "\\{", here);
			x->i = here + 1;
			x->prev = PREV_ATOM;

			return true;
		}

		i++;
		lo = lo_len > 10 ? UINT32_MAX : strtoull(src + lo_start, NULL, 10);
		hi = !comma ? lo : !hi_len ? 0 : hi_len > 10 ? UINT32_MAX :
		     strtoull(src + hi_start, NULL, 10);

		if (lo >= UINT32_MAX || hi >= UINT32_MAX) {
			sp_raise(&OverflowError, "the repetition number is too large");

			return false;
		}

		if (comma && hi_len && hi < lo)
			return xl_error(x, here + 1, "min repeat greater than max repeat");
	}

	if (x->prev == PREV_NONE || x->prev == PREV_AT)
		return xl_error(x, here, "nothing to repeat");

	if (x->prev == PREV_REPEAT)
		return xl_error(x, here, "multiple repeat");

	if (src[here] != '{') {
		emit(x, src + here, 1, here);
	} else {
		emits(x, "{", here);
		emit(x, lo_len ? src + lo_start : "0", lo_len ? lo_len : 1, here);

		if (comma) {
			emits(x, ",", here);
			emit(x, src + hi_start, hi_len, here);
		}

		emits(x, "}", here);
	}

	if (i < x->len && (src[i] == '?' || src[i] == '+')) {
		emit(x, src + i, 1, i);
		i++;
	}

	x->i = i;
	x->prev = PREV_REPEAT;

	return true;
}

/**
 * @brief Reads a group name up to its terminator.
 *
 * @param x     Translation state.
 * @param i     Offset of the first character of the name; moves past the
 *              terminator.
 * @param term  Character that ends the name.
 * @return The name; NULL with a pending error when it is empty or unterminated.
 */

static char *xl_name(const struct xl *x, size_t *i, char term)
{
	size_t start = *i, end = start;

	while (end < x->len && x->src[end] != term)
		end++;

	if (end >= x->len) {
		if (end == start)
			xl_error(x, end, "missing group name");
		else
			xl_error(x, start, "missing %c, unterminated name", term);

		return NULL;
	}

	if (end == start) {
		xl_error(x, start, "missing group name");

		return NULL;
	}

	*i = end + 1;

	return sp_strndup(x->src + start, end - start);
}

/**
 * @brief Opens a parenthesis: records it and appends its translation.
 *
 * @param x        Translation state.
 * @param start    Offset of the parenthesis in the source.
 * @param capture  Whether the group captures.
 * @param name     Name of a capturing group, or NULL.
 * @param text     PCRE2 text that opens the group.
 */

static void xl_open(struct xl *x, size_t start, bool capture, const char *name,
		    const char *text)
{
	struct frame *frame;
	size_t k;

	if (x->depth == x->stack_cap) {
		x->stack_cap = x->stack_cap ? x->stack_cap * 2 : 8;
		x->stack = static_cast<struct frame *>(sp_realloc(x->stack, x->stack_cap * sizeof(*x->stack)));
	}

	frame = &x->stack[x->depth];
	frame->start = start;
	frame->group = 0;
	frame->verbose = x->verbose;
	frame->icase = x->icase;

	if (capture) {
		frame->group = ++x->ngroups;

		if (x->ngroups >= x->parent_cap) {
			x->parent_cap = x->parent_cap ? x->parent_cap * 2 : 8;
			x->parent = static_cast<size_t*>(sp_realloc(x->parent, x->parent_cap * sizeof(*x->parent)));
		}

		x->parent[frame->group] = 0;

		for (k = x->depth; k > 0; k--) {
			if (x->stack[k - 1].group) {
				x->parent[frame->group] = x->stack[k - 1].group;
				break;
			}
		}

		if (name) {
			x->names = static_cast<group_name*>(sp_realloc(x->names, (x->nnames + 1) * sizeof(*x->names)));
			x->names[x->nnames].name = name;
			x->names[x->nnames].index = frame->group;
			x->nnames++;
		}
	}

	x->depth++;
	x->prev = PREV_NONE;
	emits(x, text, start);
}

/**
 * @brief Value of an inline flag letter.
 *
 * @param c  Letter.
 * @return The SP_RE_* bit, -1 for L (locale), 0 for anything else.
 */

static int flag_of(unsigned char c)
{
	switch (c) {
	case 'i':
		return SP_RE_I;
	case 'm':
		return SP_RE_M;
	case 's':
		return SP_RE_S;
	case 'x':
		return SP_RE_X;
	case 'a':
		return SP_RE_A;
	case 'u':
		return SP_RE_U;
	case 'L':
		return -1;
	default:
		return 0;
	}
}

/**
 * @brief Translates inline flags: global "(?i)" or scoped "(?i-s:".
 *
 * Global flags join the compile flags and are not copied. Verbose mode is
 * resolved here and never reaches PCRE2. The ASCII and Unicode switches have
 * no scoped equivalent in PCRE2.
 *
 * @param x         Translation state.
 * @param start     Offset of the parenthesis.
 * @param at_start  Whether nothing but flags and comments precedes it.
 * @return False with a pending error.
 */

static bool xl_flags(struct xl *x, size_t start, bool at_start)
{
	static const struct {
		int flag;
		char letter;
	} native[] = { { SP_RE_I, 'i' }, { SP_RE_M, 'm' }, { SP_RE_S, 's' } };
	size_t i, k;
	int add = 0, del = 0, flag;
	bool neg = false, global = false;
	unsigned char c;
	char text[16], *t = text;

	for (i = start + 2;; i++) {
		if (i >= x->len)
			return xl_error(x, i, neg ? (del ? "missing :" : "missing flag") :
					      "missing -, : or )");

		c = (unsigned char)x->src[i];

		if (c == ')' && !neg) {
			global = true;
			break;
		}

		if (c == ':') {
			if (neg && !del)
				return xl_error(x, i, "missing flag");

			break;
		}

		if (c == '-' && !neg) {
			neg = true;
			continue;
		}

		flag = flag_of(c);

		if (!flag) {
			if (ascii_alpha(c) || c >= 0x80)
				return xl_error(x, i, "unknown flag");

			return xl_error(x, i, neg ? (del ? "missing :" : "missing flag") :
					      "missing -, : or )");
		}

		if (neg) {
			if (flag < 0 || flag == SP_RE_A || flag == SP_RE_U)
				return xl_error(x, i + 1, "bad inline flags: cannot turn off "
						"flags 'a', 'u' and 'L'");

			del |= flag;
			continue;
		}

		if (flag < 0)
			return xl_error(x, i + 1, "bad inline flags: cannot use 'L' flag "
					"with a str pattern");

		add |= flag;

		if ((add & SP_RE_A) && (add & SP_RE_U))
			return xl_error(x, i + 1, "bad inline flags: flags 'a', 'u' and 'L' "
					"are incompatible");
	}

	x->i = i + 1;

	if (global) {
		if (!at_start)
			return xl_error(x, start,
					"global flags not at the start of the expression");

		x->flags |= add;
		x->verbose = (x->flags & SP_RE_X) != 0;
		x->icase = (x->flags & SP_RE_I) != 0;
		x->at_start = true;

		return true;
	}

	if (add & del)
		return xl_error(x, i, "bad inline flags: flag turned on and off");

	if (((add & SP_RE_A) && !(x->flags & SP_RE_A)) || ((add & SP_RE_U) && (x->flags & SP_RE_A)))
		return xl_error(x, start, "scoped (?a:...) and (?u:...) are not supported");

	*t++ = '(';
	*t++ = '?';

	for (k = 0; k < SP_ARRAY_LEN(native); k++)
		if (add & native[k].flag)
			*t++ = native[k].letter;

	if (del & (SP_RE_I | SP_RE_M | SP_RE_S)) {
		*t++ = '-';

		for (k = 0; k < SP_ARRAY_LEN(native); k++)
			if (del & native[k].flag)
				*t++ = native[k].letter;
	}

	*t++ = ':';
	*t = '\0';
	xl_open(x, start, false, NULL, text);
	x->verbose = (x->verbose || (add & SP_RE_X)) && !(del & SP_RE_X);
	x->icase = (x->icase || (add & SP_RE_I)) && !(del & SP_RE_I);

	return true;
}

/**
 * @brief Translates an opening parenthesis and what qualifies it.
 *
 * Group names are resolved here: PCRE2 only sees numbered groups, which
 * lifts its limits on names.
 *
 * @param x  Translation state, at the parenthesis.
 * @return False with a pending error.
 */

static bool xl_group(struct xl *x)
{
	size_t start = x->i, i = start + 1, name_start, group;
	const char *src = x->src;
	bool at_start = x->at_start;
	unsigned char c;
	char *name, text[40];

	x->at_start = false;

	if (i >= x->len || src[i] != '?') {
		x->i = i;
		xl_open(x, start, true, NULL, "(");

		return true;
	}

	if (++i >= x->len)
		return xl_error(x, i, "unexpected end of pattern");

	c = (unsigned char)src[i++];
	x->i = i;

	switch (c) {
	case 'P':
		if (i >= x->len)
			return xl_error(x, i, "unexpected end of pattern");

		name_start = i + 1;

		if (src[i] != '<' && src[i] != '=')
			return xl_error(x, start + 1, "unknown extension ?P%c", src[i]);

		c = (unsigned char)src[i++];
		name = xl_name(x, &i, c == '<' ? '>' : ')');

		if (!name)
			return false;

		if (!sp_isidentifier(name))
			return xl_error(x, name_start, "bad character in group name %s",
					sp_repr(name));

		group = xl_group_index(x, name);
		x->i = i;

		if (c == '=') {
			if (!group)
				return xl_error(x, name_start, "unknown group name %s",
						sp_repr(name));

			return xl_backref(x, group, name_start);
		}

		if (group)
			return xl_error(x, name_start,
					"redefinition of group name %s as group %zu; was group %zu",
					sp_repr(name), x->ngroups + 1, group);

		xl_open(x, start, true, name, "(");
		break;
	case ':':
		xl_open(x, start, false, NULL, "(?:");
		break;
	case '>':
		xl_open(x, start, false, NULL, "(?>");
		break;
	case '=':
		xl_open(x, start, false, NULL, "(?=");
		break;
	case '!':
		xl_open(x, start, false, NULL, "(?!");
		break;
	case '<':
		if (i >= x->len)
			return xl_error(x, i, "unexpected end of pattern");

		if (src[i] != '=' && src[i] != '!')
			return xl_error(x, start + 1, "unknown extension ?<%c", src[i]);

		x->i = i + 1;
		xl_open(x, start, false, NULL, src[i] == '=' ? "(?<=" : "(?<!");
		break;
	case '#':
		while (i < x->len && src[i] != ')')
			i++;

		if (i >= x->len)
			return xl_error(x, start, "missing ), unterminated comment");

		x->i = i + 1;
		x->at_start = at_start;
		break;
	case '(':
		name_start = i;
		name = xl_name(x, &i, ')');

		if (!name)
			return false;

		if (all_digits(name)) {
			group = (size_t)strtoull(name, NULL, 10);

			if (!group)
				return xl_error(x, name_start, "bad group number");
		} else {
			if (!sp_isidentifier(name))
				return xl_error(x, name_start, "bad character in group name %s",
						sp_repr(name));

			group = xl_group_index(x, name);

			if (!group)
				return xl_error(x, name_start, "unknown group name %s",
						sp_repr(name));
		}

		x->i = i;
		snprintf(text, sizeof(text), "(?(%zu)", group);
		xl_open(x, start, false, NULL, text);
		break;
	default:
		if (c == '-' || flag_of(c))
			return xl_flags(x, start, at_start);

		return xl_error(x, start + 1, "unknown extension ?%c", c);
	}

	return true;
}

/**
 * @brief Rewrites a pattern into PCRE2 syntax.
 *
 * @param x  Translation state, holding the source and the flags; receives
 *           the PCRE2 text, the effective flags and the group tables.
 * @return False with a pending error when the pattern is not valid.
 */

static bool xl_run(struct xl *x)
{
	const char *src = x->src, *p;
	unsigned char c;
	uint32_t cp;

	emit(x, "", 0, 0);

	while (x->i < x->len) {
		c = (unsigned char)src[x->i];

		if (x->verbose) {
			if (c == ' ' || (c >= '\t' && c <= '\r')) {
				x->i++;
				continue;
			}

			if (c == '#') {
				while (x->i < x->len && src[x->i] != '\n')
					x->i++;

				continue;
			}
		}

		if (c == '(') {
			if (!xl_group(x))
				return false;

			continue;
		}

		x->at_start = false;

		switch (c) {
		case '\\':
			if (!xl_escape(x))
				return false;

			break;
		case '[':
			if (!xl_class(x))
				return false;

			break;
		case ')':
			if (!x->depth)
				return xl_error(x, x->i, "unbalanced parenthesis");

			x->depth--;
			x->verbose = x->stack[x->depth].verbose;
			x->icase = x->stack[x->depth].icase;
			emits(x, ")", x->i++);
			x->prev = PREV_ATOM;
			break;
		case '|':
			emits(x, "|", x->i++);
			x->prev = PREV_NONE;
			break;
		case '*':
		case '+':
		case '?':
		case '{':
			if (!xl_repeat(x))
				return false;

			break;
		case '^':
		case '$':
			emit(x, src + x->i, 1, x->i);
			x->i++;
			x->prev = PREV_AT;
			break;
		default:
			p = src + x->i;
			cp = sp_utf8_next(&p);

			if (x->icase && !(x->flags & SP_RE_A) && fold_mask(cp, cp))
				emit_literal(x, cp, x->i);
			else
				emit(x, src + x->i, (size_t)(p - (src + x->i)), x->i);

			x->i = (size_t)(p - src);
			x->prev = PREV_ATOM;
			break;
		}
	}

	if (x->depth)
		return xl_error(x, x->stack[x->depth - 1].start,
				"missing ), unterminated subpattern");

	if ((x->flags & SP_RE_A) && (x->flags & SP_RE_U)) {
		sp_raise(&ValueError, "ASCII and UNICODE flags are incompatible");

		return false;
	}

	return true;
}

/**
 * @brief Translates and compiles a pattern, without the cache.
 *
 * @param pattern  Pattern text.
 * @param flags    Flags given by the caller.
 * @param hash     Hash of the cache key.
 * @return The compiled pattern; NULL with a pending error.
 */

static struct sp_re *build(const char *pattern, int flags, uint64_t hash)
{
	struct xl x = { .src = pattern, .len = strlen(pattern), .flags = flags, .at_start = true };
	struct sp_re *re;
	uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF | PCRE2_ALT_CIRCUMFLEX;
	PCRE2_UCHAR message[256];
	PCRE2_SIZE offset;
	int code;

	x.verbose = (flags & SP_RE_X) != 0;
	x.icase = (flags & SP_RE_I) != 0;

	if (!xl_run(&x))
		return NULL;

	if (!(x.flags & SP_RE_A))
		options |= PCRE2_UCP;

	if (x.flags & SP_RE_I)
		options |= PCRE2_CASELESS;

	if (x.flags & SP_RE_M)
		options |= PCRE2_MULTILINE;

	if (x.flags & SP_RE_S)
		options |= PCRE2_DOTALL;

	re = SP_NEW(struct sp_re);
	re->code = pcre2_compile((PCRE2_SPTR)x.out, x.out_len, options, &code, &offset, cctx);

	if (!re->code) {
		if (code == PCRE2_ERROR_LOOKBEHIND_NOT_FIXED_LENGTH)
			return static_cast<sp_re*>(sp_raise(&ReError, "look-behind requires fixed-width pattern"));

		pcre2_get_error_message(code, message, sizeof(message));

		return static_cast<sp_re*>(sp_raise(&ReError, "%s%s", (const char *)message,
				where(pattern, offset < x.out_len ? x.map[offset] : x.len)));
	}

	re->pattern = sp_strdup(pattern);
	re->flags = flags;
	re->eff_flags = x.flags & (SP_RE_I | SP_RE_M | SP_RE_S | SP_RE_X | SP_RE_A);
	re->hash = hash;
	re->ngroups = x.ngroups;
	re->parent = x.parent;
	re->names = x.names;
	re->nnames = x.nnames;

	return re;
}

/**
 * @brief Hash of a cache key.
 *
 * @param pattern  Pattern text.
 * @param flags    Flags given by the caller.
 * @return FNV-1a of both.
 */

static uint64_t cache_hash(const char *pattern, int flags)
{
	uint64_t hash = 14695981039346656037ULL ^ (uint64_t)(unsigned int)flags;
	const unsigned char *p;

	hash *= 1099511628211ULL;

	for (p = (const unsigned char *)pattern; *p; p++) {
		hash ^= *p;
		hash *= 1099511628211ULL;
	}

	return hash;
}

/**
 * @brief Looks a pattern up in the cache; the lock must be held.
 *
 * @param pattern  Pattern text.
 * @param flags    Flags given by the caller.
 * @param hash     cache_hash() of both.
 * @return The cached pattern, or NULL.
 */

static struct sp_re *cache_find(const char *pattern, int flags, uint64_t hash)
{
	struct sp_re *re;
	size_t i;

	if (!cache_slots)
		return NULL;

	for (i = hash & (CACHE_SLOTS - 1); (re = cache_slots[i]); i = (i + 1) & (CACHE_SLOTS - 1))
		if (re->hash == hash && re->flags == flags && !strcmp(re->pattern, pattern))
			return re;

	return NULL;
}

/**
 * @brief Adds a pattern to the cache; the write lock must be held.
 *
 * A full table is dropped as a whole: its patterns stay valid for whoever
 * holds them and are compiled again on their next use.
 *
 * @param re  Pattern to add.
 */

static void cache_add(struct sp_re *re)
{
	size_t i;

	if (!cache_slots || cache_len >= CACHE_MAX) {
		cache_slots = SP_NEW_N(struct sp_re *, CACHE_SLOTS);
		cache_len = 0;
	}

	for (i = re->hash & (CACHE_SLOTS - 1); cache_slots[i]; i = (i + 1) & (CACHE_SLOTS - 1))
		;

	cache_slots[i] = re;
	cache_len++;
}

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

struct sp_re *sp_re_compile(const char *pattern, int flags)
{
	struct sp_re *re, *other;
	uint64_t hash;

	if (!pattern)
		pattern = "";

	hash = cache_hash(pattern, flags);
	pthread_rwlock_rdlock(&cache_lock);
	re = cache_find(pattern, flags, hash);
	pthread_rwlock_unlock(&cache_lock);

	if (re)
		return re;

	pthread_once(&ctx_once, ctx_init);
	re = build(pattern, flags, hash);

	if (!re)
		return NULL;

	pthread_rwlock_wrlock(&cache_lock);
	other = cache_find(pattern, flags, hash);

	if (other)
		re = other;
	else
		cache_add(re);

	pthread_rwlock_unlock(&cache_lock);

	return re;
}

/**
 * @brief The text the pattern was compiled from (pattern.pattern).
 *
 * @param re  Compiled pattern.
 * @return The pattern text, NULL when re is NULL.
 */

const char *sp_re_pattern(const struct sp_re *re)
{
	return re ? re->pattern : NULL;
}

/**
 * @brief The flags in effect, inline flags included (pattern.flags).
 *
 * @param re  Compiled pattern.
 * @return Bitwise or of SP_RE_*, with SP_RE_U unless SP_RE_A is set.
 */

int sp_re_flags(const struct sp_re *re)
{
	if (!re)
		return 0;

	return re->eff_flags | ((re->eff_flags & SP_RE_A) ? 0 : SP_RE_U);
}

/**
 * @brief Number of capturing groups (pattern.groups).
 *
 * @param re  Compiled pattern.
 * @return The count, 0 when re is NULL.
 */

size_t sp_re_groups(const struct sp_re *re)
{
	return re ? re->ngroups : 0;
}

/**
 * @brief Number of a named group (pattern.groupindex[name]).
 *
 * @param re    Compiled pattern.
 * @param name  Group name.
 * @return The group number, -1 when the pattern has no such group.
 */

ssize_t sp_re_group_index(const struct sp_re *re, const char *name)
{
	size_t k;

	if (!re || !name)
		return -1;

	for (k = 0; k < re->nnames; k++)
		if (!strcmp(re->names[k].name, name))
			return (ssize_t)re->names[k].index;

	return -1;
}

/**
 * @brief Takes a match block able to hold the groups of a pattern.
 *
 * Blocks are pooled because PCRE2 attaches its backtracking memory to them;
 * a block is taken out of the pool while in use, so a replacement callback
 * may run other patterns.
 *
 * @param re  Pattern about to be matched.
 * @return The block, to give back with md_put().
 */

static struct md *md_get(const struct sp_re *re)
{
	struct md *md = NULL;
	bool pooled = re->ngroups < MD_PAIRS;

	if (pooled) {
		pthread_mutex_lock(&md_lock);

		if (md_count) {
			md = md_pool[--md_count];
			md_pool[md_count] = NULL;
		}

		pthread_mutex_unlock(&md_lock);

		if (md)
			return md;
	}

	md = SP_NEW(struct md);
	md->pooled = pooled;
	md->data = pcre2_match_data_create(pooled ? MD_PAIRS : (uint32_t)re->ngroups + 1, gctx);

	if (!md->data)
		sp_panic("sp_re: cannot create a match block");

	return md;
}

/**
 * @brief Gives a match block back to the pool.
 *
 * A block is retired after a number of uses, which bounds how long the
 * memory of one pathological match stays attached to it.
 *
 * @param md  Block from md_get().
 */

static void md_put(struct md *md)
{
	if (!md->pooled || ++md->uses >= MD_USES)
		return;

	pthread_mutex_lock(&md_lock);

	if (md_count < MD_POOL)
		md_pool[md_count++] = md;

	pthread_mutex_unlock(&md_lock);
}

/**
 * @brief Tells whether a group is written inside another one.
 *
 * @param re     Compiled pattern.
 * @param outer  Candidate enclosing group.
 * @param inner  Group to test.
 * @return True when inner is nested in outer.
 */

static bool encloses(const struct sp_re *re, size_t outer, size_t inner)
{
	size_t g;

	for (g = re->parent[inner]; g; g = re->parent[g])
		if (g == outer)
			return true;

	return false;
}

/**
 * @brief Builds the match object of a successful PCRE2 match.
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @param ov  PCRE2 offset pairs of the match.
 * @return The match, which no longer depends on the match block.
 */

static struct sp_match *make_match(const struct sp_re *re, const char *s, const PCRE2_SIZE *ov)
{
	struct sp_match *m = SP_NEW(struct sp_match);
	size_t i, n = re->ngroups + 1, last = 0;

	m->re = re;
	m->string = s;
	m->span = static_cast<ssize_t*>(sp_alloc_atomic(2 * n * sizeof(*m->span)));
	m->text = SP_NEW_N(const char *, n);

	for (i = 0; i < n; i++) {
		if (ov[2 * i] == PCRE2_UNSET || ov[2 * i + 1] < ov[2 * i]) {
			m->span[2 * i] = -1;
			m->span[2 * i + 1] = -1;
			continue;
		}

		m->span[2 * i] = (ssize_t)ov[2 * i];
		m->span[2 * i + 1] = (ssize_t)ov[2 * i + 1];
		m->text[i] = sp_strndup(s + ov[2 * i], ov[2 * i + 1] - ov[2 * i]);

		if (!i)
			continue;

		if (!last || m->span[2 * i + 1] > m->span[2 * last + 1] ||
		    (m->span[2 * i + 1] == m->span[2 * last + 1] && !encloses(re, last, i)))
			last = i;
	}

	m->lastindex = last;

	return m;
}

/**
 * @brief Runs one match attempt and returns its match object.
 *
 * A PCRE2 failure other than "no match" cannot be told apart from it by the
 * callers, which never expect matching to fail: it reads as no match.
 *
 * @param re       Compiled pattern; NULL gives NULL.
 * @param s        Subject; NULL reads as "".
 * @param pos      Byte offset where matching starts, clamped to the length.
 * @param options  PCRE2 match options (anchoring).
 * @return The match, NULL when there is none.
 */

static struct sp_match *find(const struct sp_re *re, const char *s, size_t pos, uint32_t options)
{
	struct sp_match *m = NULL;
	struct md *md;
	size_t len;

	if (!re)
		return NULL;

	if (!s)
		s = "";

	len = strlen(s);

	if (pos > len)
		pos = len;

	md = md_get(re);

	if (pcre2_match(re->code, (PCRE2_SPTR)s, len, pos, options, md->data, mctx) > 0)
		m = make_match(re, s, pcre2_get_ovector_pointer(md->data));

	md_put(md);

	return m;
}

/**
 * @brief First match anywhere in the subject (pattern.search).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_search(const struct sp_re *re, const char *s)
{
	return find(re, s, 0, 0);
}

/**
 * @brief Match at the very start of the subject (pattern.match).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_match(const struct sp_re *re, const char *s)
{
	return find(re, s, 0, PCRE2_ANCHORED);
}

/**
 * @brief Match of the whole subject (pattern.fullmatch).
 *
 * @param re  Compiled pattern.
 * @param s   Subject.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_fullmatch(const struct sp_re *re, const char *s)
{
	return find(re, s, 0, PCRE2_ANCHORED | PCRE2_ENDANCHORED);
}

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

struct sp_match *sp_re_search_at(const struct sp_re *re, const char *s, size_t pos)
{
	return find(re, s, pos, 0);
}

/**
 * @brief Match starting exactly at a byte offset (pattern.match(s, pos)).
 *
 * @param re   Compiled pattern.
 * @param s    Subject.
 * @param pos  Byte offset of the match, clamped to the length.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_match_at(const struct sp_re *re, const char *s, size_t pos)
{
	return find(re, s, pos, PCRE2_ANCHORED);
}

/**
 * @brief Match from a byte offset to the end (pattern.fullmatch(s, pos)).
 *
 * @param re   Compiled pattern.
 * @param s    Subject.
 * @param pos  Byte offset of the match, clamped to the length.
 * @return The match, NULL when there is none.
 */

struct sp_match *sp_re_fullmatch_at(const struct sp_re *re, const char *s, size_t pos)
{
	return find(re, s, pos, PCRE2_ANCHORED | PCRE2_ENDANCHORED);
}

/**
 * @brief Starts a scan of the successive matches in a subject.
 *
 * @param sc  Cursor to initialise.
 * @param re  Compiled pattern, not NULL.
 * @param s   Subject; NULL reads as "".
 */

static void scan_begin(struct scan *sc, const struct sp_re *re, const char *s)
{
	memset(sc, 0, sizeof(*sc));
	sc->re = re;
	sc->s = s ? s : "";
	sc->len = strlen(sc->s);
	sc->md = md_get(re);
}

/**
 * @brief Finds the next match of a scan.
 *
 * The search resumes where the previous match ended; after an empty match,
 * an empty match at that same place is refused, which is all that keeps the
 * scan moving.
 *
 * @param sc  Cursor.
 * @return True with sc->ov holding the offsets, false when the scan is over.
 */

static bool scan_next(struct scan *sc)
{
	uint32_t options = sc->must_advance ? PCRE2_NOTEMPTY_ATSTART : 0;

	if (pcre2_match(sc->re->code, (PCRE2_SPTR)sc->s, sc->len, sc->pos, options, sc->md->data,
			mctx) <= 0)
		return false;

	sc->ov = pcre2_get_ovector_pointer(sc->md->data);
	sc->must_advance = sc->ov[0] == sc->ov[1];
	sc->pos = sc->ov[1];

	return true;
}

/**
 * @brief Ends a scan and releases its match block.
 *
 * @param sc  Cursor.
 */

static void scan_end(struct scan *sc)
{
	md_put(sc->md);
	sc->md = NULL;
}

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

struct sp_vec *sp_re_finditer(const struct sp_re *re, const char *s)
{
	struct sp_vec *out;
	struct scan sc;

	if (!re)
		return NULL;

	out = sp_vec_new();
	scan_begin(&sc, re, s);

	while (scan_next(&sc))
		sp_vec_push(out, make_match(re, sc.s, sc.ov));

	scan_end(&sc);

	return out;
}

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

struct sp_strv *sp_re_findall(const struct sp_re *re, const char *s)
{
	struct sp_strv *out;
	struct scan sc;
	size_t g;

	if (!re)
		return NULL;

	if (re->ngroups > 1)
		return static_cast<sp_strv*>(sp_raise(&ValueError, "findall() of a pattern with %zu groups: "
				"use finditer()", re->ngroups));

	g = re->ngroups;
	out = sp_strv_new();
	scan_begin(&sc, re, s);

	while (scan_next(&sc)) {
		if (sc.ov[2 * g] == PCRE2_UNSET)
			sp_strv_push(out, "");
		else
			sp_strv_push(out, sp_strndup(sc.s + sc.ov[2 * g],
						     sc.ov[2 * g + 1] - sc.ov[2 * g]));
	}

	scan_end(&sc);

	return out;
}

/**
 * @brief Raises ReError for a replacement template.
 *
 * @param repl  Template.
 * @param pos   Byte offset of the error.
 * @param fmt   printf format of the reason.
 * @return Always NULL.
 */

static void *SP_PRINTF(3, 4) tpl_error(const char *repl, size_t pos, const char *fmt, ...)
{
	va_list ap;
	char *msg;

	va_start(ap, fmt);
	msg = sp_vfmt(fmt, ap);
	va_end(ap);

	return sp_raise(&ReError, "%s%s", msg, where(repl, pos));
}

/**
 * @brief Ends the literal run of a template being parsed.
 *
 * @param parts  Parts parsed so far.
 * @param lit    Pending literal text; replaced by an empty buffer.
 */

static void tpl_flush(struct sp_vec *parts, struct sp_buf **lit)
{
	struct tpl_part *part;

	if (!(*lit)->len)
		return;

	part = SP_NEW(struct tpl_part);
	part->text = sp_buf_str(*lit);
	sp_vec_push(parts, part);
	*lit = sp_buf_new();
}

/**
 * @brief Parses a replacement template once, before any match is replaced.
 *
 * @param re    Pattern whose groups the template refers to.
 * @param repl  Template text.
 * @return A vector of struct tpl_part *; NULL with a pending error.
 */

static struct sp_vec *tpl_parse(const struct sp_re *re, const char *repl)
{
	struct sp_vec *parts = sp_vec_new();
	struct sp_buf *lit = sp_buf_new();
	struct tpl_part *part;
	const char *p = repl, *end;
	size_t here, group, pos;
	ssize_t index;
	unsigned int value;
	unsigned char c;
	char *name;

	while (*p) {
		if (*p != '\\') {
			sp_buf_addc(lit, *p++);
			continue;
		}

		here = (size_t)(p - repl);
		c = (unsigned char)p[1];
		pos = here + 1;

		if (!c)
			return static_cast<sp_vec*>(tpl_error(repl, here, "bad escape (end of pattern)"));

		if (c == 'g') {
			if (p[2] != '<')
				return static_cast<sp_vec*>(tpl_error(repl, here + 2, "missing <"));

			end = strchr(p + 3, '>');
			pos = here + 3;

			if (!end && p[3])
				return static_cast<sp_vec*>(tpl_error(repl, pos, "missing >, unterminated name"));

			if (!end || end == p + 3)
				return static_cast<sp_vec*>(tpl_error(repl, pos, "missing group name"));

			name = sp_strndup(p + 3, (size_t)(end - (p + 3)));

			if (all_digits(name)) {
				if (strlen(name) > 9)
					return static_cast<sp_vec*>(tpl_error(repl, pos, "invalid group reference %s",
							 name));

				group = (size_t)strtoull(name, NULL, 10);
			} else {
				if (!sp_isidentifier(name))
					return static_cast<sp_vec*>(tpl_error(repl, pos,
							 "bad character in group name %s",
							 sp_repr(name)));

				index = sp_re_group_index(re, name);

				if (index < 0)
					return static_cast<sp_vec*>(sp_raise(&IndexError, "unknown group name %s",
							sp_repr(name)));

				group = (size_t)index;
			}

			p = end + 1;
		} else if (c == '0') {
			value = 0;
			p += 2;

			if (octal_digit((unsigned char)*p)) {
				value = (unsigned int)(*p++ - '0');

				if (octal_digit((unsigned char)*p))
					value = value * 8 + (unsigned int)(*p++ - '0');
			}

			sp_buf_addcp(lit, value);
			continue;
		} else if (c >= '1' && c <= '9') {
			group = (size_t)(c - '0');
			p += 2;

			if (*p >= '0' && *p <= '9') {
				if (octal_digit(c) && octal_digit((unsigned char)p[0]) &&
				    octal_digit((unsigned char)p[1])) {
					value = (unsigned int)((c - '0') * 64 + (p[0] - '0') * 8 +
							       (p[1] - '0'));

					if (value > 0377)
						return static_cast<sp_vec*>(tpl_error(repl, here, "octal escape value "
								 "%.4s outside of range 0-0o377",
								 repl + here));

					sp_buf_addcp(lit, value);
					p += 2;
					continue;
				}

				group = group * 10 + (size_t)(*p++ - '0');
			}
		} else {
			p += 2;

			switch (c) {
			case 'a':
				sp_buf_addc(lit, '\a');
				break;
			case 'b':
				sp_buf_addc(lit, '\b');
				break;
			case 'f':
				sp_buf_addc(lit, '\f');
				break;
			case 'n':
				sp_buf_addc(lit, '\n');
				break;
			case 'r':
				sp_buf_addc(lit, '\r');
				break;
			case 't':
				sp_buf_addc(lit, '\t');
				break;
			case 'v':
				sp_buf_addc(lit, '\v');
				break;
			case '\\':
				sp_buf_addc(lit, '\\');
				break;
			default:
				if (ascii_alpha(c))
					return static_cast<sp_vec*>(tpl_error(repl, here, "bad escape \\%c", c));

				/* Kept with its backslash; a longer character follows as is. */

				sp_buf_addc(lit, '\\');
				p--;
				break;
			}

			continue;
		}

		if (group > re->ngroups)
			return static_cast<sp_vec*>(tpl_error(repl, pos, "invalid group reference %zu", group));

		tpl_flush(parts, &lit);
		part = SP_NEW(struct tpl_part);
		part->group = group;
		sp_vec_push(parts, part);
	}

	tpl_flush(parts, &lit);

	return parts;
}

/**
 * @brief Appends the expansion of a template for one match.
 *
 * @param out    Receives the text.
 * @param parts  Template from tpl_parse().
 * @param s      Subject.
 * @param ov     PCRE2 offset pairs of the match.
 */

static void tpl_expand(struct sp_buf *out, const struct sp_vec *parts, const char *s,
		       const PCRE2_SIZE *ov)
{
	const struct tpl_part *part;
	size_t k, g;

	for (k = 0; k < parts->len; k++) {
		part = static_cast<const tpl_part*>(parts->items[k]);
		g = part->group;

		if (part->text)
			sp_buf_add(out, part->text);
		else if (ov[2 * g] != PCRE2_UNSET && ov[2 * g + 1] > ov[2 * g])
			sp_buf_addn(out, s + ov[2 * g], ov[2 * g + 1] - ov[2 * g]);
	}
}

/**
 * @brief The loop behind every substitution.
 *
 * @param re     Compiled pattern, not NULL.
 * @param parts  Parsed template, or NULL to use the callback.
 * @param fn     Replacement callback when parts is NULL.
 * @param ctx    Passed to fn.
 * @param s      Subject; NULL reads as "".
 * @param count  Maximum number of replacements, 0 for all; a negative
 *               count replaces nothing.
 * @param n      Receives the number of replacements; may be NULL.
 * @return The new text; NULL when fn left an error pending.
 */

static char *sub_run(const struct sp_re *re, const struct sp_vec *parts, sp_re_repl_fn fn,
		     void *ctx, const char *s, int64_t count, size_t *n)
{
	struct sp_buf *out = sp_buf_new();
	struct scan sc;
	size_t last = 0, done = 0;
	const char *text;

	scan_begin(&sc, re, s);

	while ((!count || (int64_t)done < count) && scan_next(&sc)) {
		sp_buf_addn(out, sc.s + last, sc.ov[0] - last);

		if (parts) {
			tpl_expand(out, parts, sc.s, sc.ov);
		} else {
			text = fn(make_match(re, sc.s, sc.ov), ctx);

			if (!text && sp_err()) {
				scan_end(&sc);

				return NULL;
			}

			sp_buf_add(out, text);
		}

		last = sc.ov[1];
		done++;
	}

	scan_end(&sc);
	sp_buf_addn(out, sc.s + last, sc.len - last);

	if (n)
		*n = done;

	return sp_strdup(sp_buf_str(out));
}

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
		 size_t *n)
{
	struct sp_vec *parts;

	if (n)
		*n = 0;

	if (!re)
		return NULL;

	parts = tpl_parse(re, repl ? repl : "");

	if (!parts)
		return NULL;

	return sub_run(re, parts, NULL, NULL, s, count, n);
}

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

char *sp_re_sub(const struct sp_re *re, const char *repl, const char *s, int64_t count)
{
	return sp_re_subn(re, repl, s, count, NULL);
}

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
		   int64_t count)
{
	if (!re)
		return NULL;

	return sub_run(re, NULL, fn, ctx, s, count, NULL);
}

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

struct sp_strv *sp_re_split(const struct sp_re *re, const char *s, int64_t maxsplit)
{
	struct sp_strv *out;
	struct scan sc;
	size_t last = 0, done = 0, g;

	if (!re)
		return NULL;

	out = sp_strv_new();
	scan_begin(&sc, re, s);

	while ((!maxsplit || (int64_t)done < maxsplit) && scan_next(&sc)) {
		sp_strv_push(out, sp_strndup(sc.s + last, sc.ov[0] - last));

		for (g = 1; g <= re->ngroups; g++) {
			if (sc.ov[2 * g] == PCRE2_UNSET)
				sp_strv_push(out, NULL);
			else
				sp_strv_push(out, sp_strndup(sc.s + sc.ov[2 * g],
							     sc.ov[2 * g + 1] - sc.ov[2 * g]));
		}

		last = sc.ov[1];
		done++;
	}

	scan_end(&sc);
	sp_strv_push(out, sp_strndup(sc.s + last, sc.len - last));

	return out;
}

/**
 * @brief Backslash-escapes the characters that are special in a pattern.
 *
 * @param s  Any text.
 * @return The text matching s literally once used in a pattern (re.escape).
 */

char *sp_re_escape(const char *s)
{
	struct sp_buf *out = sp_buf_new();
	const char *p;

	for (p = s ? s : ""; *p; p++) {
		if (strchr("()[]{}?*+-|^$\\.&~# \t\n\r\v\f", *p))
			sp_buf_addc(out, '\\');

		sp_buf_addc(out, *p);
	}

	return sp_strdup(sp_buf_str(out));
}

/**
 * @brief re.search(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_search_p(const char *pattern, int flags, const char *s)
{
	return sp_re_search(sp_re_compile(pattern, flags), s);
}

/**
 * @brief re.match(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_match_p(const char *pattern, int flags, const char *s)
{
	return sp_re_match(sp_re_compile(pattern, flags), s);
}

/**
 * @brief re.fullmatch(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return The match, NULL when there is none or with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_match *sp_re_fullmatch_p(const char *pattern, int flags, const char *s)
{
	return sp_re_fullmatch(sp_re_compile(pattern, flags), s);
}

/**
 * @brief re.finditer(pattern, s, flags).
 *
 * @param pattern  Pattern text.
 * @param flags    Bitwise or of SP_RE_*.
 * @param s        Subject.
 * @return A vector of struct sp_match *; NULL with a pending error.
 * @exception ReError when the pattern is not valid.
 */

struct sp_vec *sp_re_finditer_p(const char *pattern, int flags, const char *s)
{
	return sp_re_finditer(sp_re_compile(pattern, flags), s);
}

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

struct sp_strv *sp_re_findall_p(const char *pattern, int flags, const char *s)
{
	return sp_re_findall(sp_re_compile(pattern, flags), s);
}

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
		  int64_t count)
{
	return sp_re_sub(sp_re_compile(pattern, flags), repl, s, count);
}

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
		   int64_t count, size_t *n)
{
	return sp_re_subn(sp_re_compile(pattern, flags), repl, s, count, n);
}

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
		     const char *s, int64_t count)
{
	return sp_re_sub_fn(sp_re_compile(pattern, flags), fn, ctx, s, count);
}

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

struct sp_strv *sp_re_split_p(const char *pattern, int flags, const char *s, int64_t maxsplit)
{
	return sp_re_split(sp_re_compile(pattern, flags), s, maxsplit);
}

/**
 * @brief Text of a group (m.group(index), m[index]).
 *
 * @param m      Match; NULL gives NULL.
 * @param index  0 for the whole match, else the group number.
 * @return The text; NULL when the group did not take part in the match or
 *         does not exist.
 */

const char *sp_match_group(const struct sp_match *m, size_t index)
{
	if (!m || index > m->re->ngroups)
		return NULL;

	return m->text[index];
}

/**
 * @brief Text of a named group (m.group("name")).
 *
 * @param m     Match; NULL gives NULL.
 * @param name  Group name.
 * @return The text; NULL when the group did not take part in the match or
 *         does not exist.
 */

const char *sp_match_named(const struct sp_match *m, const char *name)
{
	ssize_t index = m ? sp_re_group_index(m->re, name) : -1;

	return index < 0 ? NULL : m->text[index];
}

/**
 * @brief Byte offset where a group starts (m.start(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @return The offset in the subject; -1 when the group did not take part,
 *         does not exist, or m is NULL.
 */

ssize_t sp_match_start(const struct sp_match *m, size_t index)
{
	if (!m || index > m->re->ngroups)
		return -1;

	return m->span[2 * index];
}

/**
 * @brief Byte offset just after a group (m.end(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @return The offset in the subject; -1 when the group did not take part,
 *         does not exist, or m is NULL.
 */

ssize_t sp_match_end(const struct sp_match *m, size_t index)
{
	if (!m || index > m->re->ngroups)
		return -1;

	return m->span[2 * index + 1];
}

/**
 * @brief Byte offset where a named group starts (m.start("name")).
 *
 * @param m     Match.
 * @param name  Group name.
 * @return The offset, -1 as for sp_match_start().
 */

ssize_t sp_match_start_named(const struct sp_match *m, const char *name)
{
	ssize_t index = m ? sp_re_group_index(m->re, name) : -1;

	return index < 0 ? -1 : m->span[2 * index];
}

/**
 * @brief Byte offset just after a named group (m.end("name")).
 *
 * @param m     Match.
 * @param name  Group name.
 * @return The offset, -1 as for sp_match_end().
 */

ssize_t sp_match_end_named(const struct sp_match *m, const char *name)
{
	ssize_t index = m ? sp_re_group_index(m->re, name) : -1;

	return index < 0 ? -1 : m->span[2 * index + 1];
}

/**
 * @brief Both offsets of a group (m.span(index)).
 *
 * @param m      Match.
 * @param index  0 for the whole match, else the group number.
 * @param start  Receives the start offset or -1; may be NULL.
 * @param end    Receives the end offset or -1; may be NULL.
 * @return True when the group took part in the match.
 */

bool sp_match_span(const struct sp_match *m, size_t index, ssize_t *start, ssize_t *end)
{
	ssize_t from = sp_match_start(m, index);

	if (start)
		*start = from;

	if (end)
		*end = sp_match_end(m, index);

	return from >= 0;
}

/**
 * @brief Number of capturing groups of the pattern that matched.
 *
 * @param m  Match.
 * @return The count, 0 when m is NULL.
 */

size_t sp_match_ngroups(const struct sp_match *m)
{
	return m ? m->re->ngroups : 0;
}

/**
 * @brief The text of groups 1 to n (m.groups()).
 *
 * @param m  Match.
 * @return One item per group, NULL where the group did not take part; NULL
 *         when m is NULL.
 */

struct sp_strv *sp_match_groups(const struct sp_match *m)
{
	struct sp_strv *out;
	size_t g;

	if (!m)
		return NULL;

	out = sp_strv_new();

	for (g = 1; g <= m->re->ngroups; g++)
		sp_strv_push(out, m->text[g]);

	return out;
}

/**
 * @brief The named groups (m.groupdict()).
 *
 * @param m  Match.
 * @return A dict from group name to its text, None where the group did not
 *         take part, in the order of the pattern; NULL when m is NULL.
 */

sp_val *sp_match_groupdict(const struct sp_match *m)
{
	sp_val *out;
	size_t k;

	if (!m)
		return NULL;

	out = spv_dict();

	for (k = 0; k < m->re->nnames; k++)
		spv_set(out, m->re->names[k].name, spv_str(m->text[m->re->names[k].index]));

	return out;
}

/**
 * @brief Number of the capturing group that closed last (m.lastindex).
 *
 * Deduced from the offsets: when two groups end at the same place the
 * enclosing one wins, else the one written later in the pattern.
 *
 * @param m  Match.
 * @return The group number, 0 when no group took part or m is NULL.
 */

size_t sp_match_lastindex(const struct sp_match *m)
{
	return m ? m->lastindex : 0;
}

/**
 * @brief Name of the capturing group that closed last (m.lastgroup).
 *
 * @param m  Match.
 * @return The name; NULL when that group has no name or no group took part.
 */

const char *sp_match_lastgroup(const struct sp_match *m)
{
	size_t k;

	if (!m || !m->lastindex)
		return NULL;

	for (k = 0; k < m->re->nnames; k++)
		if (m->re->names[k].index == m->lastindex)
			return m->re->names[k].name;

	return NULL;
}

/**
 * @brief The subject the match was found in (m.string).
 *
 * @param m  Match.
 * @return The pointer given to the matching function, "" when that was NULL.
 */

const char *sp_match_string(const struct sp_match *m)
{
	return m ? m->string : NULL;
}

/**
 * @brief The pattern that produced the match (m.re).
 *
 * @param m  Match.
 * @return The compiled pattern, NULL when m is NULL.
 */

const struct sp_re *sp_match_re(const struct sp_match *m)
{
	return m ? m->re : NULL;
}

/**
 * @brief Expands a replacement template on one match (m.expand).
 *
 * @param m     Match.
 * @param repl  Template, in the syntax of sp_re_sub().
 * @return The expanded text; NULL with a pending error, or when m is NULL.
 * @exception ReError for a template that is not valid.
 * @exception IndexError for \g<name> naming a group the pattern lacks.
 */

char *sp_match_expand(const struct sp_match *m, const char *repl)
{
	const struct tpl_part *part;
	struct sp_vec *parts;
	struct sp_buf *out;
	size_t k;

	if (!m)
		return NULL;

	parts = tpl_parse(m->re, repl ? repl : "");

	if (!parts)
		return NULL;

	out = sp_buf_new();

	for (k = 0; k < parts->len; k++) {
		part = static_cast<const tpl_part*>(parts->items[k]);
		sp_buf_add(out, part->text ? part->text : m->text[part->group]);
	}

	return sp_strdup(sp_buf_str(out));
}
