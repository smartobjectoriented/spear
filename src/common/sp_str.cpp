/* SPDX-License-Identifier: Apache-2.0 */
/* UTF-8 string functions, the string buffer and the list of strings. */

#include <common/sp_str.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <wctype.h>

#include <common/sp_coll.h>

/**
 * @brief Reads a NULL string as "".
 *
 * @param s  String; may be NULL.
 * @return s, or "" when it is NULL.
 */

static const char *nn(const char *s)
{
	return s ? s : "";
}

/**
 * @brief Copies the first bytes of a string.
 *
 * @param s  At least n readable bytes; may be NULL when n is 0.
 * @param n  Number of bytes to copy.
 * @return The copy, NUL-terminated.
 */

char *sp_strndup(const char *s, size_t n)
{
	char *out = static_cast<char*>(sp_alloc_atomic(n + 1));

	if (n)
		memcpy(out, s, n);

	return out;
}

/**
 * @brief Copies a string.
 *
 * @param s  String to copy.
 * @return The copy.
 */

char *sp_strdup(const char *s)
{
	s = nn(s);

	return sp_strndup(s, strlen(s));
}

/**
 * @brief Formats into a fresh string from an argument list.
 *
 * @param fmt  printf format.
 * @param ap   Arguments of the format.
 * @return The formatted text.
 */

char *sp_vfmt(const char *fmt, va_list ap)
{
	va_list copy;
	char *out;
	int n;

	va_copy(copy, ap);
	n = vsnprintf(NULL, 0, fmt, copy);
	va_end(copy);

	if (n < 0)
		sp_panic("bad format string: %s", fmt);

	out = static_cast<char*>(sp_alloc_atomic((size_t)n + 1));
	vsnprintf(out, (size_t)n + 1, fmt, ap);

	return out;
}

/**
 * @brief Formats into a fresh string.
 *
 * @param fmt  printf format.
 * @param ...  Arguments of the format.
 * @return The formatted text.
 */

char *sp_fmt(const char *fmt, ...)
{
	va_list ap;
	char *out;

	va_start(ap, fmt);
	out = sp_vfmt(fmt, ap);
	va_end(ap);

	return out;
}

/**
 * @brief Concatenates its arguments.
 *
 * @param first  First string.
 * @param ...    The other strings, then the NULL that ends them.
 * @return The concatenation.
 */

char *sp_cat(const char *first, ...)
{
	struct sp_buf *buf = sp_buf_new();
	const char *part;
	va_list ap;

	va_start(ap, first);

	for (part = first; part; part = va_arg(ap, const char *))
		sp_buf_add(buf, part);

	va_end(ap);

	return sp_buf_str(buf);
}

/**
 * @brief Tells whether two strings are equal.
 *
 * @param a  First string.
 * @param b  Second string.
 * @return true when they hold the same bytes. NULL equals only NULL.
 */

bool sp_streq(const char *a, const char *b)
{
	if (!a || !b)
		return a == b;

	return strcmp(a, b) == 0;
}

/**
 * @brief Tells whether a string has no content.
 *
 * @param s  String to test.
 * @return true for NULL and "".
 */

bool sp_empty(const char *s)
{
	return !s || !s[0];
}

/**
 * @brief Substitutes a default for an empty string.
 *
 * @param s     String to use when it has content.
 * @param dflt  Used when s is NULL or "".
 * @return s or dflt itself, not a copy.
 */

const char *sp_or(const char *s, const char *dflt)
{
	return sp_empty(s) ? dflt : s;
}

/**
 * @brief Tells whether a string begins with a prefix.
 *
 * @param s       String to test.
 * @param prefix  Expected beginning.
 * @return true when it does; always true for an empty prefix.
 */

bool sp_startswith(const char *s, const char *prefix)
{
	s = nn(s);
	prefix = nn(prefix);

	return strncmp(s, prefix, strlen(prefix)) == 0;
}

/**
 * @brief Tells whether a string ends with a suffix.
 *
 * @param s       String to test.
 * @param suffix  Expected ending.
 * @return true when it does; always true for an empty suffix.
 */

bool sp_endswith(const char *s, const char *suffix)
{
	size_t ls, lx;

	s = nn(s);
	suffix = nn(suffix);
	ls = strlen(s);
	lx = strlen(suffix);

	return lx <= ls && memcmp(s + ls - lx, suffix, lx) == 0;
}

/**
 * @brief Tells whether a string holds a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return true when sub occurs in s.
 */

bool sp_contains(const char *s, const char *sub)
{
	return strstr(nn(s), nn(sub)) != NULL;
}

/**
 * @brief Finds the first occurrence of a substring at or after an offset.
 *
 * @param s      String to search.
 * @param sub    Substring to look for.
 * @param start  Byte offset where the search begins.
 * @return Byte offset of the match from the beginning of s; -1 when there is
 *         none or start is past the end.
 */

ssize_t sp_find_from(const char *s, const char *sub, size_t start)
{
	const char *hit;

	s = nn(s);

	if (start > strlen(s))
		return -1;

	hit = strstr(s + start, nn(sub));

	return hit ? hit - s : -1;
}

/**
 * @brief Finds the first occurrence of a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return Byte offset of the match; -1 when there is none.
 */

ssize_t sp_find(const char *s, const char *sub)
{
	return sp_find_from(s, sub, 0);
}

/**
 * @brief Finds the last occurrence of a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return Byte offset of the match; -1 when there is none.
 */

ssize_t sp_rfind(const char *s, const char *sub)
{
	size_t ls, lx;
	ssize_t i;

	s = nn(s);
	sub = nn(sub);
	ls = strlen(s);
	lx = strlen(sub);

	if (lx > ls)
		return -1;

	for (i = (ssize_t)(ls - lx); i >= 0; i--)
		if (memcmp(s + i, sub, lx) == 0)
			return i;

	return -1;
}

/**
 * @brief Counts the occurrences of a substring that do not overlap.
 *
 * @param s    String to search.
 * @param sub  Substring to count.
 * @return The count; for an empty sub, the number of code points plus one.
 */

size_t sp_count(const char *s, const char *sub)
{
	size_t lx, n = 0;
	const char *p;

	s = nn(s);
	sub = nn(sub);
	lx = strlen(sub);

	if (!lx)
		return sp_cplen(s) + 1;

	for (p = strstr(s, sub); p; p = strstr(p + lx, sub))
		n++;

	return n;
}

/**
 * @brief Decodes one code point of UTF-8 text.
 *
 * @param p  Position in a NUL-terminated string; advanced past what was read.
 * @return The code point. An invalid byte is returned as 0xDC00 + byte and
 *         consumes one byte.
 */

uint32_t sp_utf8_next(const char **p)
{
	const unsigned char *s = (const unsigned char *)*p;
	uint32_t cp;
	int extra, i;

	if (s[0] < 0x80) {
		*p += 1;
		return s[0];
	}

	if (s[0] >= 0xC2 && s[0] <= 0xDF) {
		cp = s[0] & 0x1F;
		extra = 1;
	} else if (s[0] >= 0xE0 && s[0] <= 0xEF) {
		cp = s[0] & 0x0F;
		extra = 2;
	} else if (s[0] >= 0xF0 && s[0] <= 0xF4) {
		cp = s[0] & 0x07;
		extra = 3;
	} else {
		goto invalid;
	}

	for (i = 1; i <= extra; i++) {
		if ((s[i] & 0xC0) != 0x80)
			goto invalid;

		cp = (cp << 6) | (s[i] & 0x3F);
	}

	/* Overlong forms and code points past the Unicode range. */

	if ((extra == 2 && cp < 0x800) || (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
		goto invalid;

	*p += extra + 1;

	return cp;

invalid:
	*p += 1;

	return 0xDC00 + s[0];
}

/**
 * @brief Encodes one code point in UTF-8.
 *
 * @param cp   Code point.
 * @param out  Receives the bytes, without a terminator.
 * @return The number of bytes written, 1 to 4.
 */

size_t sp_utf8_encode(uint32_t cp, char out[4])
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}

	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}

	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}

	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));

	return 4;
}

/**
 * @brief Tells whether sp_utf8_next() has just reported an invalid byte.
 *
 * @param cp      What it returned.
 * @param before  Position before the call.
 * @param after   Position after the call.
 * @return true when cp stands for one invalid byte, not for a decoded code point.
 */

static bool is_escaped_byte(uint32_t cp, const char *before, const char *after)
{
	return cp >= 0xDC80 && cp <= 0xDCFF && after - before == 1;
}

/**
 * @brief Tells whether bytes are well-formed UTF-8.
 *
 * @param data  Bytes to check; a terminator is not needed.
 * @param len   Number of bytes.
 * @return false on an invalid byte, a truncated sequence or an encoded surrogate.
 */

bool sp_utf8_valid(const char *data, size_t len)
{
	const char *p = data, *end = data + len;
	char *copy = NULL;

	/* sp_utf8_next() reads up to three bytes ahead: give it a terminator. */

	if (len && data[len - 1] != '\0') {
		copy = sp_strndup(data, len);
		p = copy;
		end = copy + len;
	}

	while (p < end) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);

		if (is_escaped_byte(cp, before, p) || p > end)
			return false;

		/* UTF-8 encoded surrogates are not valid text either. */

		if (cp >= 0xD800 && cp <= 0xDFFF)
			return false;
	}

	return true;
}

/**
 * @brief Makes a valid UTF-8 string out of arbitrary bytes.
 *
 * @param data  Bytes to convert; a terminator is not needed.
 * @param len   Number of bytes.
 * @return The text, where U+FFFD replaces every invalid byte, encoded
 *         surrogate and NUL byte.
 */

char *sp_utf8_replace(const char *data, size_t len)
{
	struct sp_buf *buf = sp_buf_new();
	char *copy = sp_strndup(data, len);
	const char *p = copy, *end = copy + len;

	while (p < end) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);

		if (cp == 0 || is_escaped_byte(cp, before, p) || (cp >= 0xD800 && cp <= 0xDFFF))
			sp_buf_add(buf, "\xEF\xBF\xBD");
		else
			sp_buf_addn(buf, before, (size_t)(p - before));
	}

	return sp_buf_str(buf);
}

/**
 * @brief Tells whether a code point is whitespace.
 *
 * @param cp  Code point.
 * @return true for the Unicode White_Space set and for U+001C to U+001F.
 */

bool sp_cp_isspace(uint32_t cp)
{
	if (cp < 0x80)
		return cp == ' ' || (cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x1F);

	return cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
	       cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

/**
 * @brief Measures a string in code points.
 *
 * @param s  String to measure.
 * @return The number of code points; an invalid byte counts for one.
 */

size_t sp_cplen(const char *s)
{
	size_t n = 0;

	for (s = nn(s); *s; n++)
		sp_utf8_next(&s);

	return n;
}

/**
 * @brief Resolves slice bounds against the length of a sequence.
 *
 * @param len    Length of the sequence.
 * @param start  In: first position, negative from the end. Out: within [0, len].
 * @param end    In: position after the last, negative from the end. Out:
 *               within [*start, len].
 */

void sp_slice_bounds(size_t len, int64_t *start, int64_t *end)
{
	int64_t n = (int64_t)len;

	if (*start < 0)
		*start = *start + n < 0 ? 0 : *start + n;
	else if (*start > n)
		*start = n;

	if (*end < 0)
		*end = *end + n < 0 ? 0 : *end + n;
	else if (*end > n)
		*end = n;

	if (*end < *start)
		*end = *start;
}

/**
 * @brief Copies the bytes [start, end) of a string.
 *
 * @param s      String to slice.
 * @param start  First byte; negative counts from the end.
 * @param end    Byte after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

char *sp_slice(const char *s, int64_t start, int64_t end)
{
	s = nn(s);
	sp_slice_bounds(strlen(s), &start, &end);

	return sp_strndup(s + start, (size_t)(end - start));
}

/**
 * @brief Copies the code points [start, end) of a string.
 *
 * @param s      String to slice.
 * @param start  First code point; negative counts from the end.
 * @param end    Code point after the last; negative counts from the end,
 *               SP_END is the end. Bounds out of range are clamped.
 * @return The slice.
 */

char *sp_cpslice(const char *s, int64_t start, int64_t end)
{
	const char *from, *p;
	int64_t i;

	s = nn(s);

	/* Positive bounds need no count of the whole string. */

	if (start < 0 || (end < 0))
		sp_slice_bounds(sp_cplen(s), &start, &end);
	else if (end < start)
		end = start;

	for (p = s, i = 0; i < start && *p; i++)
		sp_utf8_next(&p);

	from = p;

	for (; i < end && *p; i++)
		sp_utf8_next(&p);

	return sp_strndup(from, (size_t)(p - from));
}

/**
 * @brief Reads one code point of a string.
 *
 * @param s  String to read.
 * @param i  Index in code points; negative counts from the end.
 * @return The code point; 0 when i is out of range.
 */

uint32_t sp_cpat(const char *s, int64_t i)
{
	const char *p = nn(s);
	int64_t k;

	if (i < 0) {
		i += (int64_t)sp_cplen(p);

		if (i < 0)
			return 0;
	}

	for (k = 0; k < i && *p; k++)
		sp_utf8_next(&p);

	return *p ? sp_utf8_next(&p) : 0;
}

/**
 * @brief Converts the case of every code point of a string.
 *
 * @param s    String to convert.
 * @param map  towlower or towupper.
 * @return The converted copy; invalid bytes are kept as they are.
 */

static char *map_case(const char *s, wint_t (*map)(wint_t))
{
	struct sp_buf *buf = sp_buf_new();
	const char *p = nn(s);

	while (*p) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);

		if (cp >= 0xD800 && cp <= 0xDFFF)
			sp_buf_addn(buf, before, (size_t)(p - before));
		else if (cp < 0x80)
			sp_buf_addc(buf, (char)(map == towlower ? tolower((int)cp) : toupper((int)cp)));
		else
			sp_buf_addcp(buf, (uint32_t)map((wint_t)cp));
	}

	return sp_buf_str(buf);
}

/**
 * @brief Converts every letter to lower case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_lower(const char *s)
{
	return map_case(s, towlower);
}

/**
 * @brief Folds case for caseless comparison.
 *
 * Lower-cases, and also maps the sharp s to "ss" and the final sigma to the
 * plain one, so that two spellings of one word compare equal.
 *
 * @param s  String to fold.
 * @return The folded copy.
 */

char *sp_casefold(const char *s)
{
	char *folded = sp_lower(s);

	folded = sp_replace(folded, "\xC3\x9F", "ss");
	folded = sp_replace(folded, "\xE1\xBA\x9E", "ss");

	return sp_replace(folded, "\xCF\x82", "\xCF\x83");
}

/**
 * @brief Converts every letter to upper case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_upper(const char *s)
{
	return map_case(s, towupper);
}

/**
 * @brief Puts the first code point in upper case and the rest in lower case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_capitalize(const char *s)
{
	const char *p = nn(s);

	if (!*p)
		return sp_strdup("");

	sp_utf8_next(&p);

	return sp_cat(sp_upper(sp_strndup(nn(s), (size_t)(p - nn(s)))), sp_lower(p), NULL);
}

/**
 * @brief Puts the first letter of every word in upper case, the others in lower case.
 *
 * @param s  String to convert; a word is a run of letters.
 * @return The converted copy.
 */

char *sp_title(const char *s)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p = nn(s);
	bool in_word = false;

	while (*p) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);
		char *one = sp_strndup(before, (size_t)(p - before));
		bool alpha = cp < 0x80 ? isalpha((int)cp) != 0 : iswalpha((wint_t)cp) != 0;

		sp_buf_add(buf, !alpha ? one : in_word ? sp_lower(one) : sp_upper(one));
		in_word = alpha;
	}

	return sp_buf_str(buf);
}

/**
 * @brief Tells whether a code point belongs to a set.
 *
 * @param cp     Code point.
 * @param chars  The set, as a string.
 * @return true when chars holds cp.
 */

static bool cp_in(uint32_t cp, const char *chars)
{
	const char *p = chars;

	while (*p)
		if (sp_utf8_next(&p) == cp)
			return true;

	return false;
}

/**
 * @brief Removes code points from the ends of a string.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; NULL for whitespace.
 * @param left   Trim the beginning.
 * @param right  Trim the end.
 * @return The trimmed copy.
 */

static char *strip_impl(const char *s, const char *chars, bool left, bool right)
{
	const char *start, *end, *p;

	s = nn(s);
	start = s;
	end = s + strlen(s);

	if (left) {
		for (p = s; *p;) {
			const char *before = p;
			uint32_t cp = sp_utf8_next(&p);

			if (!(chars ? cp_in(cp, chars) : sp_cp_isspace(cp))) {
				p = before;
				break;
			}
		}

		start = p;
	}

	if (right) {
		const char *last_kept = start;

		for (p = start; *p;) {
			uint32_t cp = sp_utf8_next(&p);

			if (!(chars ? cp_in(cp, chars) : sp_cp_isspace(cp)))
				last_kept = p;
		}

		end = last_kept;
	}

	return sp_strndup(start, (size_t)(end - start));
}

/**
 * @brief Removes leading and trailing whitespace, as sp_cp_isspace() defines it.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_strip(const char *s)
{
	return strip_impl(s, NULL, true, true);
}

/**
 * @brief Removes leading whitespace.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_lstrip(const char *s)
{
	return strip_impl(s, NULL, true, false);
}

/**
 * @brief Removes trailing whitespace.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_rstrip(const char *s)
{
	return strip_impl(s, NULL, false, true);
}

/**
 * @brief Removes the leading and trailing code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_strip_chars(const char *s, const char *chars)
{
	return strip_impl(s, nn(chars), true, true);
}

/**
 * @brief Removes the leading code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_lstrip_chars(const char *s, const char *chars)
{
	return strip_impl(s, nn(chars), true, false);
}

/**
 * @brief Removes the trailing code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_rstrip_chars(const char *s, const char *chars)
{
	return strip_impl(s, nn(chars), false, true);
}

/**
 * @brief Removes a prefix, once, when the string begins with it.
 *
 * @param s       String to shorten.
 * @param prefix  Beginning to remove.
 * @return The string without the prefix, or a copy of s.
 */

char *sp_removeprefix(const char *s, const char *prefix)
{
	s = nn(s);

	if (!sp_empty(prefix) && sp_startswith(s, prefix))
		return sp_strdup(s + strlen(prefix));

	return sp_strdup(s);
}

/**
 * @brief Removes a suffix, once, when the string ends with it.
 *
 * @param s       String to shorten.
 * @param suffix  Ending to remove.
 * @return The string without the suffix, or a copy of s.
 */

char *sp_removesuffix(const char *s, const char *suffix)
{
	s = nn(s);

	if (!sp_empty(suffix) && sp_endswith(s, suffix))
		return sp_strndup(s, strlen(s) - strlen(suffix));

	return sp_strdup(s);
}

/**
 * @brief Replaces the first occurrences of a substring.
 *
 * @param s      String to rewrite.
 * @param old    Substring to replace; "" matches before every code point and
 *               at the end.
 * @param new_   Replacement.
 * @param count  Largest number of replacements; negative for all.
 * @return The rewritten copy.
 */

char *sp_replace_n(const char *s, const char *old, const char *new_, int64_t count)
{
	struct sp_buf *buf = sp_buf_new();
	size_t lo;
	const char *p, *hit;

	s = nn(s);
	old = nn(old);
	new_ = nn(new_);
	lo = strlen(old);

	if (!lo) {
		/* An empty old matches before every code point and at the end. */

		for (p = s; *p && count != 0; count--) {
			const char *before = p;

			sp_utf8_next(&p);
			sp_buf_add(buf, new_);
			sp_buf_addn(buf, before, (size_t)(p - before));
		}

		if (count != 0)
			sp_buf_add(buf, new_);

		sp_buf_add(buf, p);

		return sp_buf_str(buf);
	}

	for (p = s; count != 0 && (hit = strstr(p, old)); count--) {
		sp_buf_addn(buf, p, (size_t)(hit - p));
		sp_buf_add(buf, new_);
		p = hit + lo;
	}

	sp_buf_add(buf, p);

	return sp_buf_str(buf);
}

/**
 * @brief Replaces every occurrence of a substring.
 *
 * @param s     String to rewrite.
 * @param old   Substring to replace; "" matches before every code point and
 *              at the end.
 * @param new_  Replacement.
 * @return The rewritten copy.
 */

char *sp_replace(const char *s, const char *old, const char *new_)
{
	return sp_replace_n(s, old, new_, -1);
}

/**
 * @brief Splits a string on whitespace runs, without empty pieces.
 *
 * @param s         String to split, not NULL.
 * @param maxsplit  Largest number of splits; negative for no limit.
 * @return The pieces; once maxsplit is reached, the last one is the rest of the
 *         string without its trailing whitespace.
 */

static struct sp_strv *split_whitespace(const char *s, int64_t maxsplit)
{
	struct sp_strv *out = sp_strv_new();
	const char *p = s;

	for (;;) {
		const char *start, *before;

		for (;;) {
			before = p;

			if (!*p || !sp_cp_isspace(sp_utf8_next(&p)))
				break;
		}

		p = before;

		if (!*p)
			break;

		if (maxsplit == 0) {
			sp_strv_push(out, sp_rstrip(p));
			break;
		}

		start = p;

		for (;;) {
			before = p;

			if (!*p || sp_cp_isspace(sp_utf8_next(&p)))
				break;
		}

		sp_strv_push(out, sp_strndup(start, (size_t)(before - start)));
		p = before;
		maxsplit--;
	}

	return out;
}

/**
 * @brief Splits a string at its first separators.
 *
 * @param s         String to split.
 * @param sep       Separator; NULL splits on whitespace runs.
 * @param maxsplit  Largest number of splits, the last piece being the rest of
 *                  the string; negative for no limit.
 * @return The pieces; NULL with a pending error on failure.
 * @exception ValueError when sep is "".
 */

struct sp_strv *sp_split_n(const char *s, const char *sep, int64_t maxsplit)
{
	struct sp_strv *out;
	const char *p, *hit;
	size_t lsep;

	s = nn(s);

	if (!sep)
		return split_whitespace(s, maxsplit);

	lsep = strlen(sep);

	if (!lsep)
		return static_cast<sp_strv*>(sp_raise(&ValueError, "empty separator"));

	out = sp_strv_new();

	for (p = s; maxsplit != 0 && (hit = strstr(p, sep)); maxsplit--) {
		sp_strv_push(out, sp_strndup(p, (size_t)(hit - p)));
		p = hit + lsep;
	}

	sp_strv_push(out, sp_strdup(p));

	return out;
}

/**
 * @brief Splits a string at every separator.
 *
 * @param s    String to split.
 * @param sep  Separator; NULL splits on whitespace runs and gives no empty
 *             piece.
 * @return The pieces; NULL with a pending error on failure.
 * @exception ValueError when sep is "".
 */

struct sp_strv *sp_split(const char *s, const char *sep)
{
	return sp_split_n(s, sep, -1);
}

/**
 * @brief Splits a string at its last separators.
 *
 * @param s         String to split.
 * @param sep       Separator; NULL splits on whitespace runs.
 * @param maxsplit  Largest number of splits, the first piece being the rest
 *                  of the string; negative for no limit.
 * @return The pieces, in the order of the string; NULL with a pending error
 *         on failure.
 * @exception ValueError when sep is "".
 */

struct sp_strv *sp_rsplit_n(const char *s, const char *sep, int64_t maxsplit)
{
	struct sp_strv *out, *all;
	size_t lsep, end;
	ssize_t i;

	s = nn(s);

	if (maxsplit < 0)
		return sp_split_n(s, sep, -1);

	if (!sep) {
		/* Whitespace runs from the right: split all, then rejoin the head. */

		all = split_whitespace(s, -1);

		if ((int64_t)all->len <= maxsplit + 1)
			return all;

		out = sp_strv_new();
		end = strlen(s);

		for (i = 0; i < maxsplit; i++) {
			const char *piece = all->items[all->len - 1 - (size_t)i];
			char *head = sp_rstrip(sp_strndup(s, end));

			end = strlen(head) - strlen(piece);
		}

		sp_strv_push(out, sp_rstrip(sp_lstrip(sp_strndup(s, end))));

		for (i = maxsplit - 1; i >= 0; i--)
			sp_strv_push(out, all->items[all->len - 1 - (size_t)i]);

		return out;
	}

	lsep = strlen(sep);

	if (!lsep)
		return static_cast<sp_strv*>(sp_raise(&ValueError, "empty separator"));

	out = sp_strv_new();
	end = strlen(s);

	while (maxsplit-- > 0) {
		char *head = sp_strndup(s, end);
		ssize_t hit = sp_rfind(head, sep);

		if (hit < 0)
			break;

		sp_strv_push(out, sp_strndup(s + hit + lsep, end - (size_t)hit - lsep));
		end = (size_t)hit;
	}

	sp_strv_push(out, sp_strndup(s, end));

	return sp_strv_reversed(out);
}

/**
 * @brief Splits a string into its lines.
 *
 * A line ends at \n, \r, \r\n, \v, \f, U+001C to U+001E, U+0085, U+2028 or
 * U+2029. A terminator at the very end does not open an empty last line.
 *
 * @param s         String to split.
 * @param keepends  Keep each line's terminator.
 * @return The lines.
 */

struct sp_strv *sp_splitlines(const char *s, bool keepends)
{
	struct sp_strv *out = sp_strv_new();
	const char *p = nn(s), *start = p;

	while (*p) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);
		const char *eol = before;

		if (cp == '\r') {
			if (*p == '\n')
				p++;
		} else if (!(cp == '\n' || cp == '\v' || cp == '\f' || cp == 0x1C || cp == 0x1D ||
			     cp == 0x1E || cp == 0x85 || cp == 0x2028 || cp == 0x2029)) {
			continue;
		}

		sp_strv_push(out, sp_strndup(start, (size_t)((keepends ? p : eol) - start)));
		start = p;
	}

	if (*start)
		sp_strv_push(out, sp_strdup(start));

	return out;
}

/**
 * @brief Splits a string at the first occurrence of a separator.
 *
 * @param s     String to split.
 * @param sep   Separator.
 * @param head  Receives the text before the separator, all of s when it is
 *              absent; may be NULL.
 * @param tail  Receives the text after the separator, "" when it is absent;
 *              may be NULL.
 * @return true when the separator was found.
 */

bool sp_partition(const char *s, const char *sep, char **head, char **tail)
{
	ssize_t hit;

	s = nn(s);
	hit = sp_find(s, sep);

	if (head)
		*head = hit < 0 ? sp_strdup(s) : sp_strndup(s, (size_t)hit);

	if (tail)
		*tail = hit < 0 ? sp_strdup("") : sp_strdup(s + hit + strlen(sep));

	return hit >= 0;
}

/**
 * @brief Splits a string at the last occurrence of a separator.
 *
 * @param s     String to split.
 * @param sep   Separator.
 * @param head  Receives the text before the separator, "" when it is absent;
 *              may be NULL.
 * @param tail  Receives the text after the separator, all of s when it is
 *              absent; may be NULL.
 * @return true when the separator was found.
 */

bool sp_rpartition(const char *s, const char *sep, char **head, char **tail)
{
	ssize_t hit;

	s = nn(s);
	hit = sp_rfind(s, sep);

	/* Without sep the whole string goes in the tail, not in the head. */

	if (head)
		*head = hit < 0 ? sp_strdup("") : sp_strndup(s, (size_t)hit);

	if (tail)
		*tail = hit < 0 ? sp_strdup(s) : sp_strdup(s + hit + strlen(sep));

	return hit >= 0;
}

/**
 * @brief Concatenates strings with a separator between them.
 *
 * @param sep    Separator.
 * @param parts  Strings to join; may be NULL.
 * @return The joined text.
 */

char *sp_join(const char *sep, const struct sp_strv *parts)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		if (i)
			sp_buf_add(buf, sep);

		sp_buf_add(buf, parts->items[i]);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Tells whether every code point of a string passes a test.
 *
 * @param s     String to test.
 * @param pred  Test of one code point.
 * @return true when they all pass; false for an empty string.
 */

static bool all_cp(const char *s, bool (*pred)(uint32_t))
{
	const char *p = nn(s);

	if (!*p)
		return false;

	while (*p)
		if (!pred(sp_utf8_next(&p)))
			return false;

	return true;
}

/**
 * @brief Tells whether a code point is a digit.
 *
 * @param cp  Code point.
 * @return true when it is.
 */

static bool cp_isdigit(uint32_t cp)
{
	return cp < 0x80 ? isdigit((int)cp) != 0 : iswdigit((wint_t)cp) != 0;
}

/**
 * @brief Tells whether a code point is a letter.
 *
 * @param cp  Code point.
 * @return true when it is.
 */

static bool cp_isalpha(uint32_t cp)
{
	return cp < 0x80 ? isalpha((int)cp) != 0 : iswalpha((wint_t)cp) != 0;
}

/**
 * @brief Tells whether a code point is a letter or a digit.
 *
 * @param cp  Code point.
 * @return true when it is.
 */

static bool cp_isalnum(uint32_t cp)
{
	return cp_isalpha(cp) || cp_isdigit(cp);
}

/**
 * @brief Tells whether a string is made of digits only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a digit.
 */

bool sp_isdigit(const char *s)
{
	return all_cp(s, cp_isdigit);
}

/**
 * @brief Tells whether a string is made of letters only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a letter.
 */

bool sp_isalpha(const char *s)
{
	return all_cp(s, cp_isalpha);
}

/**
 * @brief Tells whether a string is made of letters and digits only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a letter or a digit.
 */

bool sp_isalnum(const char *s)
{
	return all_cp(s, cp_isalnum);
}

/**
 * @brief Tells whether a string is made of whitespace only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is whitespace.
 */

bool sp_isspace(const char *s)
{
	return all_cp(s, sp_cp_isspace);
}

/**
 * @brief Tells whether the cased letters of a string are all of one case.
 *
 * @param s      String to test.
 * @param upper  Expect upper case; false expects lower case.
 * @return true when s has at least one cased letter and none of the other case.
 */

static bool cased(const char *s, bool upper)
{
	const char *p = nn(s);
	bool seen = false;

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);
		bool up = cp < 0x80 ? isupper((int)cp) != 0 : iswupper((wint_t)cp) != 0;
		bool low = cp < 0x80 ? islower((int)cp) != 0 : iswlower((wint_t)cp) != 0;

		if (upper ? low : up)
			return false;

		seen = seen || up || low;
	}

	return seen;
}

/**
 * @brief Tells whether the letters of a string are all upper case.
 *
 * @param s  String to test.
 * @return true when s has at least one cased letter and none in lower case.
 */

bool sp_isupper(const char *s)
{
	return cased(s, true);
}

/**
 * @brief Tells whether the letters of a string are all lower case.
 *
 * @param s  String to test.
 * @return true when s has at least one cased letter and none in upper case.
 */

bool sp_islower(const char *s)
{
	return cased(s, false);
}

/**
 * @brief Tells whether a string is pure ASCII.
 *
 * @param s  String to test.
 * @return true when no byte is above 0x7F; true for "".
 */

bool sp_isascii(const char *s)
{
	const unsigned char *p;

	for (p = (const unsigned char *)nn(s); *p; p++)
		if (*p >= 0x80)
			return false;

	return true;
}

/**
 * @brief Tells whether a string can be an identifier.
 *
 * @param s  String to test.
 * @return true when s is not empty, is made of letters, digits and underscores
 *         and does not begin with a digit.
 */

bool sp_isidentifier(const char *s)
{
	const char *p = nn(s);
	bool first = true;

	if (!*p)
		return false;

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);

		if (!(cp == '_' || cp_isalpha(cp) || (!first && cp_isdigit(cp))))
			return false;

		first = false;
	}

	return true;
}

/**
 * @brief Pads a string up to a width in code points.
 *
 * @param s               String to pad.
 * @param width           Width to reach.
 * @param fill            Padding character.
 * @param left_share_num  Side of the padding: 0 right, 2 left, 1 both.
 * @return The padded copy; a copy of s when it is already that wide.
 */

static char *pad(const char *s, size_t width, char fill, size_t left_share_num)
{
	size_t len = sp_cplen(s), total, left, i;
	struct sp_buf *buf;

	s = nn(s);

	if (len >= width)
		return sp_strdup(s);

	total = width - len;

	/* left_share_num: 0 = all padding right, 2 = all left, 1 = centred. */

	if (left_share_num == 0)
		left = 0;
	else if (left_share_num == 2)
		left = total;
	else
		left = total / 2 + (total & width & 1);

	buf = sp_buf_new();

	for (i = 0; i < left; i++)
		sp_buf_addc(buf, fill);

	sp_buf_add(buf, s);

	for (i = left; i < total; i++)
		sp_buf_addc(buf, fill);

	return sp_buf_str(buf);
}

/**
 * @brief Pads a string on the right.
 *
 * @param s      String to pad.
 * @param width  Width to reach, in code points.
 * @param fill   Padding character, ASCII.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_ljust(const char *s, size_t width, char fill)
{
	return pad(s, width, fill, 0);
}

/**
 * @brief Pads a string on the left.
 *
 * @param s      String to pad.
 * @param width  Width to reach, in code points.
 * @param fill   Padding character, ASCII.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_rjust(const char *s, size_t width, char fill)
{
	return pad(s, width, fill, 2);
}

/**
 * @brief Pads a string on both sides.
 *
 * An odd amount of padding puts the extra character on the left when width
 * is odd, on the right when it is even.
 *
 * @param s      String to pad.
 * @param width  Width to reach, in code points.
 * @param fill   Padding character, ASCII.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_center(const char *s, size_t width, char fill)
{
	return pad(s, width, fill, 1);
}

/**
 * @brief Pads a number with zeros on the left, after its sign.
 *
 * @param s      Text of the number.
 * @param width  Width to reach, in code points.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_zfill(const char *s, size_t width)
{
	size_t len;

	s = nn(s);
	len = sp_cplen(s);

	if (len >= width)
		return sp_strdup(s);

	if (s[0] == '+' || s[0] == '-')
		return sp_cat(sp_strndup(s, 1), sp_repeat("0", width - len), s + 1, NULL);

	return sp_cat(sp_repeat("0", width - len), s, NULL);
}

/**
 * @brief Concatenates copies of a string.
 *
 * @param s  String to repeat.
 * @param n  Number of copies.
 * @return The repeated text.
 */

char *sp_repeat(const char *s, size_t n)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; i < n; i++)
		sp_buf_add(buf, s);

	return sp_buf_str(buf);
}

#include "sp_repr_table.inc"

/**
 * @brief Tells whether sp_repr() writes a code point as an escape.
 *
 * @param cp  The code point.
 * @return true for a character that is not printable.
 */

static bool repr_escapes(uint32_t cp)
{
	size_t lo = 0, hi = sizeof(repr_escaped) / sizeof(repr_escaped[0]);

	while (lo < hi) {
		size_t mid = (lo + hi) / 2;

		if (cp < repr_escaped[mid][0])
			hi = mid;
		else if (cp > repr_escaped[mid][1])
			lo = mid + 1;
		else
			return true;
	}

	return false;
}

/**
 * @brief Writes a string as a quoted literal.
 *
 * The quotes are single, or double when the string holds a single quote and
 * no double one. The quote, the backslash, non-printable characters and
 * invalid bytes are escaped.
 *
 * @param s  String to quote.
 * @return The literal, quotes included.
 */

char *sp_repr(const char *s)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p;
	char quote;

	s = nn(s);
	quote = strchr(s, '\'') && !strchr(s, '"') ? '"' : '\'';
	sp_buf_addc(buf, quote);

	for (p = s; *p;) {
		const char *before = p;
		uint32_t cp = sp_utf8_next(&p);

		if (cp == (uint32_t)quote || cp == '\\') {
			sp_buf_addc(buf, '\\');
			sp_buf_addc(buf, (char)cp);
		} else if (cp == '\n') {
			sp_buf_add(buf, "\\n");
		} else if (cp == '\r') {
			sp_buf_add(buf, "\\r");
		} else if (cp == '\t') {
			sp_buf_add(buf, "\\t");
		} else if (repr_escapes(cp)) {
			if (cp < 0x100)
				sp_buf_addf(buf, "\\x%02x", cp);
			else if (cp < 0x10000)
				sp_buf_addf(buf, "\\u%04x", cp);
			else
				sp_buf_addf(buf, "\\U%08x", cp);
		} else {
			sp_buf_addn(buf, before, (size_t)(p - before));
		}
	}

	sp_buf_addc(buf, quote);

	return sp_buf_str(buf);
}

/**
 * @brief Prepares the text of a number for strtoll() and strtod().
 *
 * @param s  Text of the number.
 * @return The text without the whitespace around it and without the single
 *         underscores between digits; NULL when an underscore is anywhere else.
 */

static char *numeric_literal(const char *s)
{
	char *text = sp_strip(s);
	struct sp_buf *buf = sp_buf_new();
	size_t i, len = strlen(text);

	for (i = 0; i < len; i++) {
		if (text[i] == '_') {
			if (i == 0 || i + 1 == len || !isdigit((unsigned char)text[i - 1]) ||
			    !isdigit((unsigned char)text[i + 1]))
				return NULL;

			continue;
		}

		sp_buf_addc(buf, text[i]);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Reads a decimal integer without recording an error.
 *
 * Whitespace around the number, a sign and single underscores between digits
 * are accepted.
 *
 * @param s    Text to read.
 * @param out  Receives the value; may be NULL.
 * @return false when s is not an integer or does not fit in 64 bits.
 */

bool sp_parse_int(const char *s, int64_t *out)
{
	char *text = numeric_literal(s), *end;
	const char *digits;
	long long value;

	if (!text || !text[0])
		return false;

	digits = text[0] == '+' || text[0] == '-' ? text + 1 : text;

	if (!digits[0] || strspn(digits, "0123456789") != strlen(digits))
		return false;

	errno = 0;
	value = strtoll(text, &end, 10);

	if (errno || *end)
		return false;

	if (out)
		*out = value;

	return true;
}

/**
 * @brief Reads a decimal floating-point number without recording an error.
 *
 * Whitespace around the number, a sign, single underscores between digits,
 * "nan", "inf" and "infinity" in any case are accepted; hexadecimal is not.
 *
 * @param s    Text to read.
 * @param out  Receives the value; may be NULL.
 * @return false when s is not a number.
 */

bool sp_parse_float(const char *s, double *out)
{
	char *text = numeric_literal(s), *end, *low;
	const char *body;
	double value;

	if (!text || !text[0])
		return false;

	low = sp_lower(text);
	body = low[0] == '+' || low[0] == '-' ? low + 1 : low;

	if (sp_streq(body, "nan") || sp_streq(body, "inf") || sp_streq(body, "infinity")) {
		value = body[0] == 'n' ? NAN : INFINITY;

		if (low[0] == '-')
			value = -value;
	} else {
		/* strtod() also takes hex floats and "nan(...)", which are not accepted here. */

		if (strspn(body, "0123456789.e+-") != strlen(body) || !strpbrk(body, "0123456789"))
			return false;

		value = strtod(text, &end);

		if (*end)
			return false;
	}

	if (out)
		*out = value;

	return true;
}

/**
 * @brief Reads a decimal integer, as sp_parse_int().
 *
 * @param s  Text to read.
 * @return The value; 0 with a pending error on failure, to tell apart with
 *         sp_err().
 * @exception ValueError "invalid literal for int() with base 10: 's'".
 */

int64_t sp_to_int(const char *s)
{
	int64_t value = 0;

	if (!sp_parse_int(s, &value))
		sp_raise(&ValueError, "invalid literal for int() with base 10: %s", sp_repr(s));

	return value;
}

/**
 * @brief Reads a decimal floating-point number, as sp_parse_float().
 *
 * @param s  Text to read.
 * @return The value; 0 with a pending error on failure, to tell apart with
 *         sp_err().
 * @exception ValueError "could not convert string to float: 's'".
 */

double sp_to_float(const char *s)
{
	double value = 0;

	if (!sp_parse_float(s, &value))
		sp_raise(&ValueError, "could not convert string to float: %s", sp_repr(s));

	return value;
}

/**
 * @brief Writes an integer in decimal.
 *
 * @param value  Number to write.
 * @return The text.
 */

char *sp_int_str(int64_t value)
{
	return sp_fmt("%lld", (long long)value);
}

/**
 * @brief Writes a float as the shortest decimal text that reads back to the same value.
 *
 * The text always shows that the number is a float: "1.0", "1e+16". The
 * exponent form is used below 1e-4 and from 1e16 on; the other values are
 * "nan", "inf" and "-inf".
 *
 * @param value  Number to write.
 * @return The text.
 */

char *sp_float_repr(double value)
{
	char digits[32], sci[40];
	struct sp_buf *buf;
	int precision, exp10, ndigits, i;
	char *mantissa_end;

	if (isnan(value))
		return sp_strdup("nan");

	if (isinf(value))
		return sp_strdup(value < 0 ? "-inf" : "inf");

	if (value == 0)
		return sp_strdup(signbit(value) ? "-0.0" : "0.0");

	for (precision = 1; precision <= 17; precision++) {
		snprintf(sci, sizeof(sci), "%.*e", precision - 1, value);

		if (strtod(sci, NULL) == value)
			break;
	}

	/* sci is "[-]d[.ddd]e[+-]XX": collect the digits and the exponent. */

	mantissa_end = strchr(sci, 'e');
	exp10 = atoi(mantissa_end + 1);
	ndigits = 0;

	for (i = 0; sci + i < mantissa_end; i++)
		if (isdigit((unsigned char)sci[i]))
			digits[ndigits++] = sci[i];

	while (ndigits > 1 && digits[ndigits - 1] == '0')
		ndigits--;

	digits[ndigits] = '\0';
	buf = sp_buf_new();

	if (value < 0)
		sp_buf_addc(buf, '-');

	if (exp10 < -4 || exp10 >= 16) {
		sp_buf_addc(buf, digits[0]);

		if (ndigits > 1) {
			sp_buf_addc(buf, '.');
			sp_buf_add(buf, digits + 1);
		}

		sp_buf_addf(buf, "e%c%02d", exp10 < 0 ? '-' : '+', abs(exp10));
	} else if (exp10 < 0) {
		sp_buf_add(buf, "0.");

		for (i = 0; i < -exp10 - 1; i++)
			sp_buf_addc(buf, '0');

		sp_buf_add(buf, digits);
	} else {
		for (i = 0; i <= exp10; i++)
			sp_buf_addc(buf, i < ndigits ? digits[i] : '0');

		sp_buf_addc(buf, '.');
		sp_buf_add(buf, ndigits > exp10 + 1 ? digits + exp10 + 1 : "0");
	}

	return sp_buf_str(buf);
}

/**
 * @brief Writes an integer with a comma between groups of three digits.
 *
 * @param value  Number to write.
 * @return The text, as "1,234,567".
 */

char *sp_thousands(int64_t value)
{
	char *digits = sp_fmt("%llu", (unsigned long long)(value < 0 ? -(uint64_t)value : (uint64_t)value));
	struct sp_buf *buf = sp_buf_new();
	size_t len = strlen(digits), i;

	if (value < 0)
		sp_buf_addc(buf, '-');

	for (i = 0; i < len; i++) {
		if (i && (len - i) % 3 == 0)
			sp_buf_addc(buf, ',');

		sp_buf_addc(buf, digits[i]);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Creates an empty string buffer.
 *
 * @return The buffer.
 */

struct sp_buf *sp_buf_new(void)
{
	struct sp_buf *buf = SP_NEW(struct sp_buf);

	buf->cap = 64;
	buf->data = static_cast<char*>(sp_alloc_atomic(buf->cap));

	return buf;
}

/**
 * @brief Grows a buffer so that an addition fits.
 *
 * @param buf    Buffer to grow.
 * @param extra  Number of bytes about to be added, terminator excluded.
 */

static void buf_reserve(struct sp_buf *buf, size_t extra)
{
	size_t need = buf->len + extra + 1;

	if (need <= buf->cap)
		return;

	while (buf->cap < need)
		buf->cap *= 2;

	buf->data = static_cast<char*>(sp_realloc(buf->data, buf->cap));
}

/**
 * @brief Appends bytes to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param s    Bytes to append.
 * @param n    Number of bytes.
 */

void sp_buf_addn(struct sp_buf *buf, const char *s, size_t n)
{
	if (!n)
		return;

	buf_reserve(buf, n);
	memcpy(buf->data + buf->len, s, n);
	buf->len += n;
	buf->data[buf->len] = '\0';
}

/**
 * @brief Appends a string to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param s    String to append; NULL appends nothing.
 */

void sp_buf_add(struct sp_buf *buf, const char *s)
{
	if (s)
		sp_buf_addn(buf, s, strlen(s));
}

/**
 * @brief Appends one byte to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param c    Byte to append.
 */

void sp_buf_addc(struct sp_buf *buf, char c)
{
	sp_buf_addn(buf, &c, 1);
}

/**
 * @brief Appends one code point to a buffer, encoded in UTF-8.
 *
 * @param buf  Buffer to extend.
 * @param cp   Code point to append.
 */

void sp_buf_addcp(struct sp_buf *buf, uint32_t cp)
{
	char enc[4];

	sp_buf_addn(buf, enc, sp_utf8_encode(cp, enc));
}

/**
 * @brief Appends formatted text to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param fmt  printf format.
 * @param ...  Arguments of the format.
 */

void sp_buf_addf(struct sp_buf *buf, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	sp_buf_add(buf, sp_vfmt(fmt, ap));
	va_end(ap);
}

/**
 * @brief Gives the string a buffer has accumulated.
 *
 * @param buf  Buffer to read.
 * @return The buffer's own storage, not a copy: it stays valid until the next
 *         addition.
 */

char *sp_buf_str(struct sp_buf *buf)
{
	buf->data[buf->len] = '\0';

	return buf->data;
}

/**
 * @brief Creates an empty list of strings.
 *
 * @return The list.
 */

struct sp_strv *sp_strv_new(void)
{
	return SP_NEW(struct sp_strv);
}

/**
 * @brief Creates a list from its arguments.
 *
 * @param first  First string.
 * @param ...    The other strings, then the NULL that ends them.
 * @return The list.
 */

struct sp_strv *sp_strv_of(const char *first, ...)
{
	struct sp_strv *v = sp_strv_new();
	const char *item;
	va_list ap;

	va_start(ap, first);

	for (item = first; item; item = va_arg(ap, const char *))
		sp_strv_push(v, item);

	va_end(ap);

	return v;
}

/**
 * @brief Copies the arguments of a main() into a list.
 *
 * @param argc  Number of arguments.
 * @param argv  The arguments.
 * @return The list.
 */

struct sp_strv *sp_strv_from_argv(int argc, char **argv)
{
	struct sp_strv *v = sp_strv_new();
	int i;

	for (i = 0; i < argc; i++)
		sp_strv_push(v, sp_strdup(argv[i]));

	return v;
}

/**
 * @brief Copies a list into a NULL-terminated array, for execv().
 *
 * @param v  List to copy; may be NULL.
 * @return The array.
 */

char **sp_strv_to_argv(const struct sp_strv *v)
{
	char **argv = SP_NEW_N(char *, (v ? v->len : 0) + 1);
	size_t i;

	for (i = 0; v && i < v->len; i++)
		argv[i] = sp_strdup(v->items[i]);

	return argv;
}

/**
 * @brief Appends a string to a list.
 *
 * @param v  List to extend.
 * @param s  String to append; the pointer is stored, not a copy.
 */

void sp_strv_push(struct sp_strv *v, const char *s)
{
	if (v->len == v->cap) {
		v->cap = v->cap ? v->cap * 2 : 8;
		v->items = static_cast<const char**>(sp_realloc(v->items, v->cap * sizeof(*v->items)));
	}

	v->items[v->len++] = s;
}

/**
 * @brief Appends every string of another list.
 *
 * @param v      List to extend.
 * @param other  Strings to append; may be NULL, may be v itself.
 */

void sp_strv_extend(struct sp_strv *v, const struct sp_strv *other)
{
	size_t i, n = other ? other->len : 0;

	/* n is read first so that extending a vector with itself terminates. */

	for (i = 0; i < n; i++)
		sp_strv_push(v, other->items[i]);
}

/**
 * @brief Resolves an index that may count from the end.
 *
 * @param len    Length of the sequence.
 * @param index  In: the index. Out: the position from the beginning.
 * @return false when the index is out of range.
 */

static bool norm_index(size_t len, int64_t *index)
{
	if (*index < 0)
		*index += (int64_t)len;

	return *index >= 0 && *index < (int64_t)len;
}

/**
 * @brief Inserts a string before a position.
 *
 * @param v      List to change.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param s      String to insert.
 */

void sp_strv_insert(struct sp_strv *v, int64_t index, const char *s)
{
	int64_t end = index;

	sp_slice_bounds(v->len, &index, &end);
	sp_strv_push(v, NULL);
	memmove(v->items + index + 1, v->items + index, (v->len - 1 - (size_t)index) * sizeof(*v->items));
	v->items[index] = s;
}

/**
 * @brief Removes the string at a position and returns it.
 *
 * @param v      List to change.
 * @param index  Position; negative counts from the end.
 * @return The string; NULL with a pending error on failure.
 * @exception IndexError when index is out of range.
 */

const char *sp_strv_pop(struct sp_strv *v, int64_t index)
{
	const char *item;

	if (!norm_index(v->len, &index))
		return static_cast<const char*>(sp_raise(&IndexError, "pop index out of range"));

	item = v->items[index];
	memmove(v->items + index, v->items + index + 1, (v->len - 1 - (size_t)index) * sizeof(*v->items));
	v->len--;

	return item;
}

/**
 * @brief Removes the first string equal to a value.
 *
 * @param v  List to change.
 * @param s  Value to remove.
 * @return false when the list did not hold it.
 */

bool sp_strv_remove(struct sp_strv *v, const char *s)
{
	ssize_t index = sp_strv_index(v, s);

	if (index < 0)
		return false;

	sp_strv_pop(v, index);

	return true;
}

/**
 * @brief Empties a list.
 *
 * @param v  List to empty.
 */

void sp_strv_clear(struct sp_strv *v)
{
	v->len = 0;
}

/**
 * @brief Reads the string at a position.
 *
 * @param v      List to read; may be NULL.
 * @param index  Position; negative counts from the end.
 * @return The string; NULL when index is out of range.
 */

const char *sp_strv_at(const struct sp_strv *v, int64_t index)
{
	if (!v || !norm_index(v->len, &index))
		return NULL;

	return v->items[index];
}

/**
 * @brief Finds a string in a list.
 *
 * @param v  List to search; may be NULL.
 * @param s  Value to look for.
 * @return Position of the first item equal to s; -1 when there is none.
 */

ssize_t sp_strv_index(const struct sp_strv *v, const char *s)
{
	size_t i;

	for (i = 0; v && i < v->len; i++)
		if (sp_streq(v->items[i], s))
			return (ssize_t)i;

	return -1;
}

/**
 * @brief Tells whether a list holds a string.
 *
 * @param v  List to search; may be NULL.
 * @param s  Value to look for.
 * @return true when one item equals s.
 */

bool sp_strv_contains(const struct sp_strv *v, const char *s)
{
	return sp_strv_index(v, s) >= 0;
}

/**
 * @brief Tells whether two lists hold the same strings in the same order.
 *
 * @param a  First list; NULL is an empty list.
 * @param b  Second list; NULL is an empty list.
 * @return true when they are equal.
 */

bool sp_strv_eq(const struct sp_strv *a, const struct sp_strv *b)
{
	size_t la = a ? a->len : 0, lb = b ? b->len : 0, i;

	if (la != lb)
		return false;

	for (i = 0; i < la; i++)
		if (!sp_streq(a->items[i], b->items[i]))
			return false;

	return true;
}

/**
 * @brief Copies the items [start, end) of a list.
 *
 * @param v      List to slice; may be NULL.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

struct sp_strv *sp_strv_slice(const struct sp_strv *v, int64_t start, int64_t end)
{
	struct sp_strv *out = sp_strv_new();
	int64_t i;

	if (!v)
		return out;

	sp_slice_bounds(v->len, &start, &end);

	for (i = start; i < end; i++)
		sp_strv_push(out, v->items[i]);

	return out;
}

/**
 * @brief Copies a list; the strings themselves are shared.
 *
 * @param v  List to copy; may be NULL.
 * @return The copy.
 */

struct sp_strv *sp_strv_copy(const struct sp_strv *v)
{
	return sp_strv_slice(v, 0, SP_END);
}

/**
 * @brief Copies a list in reverse order.
 *
 * @param v  List to copy; may be NULL.
 * @return The reversed copy.
 */

struct sp_strv *sp_strv_reversed(const struct sp_strv *v)
{
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = v ? v->len : 0; i > 0; i--)
		sp_strv_push(out, v->items[i - 1]);

	return out;
}

/**
 * @brief Orders two strings byte by byte, for sp_vec_sort().
 *
 * @param a    First string.
 * @param b    Second string.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a sorts before, with or after b.
 */

static int cmp_str(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(nn(static_cast<const char*>(a)), nn(static_cast<const char*>(b)));
}

/**
 * @brief Sorts a list in place, in code-point order.
 *
 * @param v  List to sort.
 */

void sp_strv_sort(struct sp_strv *v)
{
	struct sp_vec view = { (void **)v->items, v->len, v->cap };

	sp_vec_sort(&view, cmp_str, NULL);
}

/**
 * @brief Copies a list and sorts the copy in code-point order.
 *
 * @param v  List to copy; may be NULL.
 * @return The sorted copy.
 */

struct sp_strv *sp_strv_sorted(const struct sp_strv *v)
{
	struct sp_strv *out = sp_strv_copy(v);

	sp_strv_sort(out);

	return out;
}

/**
 * @brief Drops the repeated strings of a list.
 *
 * @param v  List to filter; may be NULL.
 * @return The first occurrence of each string, in the order of the list.
 */

struct sp_strv *sp_strv_unique(const struct sp_strv *v)
{
	struct sp_set *seen = sp_set_new();
	size_t i;

	for (i = 0; v && i < v->len; i++)
		sp_set_add(seen, v->items[i]);

	return sp_set_items(seen);
}
