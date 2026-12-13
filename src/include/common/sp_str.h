/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Strings: searching, splitting, case mapping, slicing and number formatting
 * on NUL-terminated UTF-8.
 *
 * Every function returns a fresh collected string and never modifies its
 * arguments. Offsets and lengths are bytes unless the name says cp (code
 * points): use the cp variants to measure or slice text that may not be
 * ASCII. A NULL string argument reads as "" unless stated otherwise.
 */

#ifndef SP_STR_H
#define SP_STR_H

#include <common/sp_core.h>

/**
 * @brief As a slice bound: up to the end of the sequence.
 */

#define SP_END INT64_MAX

/**
 * @brief A growable list of strings.
 */

struct sp_strv {
	const char **items; /**< items[0..len) may be read directly. */
	size_t len;         /**< Number of strings. */
	size_t cap;         /**< Allocated slots. */
};

/**
 * @brief A run of bytes that may hold NUL.
 */

struct sp_bytes {
	const uint8_t *data; /**< The bytes. */
	size_t len;          /**< Number of bytes. */
};

/**
 * @brief A string being built by successive additions.
 */

struct sp_buf {
	char *data; /**< NUL-terminated after every addition. */
	size_t len; /**< Bytes used, terminator excluded. */
	size_t cap; /**< Bytes allocated. */
};

/**
 * @brief Copies a string.
 *
 * @param s  String to copy.
 * @return The copy.
 */

char *sp_strdup(const char *s);

/**
 * @brief Copies the first bytes of a string.
 *
 * @param s  At least n readable bytes; may be NULL when n is 0.
 * @param n  Number of bytes to copy.
 * @return The copy, NUL-terminated.
 */

char *sp_strndup(const char *s, size_t n);

/**
 * @brief Formats into a fresh string.
 *
 * @param fmt  printf format.
 * @param ...  Arguments of the format.
 * @return The formatted text.
 */

char *sp_fmt(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Formats into a fresh string from an argument list.
 *
 * @param fmt  printf format.
 * @param ap   Arguments of the format.
 * @return The formatted text.
 */

char *sp_vfmt(const char *fmt, va_list ap);

/**
 * @brief Concatenates its arguments.
 *
 * @param first  First string.
 * @param ...    The other strings, then the NULL that ends them.
 * @return The concatenation.
 */

char *sp_cat(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Tells whether two strings are equal.
 *
 * @param a  First string.
 * @param b  Second string.
 * @return true when they hold the same bytes. NULL equals only NULL.
 */

bool sp_streq(const char *a, const char *b);

/**
 * @brief Tells whether a string has no content.
 *
 * @param s  String to test.
 * @return true for NULL and "".
 */

bool sp_empty(const char *s);

/**
 * @brief Substitutes a default for an empty string.
 *
 * @param s     String to use when it has content.
 * @param dflt  Used when s is NULL or "".
 * @return s or dflt itself, not a copy.
 */

const char *sp_or(const char *s, const char *dflt);

/**
 * @brief Tells whether a string begins with a prefix.
 *
 * @param s       String to test.
 * @param prefix  Expected beginning.
 * @return true when it does; always true for an empty prefix.
 */

bool sp_startswith(const char *s, const char *prefix);

/**
 * @brief Tells whether a string ends with a suffix.
 *
 * @param s       String to test.
 * @param suffix  Expected ending.
 * @return true when it does; always true for an empty suffix.
 */

bool sp_endswith(const char *s, const char *suffix);

/**
 * @brief Tells whether a string holds a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return true when sub occurs in s.
 */

bool sp_contains(const char *s, const char *sub);

/**
 * @brief Finds the first occurrence of a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return Byte offset of the match; -1 when there is none.
 */

ssize_t sp_find(const char *s, const char *sub);

/**
 * @brief Finds the first occurrence of a substring at or after an offset.
 *
 * @param s      String to search.
 * @param sub    Substring to look for.
 * @param start  Byte offset where the search begins.
 * @return Byte offset of the match from the beginning of s; -1 when there is
 *         none or start is past the end.
 */

ssize_t sp_find_from(const char *s, const char *sub, size_t start);

/**
 * @brief Finds the last occurrence of a substring.
 *
 * @param s    String to search.
 * @param sub  Substring to look for.
 * @return Byte offset of the match; -1 when there is none.
 */

ssize_t sp_rfind(const char *s, const char *sub);

/**
 * @brief Counts the occurrences of a substring that do not overlap.
 *
 * @param s    String to search.
 * @param sub  Substring to count.
 * @return The count; for an empty sub, the number of code points plus one.
 */

size_t sp_count(const char *s, const char *sub);

/**
 * @brief Converts every letter to lower case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_lower(const char *s);

/**
 * @brief Folds case for caseless comparison.
 *
 * Lower-cases, and also maps the sharp s to "ss" and the final sigma to the
 * plain one, so that two spellings of one word compare equal.
 *
 * @param s  String to fold.
 * @return The folded copy.
 */

char *sp_casefold(const char *s);

/**
 * @brief Converts every letter to upper case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_upper(const char *s);

/**
 * @brief Puts the first code point in upper case and the rest in lower case.
 *
 * @param s  String to convert.
 * @return The converted copy.
 */

char *sp_capitalize(const char *s);

/**
 * @brief Puts the first letter of every word in upper case, the others in lower case.
 *
 * @param s  String to convert; a word is a run of letters.
 * @return The converted copy.
 */

char *sp_title(const char *s);

/**
 * @brief Removes leading and trailing whitespace, as sp_cp_isspace() defines it.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_strip(const char *s);

/**
 * @brief Removes leading whitespace.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_lstrip(const char *s);

/**
 * @brief Removes trailing whitespace.
 *
 * @param s  String to trim.
 * @return The trimmed copy.
 */

char *sp_rstrip(const char *s);

/**
 * @brief Removes the leading and trailing code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_strip_chars(const char *s, const char *chars);

/**
 * @brief Removes the leading code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_lstrip_chars(const char *s, const char *chars);

/**
 * @brief Removes the trailing code points that belong to a set.
 *
 * @param s      String to trim.
 * @param chars  The code points to remove; none when NULL or "".
 * @return The trimmed copy.
 */

char *sp_rstrip_chars(const char *s, const char *chars);

/**
 * @brief Removes a prefix, once, when the string begins with it.
 *
 * @param s       String to shorten.
 * @param prefix  Beginning to remove.
 * @return The string without the prefix, or a copy of s.
 */

char *sp_removeprefix(const char *s, const char *prefix);

/**
 * @brief Removes a suffix, once, when the string ends with it.
 *
 * @param s       String to shorten.
 * @param suffix  Ending to remove.
 * @return The string without the suffix, or a copy of s.
 */

char *sp_removesuffix(const char *s, const char *suffix);

/**
 * @brief Replaces every occurrence of a substring.
 *
 * @param s     String to rewrite.
 * @param old   Substring to replace; "" matches before every code point and
 *              at the end.
 * @param new_  Replacement.
 * @return The rewritten copy.
 */

char *sp_replace(const char *s, const char *old, const char *new_);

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

char *sp_replace_n(const char *s, const char *old, const char *new_, int64_t count);

/**
 * @brief Splits a string at every separator.
 *
 * @param s    String to split.
 * @param sep  Separator; NULL splits on whitespace runs and gives no empty
 *             piece.
 * @return The pieces; NULL with a pending error on failure.
 * @exception ValueError when sep is "".
 */

struct sp_strv *sp_split(const char *s, const char *sep);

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

struct sp_strv *sp_split_n(const char *s, const char *sep, int64_t maxsplit);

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

struct sp_strv *sp_rsplit_n(const char *s, const char *sep, int64_t maxsplit);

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

struct sp_strv *sp_splitlines(const char *s, bool keepends);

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

bool sp_partition(const char *s, const char *sep, char **head, char **tail);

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

bool sp_rpartition(const char *s, const char *sep, char **head, char **tail);

/**
 * @brief Concatenates strings with a separator between them.
 *
 * @param sep    Separator.
 * @param parts  Strings to join; may be NULL.
 * @return The joined text.
 */

char *sp_join(const char *sep, const struct sp_strv *parts);

/**
 * @brief Copies the bytes [start, end) of a string.
 *
 * @param s      String to slice.
 * @param start  First byte; negative counts from the end.
 * @param end    Byte after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

char *sp_slice(const char *s, int64_t start, int64_t end);

/**
 * @brief Copies the code points [start, end) of a string.
 *
 * @param s      String to slice.
 * @param start  First code point; negative counts from the end.
 * @param end    Code point after the last; negative counts from the end,
 *               SP_END is the end. Bounds out of range are clamped.
 * @return The slice.
 */

char *sp_cpslice(const char *s, int64_t start, int64_t end);

/**
 * @brief Measures a string in code points.
 *
 * @param s  String to measure.
 * @return The number of code points; an invalid byte counts for one.
 */

size_t sp_cplen(const char *s);

/**
 * @brief Reads one code point of a string.
 *
 * @param s  String to read.
 * @param i  Index in code points; negative counts from the end.
 * @return The code point; 0 when i is out of range.
 */

uint32_t sp_cpat(const char *s, int64_t i);

/**
 * @brief Tells whether a string is made of digits only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a digit.
 */

bool sp_isdigit(const char *s);

/**
 * @brief Tells whether a string is made of letters only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a letter.
 */

bool sp_isalpha(const char *s);

/**
 * @brief Tells whether a string is made of letters and digits only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is a letter or a digit.
 */

bool sp_isalnum(const char *s);

/**
 * @brief Tells whether a string is made of whitespace only.
 *
 * @param s  String to test.
 * @return true when s is not empty and every code point is whitespace.
 */

bool sp_isspace(const char *s);

/**
 * @brief Tells whether the letters of a string are all upper case.
 *
 * @param s  String to test.
 * @return true when s has at least one cased letter and none in lower case.
 */

bool sp_isupper(const char *s);

/**
 * @brief Tells whether the letters of a string are all lower case.
 *
 * @param s  String to test.
 * @return true when s has at least one cased letter and none in upper case.
 */

bool sp_islower(const char *s);

/**
 * @brief Tells whether a string is pure ASCII.
 *
 * @param s  String to test.
 * @return true when no byte is above 0x7F; true for "".
 */

bool sp_isascii(const char *s);

/**
 * @brief Tells whether a string can be an identifier.
 *
 * @param s  String to test.
 * @return true when s is not empty, is made of letters, digits and underscores
 *         and does not begin with a digit.
 */

bool sp_isidentifier(const char *s);

/**
 * @brief Pads a string on the right.
 *
 * @param s      String to pad.
 * @param width  Width to reach, in code points.
 * @param fill   Padding character, ASCII.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_ljust(const char *s, size_t width, char fill);

/**
 * @brief Pads a string on the left.
 *
 * @param s      String to pad.
 * @param width  Width to reach, in code points.
 * @param fill   Padding character, ASCII.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_rjust(const char *s, size_t width, char fill);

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

char *sp_center(const char *s, size_t width, char fill);

/**
 * @brief Pads a number with zeros on the left, after its sign.
 *
 * @param s      Text of the number.
 * @param width  Width to reach, in code points.
 * @return The padded copy; a copy of s when it is already that wide.
 */

char *sp_zfill(const char *s, size_t width);

/**
 * @brief Concatenates copies of a string.
 *
 * @param s  String to repeat.
 * @param n  Number of copies.
 * @return The repeated text.
 */

char *sp_repeat(const char *s, size_t n);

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

char *sp_repr(const char *s);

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

bool sp_parse_int(const char *s, int64_t *out);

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

bool sp_parse_float(const char *s, double *out);

/**
 * @brief Reads a decimal integer, as sp_parse_int().
 *
 * @param s  Text to read.
 * @return The value; 0 with a pending error on failure, to tell apart with
 *         sp_err().
 * @exception ValueError "invalid literal for int() with base 10: 's'".
 */

int64_t sp_to_int(const char *s);

/**
 * @brief Reads a decimal floating-point number, as sp_parse_float().
 *
 * @param s  Text to read.
 * @return The value; 0 with a pending error on failure, to tell apart with
 *         sp_err().
 * @exception ValueError "could not convert string to float: 's'".
 */

double sp_to_float(const char *s);

/**
 * @brief Writes an integer in decimal.
 *
 * @param value  Number to write.
 * @return The text.
 */

char *sp_int_str(int64_t value);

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

char *sp_float_repr(double value);

/**
 * @brief Writes an integer with a comma between groups of three digits.
 *
 * @param value  Number to write.
 * @return The text, as "1,234,567".
 */

char *sp_thousands(int64_t value);

/**
 * @brief Decodes one code point of UTF-8 text.
 *
 * @param p  Position in a NUL-terminated string; advanced past what was read.
 * @return The code point. An invalid byte is returned as 0xDC00 + byte and
 *         consumes one byte.
 */

uint32_t sp_utf8_next(const char **p);

/**
 * @brief Encodes one code point in UTF-8.
 *
 * @param cp   Code point.
 * @param out  Receives the bytes, without a terminator.
 * @return The number of bytes written, 1 to 4.
 */

size_t sp_utf8_encode(uint32_t cp, char out[4]);

/**
 * @brief Tells whether bytes are well-formed UTF-8.
 *
 * @param data  Bytes to check; a terminator is not needed.
 * @param len   Number of bytes.
 * @return false on an invalid byte, a truncated sequence or an encoded surrogate.
 */

bool sp_utf8_valid(const char *data, size_t len);

/**
 * @brief Makes a valid UTF-8 string out of arbitrary bytes.
 *
 * @param data  Bytes to convert; a terminator is not needed.
 * @param len   Number of bytes.
 * @return The text, where U+FFFD replaces every invalid byte, encoded
 *         surrogate and NUL byte.
 */

char *sp_utf8_replace(const char *data, size_t len);

/**
 * @brief Tells whether a code point is whitespace.
 *
 * @param cp  Code point.
 * @return true for the Unicode White_Space set and for U+001C to U+001F.
 */

bool sp_cp_isspace(uint32_t cp);

/**
 * @brief Creates an empty string buffer.
 *
 * @return The buffer.
 */

struct sp_buf *sp_buf_new(void);

/**
 * @brief Appends a string to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param s    String to append; NULL appends nothing.
 */

void sp_buf_add(struct sp_buf *buf, const char *s);

/**
 * @brief Appends bytes to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param s    Bytes to append.
 * @param n    Number of bytes.
 */

void sp_buf_addn(struct sp_buf *buf, const char *s, size_t n);

/**
 * @brief Appends one byte to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param c    Byte to append.
 */

void sp_buf_addc(struct sp_buf *buf, char c);

/**
 * @brief Appends one code point to a buffer, encoded in UTF-8.
 *
 * @param buf  Buffer to extend.
 * @param cp   Code point to append.
 */

void sp_buf_addcp(struct sp_buf *buf, uint32_t cp);

/**
 * @brief Appends formatted text to a buffer.
 *
 * @param buf  Buffer to extend.
 * @param fmt  printf format.
 * @param ...  Arguments of the format.
 */

void sp_buf_addf(struct sp_buf *buf, const char *fmt, ...) SP_PRINTF(2, 3);

/**
 * @brief Gives the string a buffer has accumulated.
 *
 * @param buf  Buffer to read.
 * @return The buffer's own storage, not a copy: it stays valid until the next
 *         addition.
 */

char *sp_buf_str(struct sp_buf *buf);

/**
 * @brief Creates an empty list of strings.
 *
 * @return The list.
 */

struct sp_strv *sp_strv_new(void);

/**
 * @brief Creates a list from its arguments.
 *
 * @param first  First string.
 * @param ...    The other strings, then the NULL that ends them.
 * @return The list.
 */

struct sp_strv *sp_strv_of(const char *first, ...) __attribute__((sentinel));

/**
 * @brief Copies the arguments of a main() into a list.
 *
 * @param argc  Number of arguments.
 * @param argv  The arguments.
 * @return The list.
 */

struct sp_strv *sp_strv_from_argv(int argc, char **argv);

/**
 * @brief Copies a list into a NULL-terminated array, for execv().
 *
 * @param v  List to copy; may be NULL.
 * @return The array.
 */

char **sp_strv_to_argv(const struct sp_strv *v);

/**
 * @brief Appends a string to a list.
 *
 * @param v  List to extend.
 * @param s  String to append; the pointer is stored, not a copy.
 */

void sp_strv_push(struct sp_strv *v, const char *s);

/**
 * @brief Appends every string of another list.
 *
 * @param v      List to extend.
 * @param other  Strings to append; may be NULL, may be v itself.
 */

void sp_strv_extend(struct sp_strv *v, const struct sp_strv *other);

/**
 * @brief Inserts a string before a position.
 *
 * @param v      List to change.
 * @param index  Position; negative counts from the end, out of range is
 *               clamped to the nearest end.
 * @param s      String to insert.
 */

void sp_strv_insert(struct sp_strv *v, int64_t index, const char *s);

/**
 * @brief Removes the string at a position and returns it.
 *
 * @param v      List to change.
 * @param index  Position; negative counts from the end.
 * @return The string; NULL with a pending error on failure.
 * @exception IndexError when index is out of range.
 */

const char *sp_strv_pop(struct sp_strv *v, int64_t index);

/**
 * @brief Removes the first string equal to a value.
 *
 * @param v  List to change.
 * @param s  Value to remove.
 * @return false when the list did not hold it.
 */

bool sp_strv_remove(struct sp_strv *v, const char *s);

/**
 * @brief Empties a list.
 *
 * @param v  List to empty.
 */

void sp_strv_clear(struct sp_strv *v);

/**
 * @brief Reads the string at a position.
 *
 * @param v      List to read; may be NULL.
 * @param index  Position; negative counts from the end.
 * @return The string; NULL when index is out of range.
 */

const char *sp_strv_at(const struct sp_strv *v, int64_t index);

/**
 * @brief Tells whether a list holds a string.
 *
 * @param v  List to search; may be NULL.
 * @param s  Value to look for.
 * @return true when one item equals s.
 */

bool sp_strv_contains(const struct sp_strv *v, const char *s);

/**
 * @brief Finds a string in a list.
 *
 * @param v  List to search; may be NULL.
 * @param s  Value to look for.
 * @return Position of the first item equal to s; -1 when there is none.
 */

ssize_t sp_strv_index(const struct sp_strv *v, const char *s);

/**
 * @brief Tells whether two lists hold the same strings in the same order.
 *
 * @param a  First list; NULL is an empty list.
 * @param b  Second list; NULL is an empty list.
 * @return true when they are equal.
 */

bool sp_strv_eq(const struct sp_strv *a, const struct sp_strv *b);

/**
 * @brief Copies a list; the strings themselves are shared.
 *
 * @param v  List to copy; may be NULL.
 * @return The copy.
 */

struct sp_strv *sp_strv_copy(const struct sp_strv *v);

/**
 * @brief Copies the items [start, end) of a list.
 *
 * @param v      List to slice; may be NULL.
 * @param start  First item; negative counts from the end.
 * @param end    Item after the last; negative counts from the end, SP_END is
 *               the end. Bounds out of range are clamped.
 * @return The slice.
 */

struct sp_strv *sp_strv_slice(const struct sp_strv *v, int64_t start, int64_t end);

/**
 * @brief Copies a list in reverse order.
 *
 * @param v  List to copy; may be NULL.
 * @return The reversed copy.
 */

struct sp_strv *sp_strv_reversed(const struct sp_strv *v);

/**
 * @brief Sorts a list in place, in code-point order.
 *
 * @param v  List to sort.
 */

void sp_strv_sort(struct sp_strv *v);

/**
 * @brief Copies a list and sorts the copy in code-point order.
 *
 * @param v  List to copy; may be NULL.
 * @return The sorted copy.
 */

struct sp_strv *sp_strv_sorted(const struct sp_strv *v);

/**
 * @brief Drops the repeated strings of a list.
 *
 * @param v  List to filter; may be NULL.
 * @return The first occurrence of each string, in the order of the list.
 */

struct sp_strv *sp_strv_unique(const struct sp_strv *v);

/**
 * @brief Resolves slice bounds against the length of a sequence.
 *
 * @param len    Length of the sequence.
 * @param start  In: first position, negative from the end. Out: within [0, len].
 * @param end    In: position after the last, negative from the end. Out:
 *               within [*start, len].
 */

void sp_slice_bounds(size_t len, int64_t *start, int64_t *end);

#endif
