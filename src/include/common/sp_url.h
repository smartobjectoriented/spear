/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * URLs: splitting into components and back, resolving a relative reference,
 * percent-encoding and query strings.
 *
 * The splitting is the lenient one of RFC 3986 with the WHATWG clean-up: no
 * component is validated beyond the brackets of an IPv6 host, and percent
 * escapes are left as they are. Every result is a fresh collected string.
 */

#ifndef SP_URL_H
#define SP_URL_H

#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

class Url;

/**
 * @brief The components of a URL: scheme://netloc/path;params?query#fragment.
 *
 * No field is ever NULL: an absent component is "".
 */

class Url {
public:
	const char *scheme;   /**< Lower-cased. */
	const char *netloc;   /**< user:password@host:port, as written. */
	const char *path;
	const char *params;   /**< Always "" from Url::split(). */
	const char *query;    /**< Without the '?'. */
	const char *fragment; /**< Without the '#'. */

	/**
	 * @brief Splits a URL into five components; the parameters stay in the path.
	 *
	 * Leading control characters and spaces are dropped, tabs and line ends are
	 * removed anywhere.
	 *
	 * @param url  The URL; NULL reads as "".
	 * @return The components; NULL with a pending error.
	 * @exception ValueError when the brackets of the host are unbalanced or do
	 *            not hold an IPv6 address, or when the host normalises to text
	 *            holding a delimiter.
	 */

	static Url *split(const char *url);

	/**
	 * @brief Url::split() with its two options.
	 *
	 * @param url              The URL.
	 * @param scheme           Scheme given to a URL that has none; NULL for "".
	 * @param allow_fragments  False leaves a '#' and what follows where it is.
	 * @return The components; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static Url *split_ex(const char *url, const char *scheme, bool allow_fragments);

	/**
	 * @brief Splits a URL into six components: the ";params" of the last path
	 *        segment are separated, for the schemes that have them.
	 *
	 * @param url  The URL; NULL reads as "".
	 * @return The components; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static Url *parse(const char *url);

	/**
	 * @brief Url::parse() with its two options.
	 *
	 * @param url              The URL.
	 * @param scheme           Scheme given to a URL that has none; NULL for "".
	 * @param allow_fragments  False leaves a '#' and what follows where it is.
	 * @return The components; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static Url *parse_ex(const char *url, const char *scheme, bool allow_fragments);

	/**
	 * @brief Puts five components back together; params is ignored.
	 *
	 * An empty query or fragment loses its delimiter, so the result may differ
	 * from the text that was split.
	 *
	 * @return The URL.
	 */

	char *unsplit() const;

	/**
	 * @brief Puts six components back together.
	 *
	 * @return The URL.
	 */

	char *unparse() const;

	/**
	 * @brief The user name of the netloc.
	 *
	 * @return The text before ':' in the userinfo; NULL when there is no '@'.
	 */

	const char *username() const;

	/**
	 * @brief The password of the netloc.
	 *
	 * @return The text after the first ':' of the userinfo; NULL without one.
	 */

	const char *password() const;

	/**
	 * @brief The host of the netloc, lower-cased, without brackets or port.
	 *
	 * The zone of a scoped IPv6 address keeps its case.
	 *
	 * @return The host; NULL when it is empty.
	 */

	const char *hostname() const;

	/**
	 * @brief The port of the netloc.
	 *
	 * @return The port; -1 when there is none, and -1 with a pending error when
	 *         it is not a number (test sp_err()).
	 * @exception ValueError when the port is not decimal or is above 65535.
	 */

	int port() const;

	/**
	 * @brief Resolves a reference against a base URL, as a browser does a link.
	 *
	 * @param base  Absolute URL the reference was found in.
	 * @param url   Reference: absolute, or relative to base.
	 * @return The absolute URL; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static char *join(const char *base, const char *url);

	/**
	 * @brief Url::join() that can leave fragments unparsed.
	 *
	 * @param base             Absolute URL.
	 * @param url              Reference.
	 * @param allow_fragments  False leaves a '#' and what follows where it is.
	 * @return The absolute URL; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static char *join_ex(const char *base, const char *url, bool allow_fragments);

	/**
	 * @brief Removes the fragment of a URL.
	 *
	 * @param url       The URL.
	 * @param fragment  Receives the fragment, "" when there is none; may be NULL.
	 * @return The URL without its fragment; NULL with a pending error.
	 * @exception ValueError as Url::split().
	 */

	static char *defrag(const char *url, char **fragment);

	/**
	 * @brief Percent-encodes a string for one component of a URL.
	 *
	 * Letters, digits and "_.-~" are never encoded; everything else is, as the
	 * %XX of its UTF-8 bytes, unless listed in safe.
	 *
	 * @param s     Text to encode.
	 * @param safe  ASCII characters left as they are; NULL for "/".
	 * @return The encoded text.
	 */

	static char *quote(const char *s, const char *safe);

	/**
	 * @brief Url::quote() for form values: a space becomes '+'.
	 *
	 * @param s     Text to encode.
	 * @param safe  ASCII characters left as they are; NULL for none.
	 * @return The encoded text.
	 */

	static char *quote_plus(const char *s, const char *safe);

	/**
	 * @brief Url::quote() of arbitrary bytes.
	 *
	 * @param data  Bytes to encode.
	 * @param len   Their number.
	 * @param safe  ASCII characters left as they are; NULL for "/".
	 * @return The encoded text, always ASCII.
	 */

	static char *quote_bytes(const uint8_t *data, size_t len, const char *safe);

	/**
	 * @brief Replaces %XX escapes by the characters they encode.
	 *
	 * The decoded bytes are read as UTF-8; a sequence that is not becomes
	 * U+FFFD, and so does an encoded NUL. A '%' not followed by two hexadecimal
	 * digits is kept.
	 *
	 * @param s  Encoded text.
	 * @return The decoded text.
	 */

	static char *unquote(const char *s);

	/**
	 * @brief Url::unquote() for form values: '+' is a space.
	 *
	 * @param s  Encoded text.
	 * @return The decoded text.
	 */

	static char *unquote_plus(const char *s);

	/**
	 * @brief Replaces %XX escapes by the bytes they encode, whatever they are.
	 *
	 * @param s  Encoded text.
	 * @return The bytes; data is NUL-terminated past len.
	 */

	static struct sp_bytes unquote_to_bytes(const char *s);

	/**
	 * @brief Builds a query string from names and values.
	 *
	 * Names and values are converted to text as str() does, then encoded with
	 * Url::quote_plus().
	 *
	 * @param query  A dict, or a list of [name, value] pairs.
	 * @param doseq  True writes one name=item per item of a value that is a
	 *               list; false encodes the text of the whole list.
	 * @return "a=1&b=2"; NULL with a pending error.
	 * @exception TypeError when query is neither a dict nor a list of pairs.
	 */

	static char *encode(const sp_val *query, bool doseq);

	/**
	 * @brief Url::encode() of string pairs given as arguments.
	 *
	 * @param name  First name, then its value, then further name, value pairs
	 *              and a NULL.
	 * @return "a=1&b=2".
	 */

	static char *encode_of(const char *name, ...) __attribute__((sentinel));

	/**
	 * @brief Parses a query string into its name, value pairs, in order.
	 *
	 * @param qs                 "a=1&b=2", without the '?'.
	 * @param keep_blank_values  True keeps the pairs whose value is empty.
	 * @return A list of [name, value] lists, both decoded.
	 */

	static sp_val *parse_qsl(const char *qs, bool keep_blank_values);

	/**
	 * @brief Parses a query string into a dict of the values of each name.
	 *
	 * @param qs                 "a=1&b=2", without the '?'.
	 * @param keep_blank_values  True keeps the pairs whose value is empty.
	 * @return A dict from name to the list of its values, in order of first
	 *         appearance.
	 */

	static sp_val *parse_qs(const char *qs, bool keep_blank_values);
};

#endif
