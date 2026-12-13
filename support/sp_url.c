/* SPDX-License-Identifier: Apache-2.0 */
/*
 * URLs: splitting into components and back, resolving a relative reference,
 * percent-encoding and query strings.
 */

#include "sp_url.h"

#include "sp_coll.h"
#include "sp_net.h"

static const char *const uses_relative[] = {
	"", "ftp", "http", "gopher", "nntp", "imap", "wais", "file", "https", "shttp", "mms",
	"prospero", "rtsp", "rtsps", "rtspu", "sftp", "svn", "svn+ssh", "ws", "wss",
};

static const char *const uses_netloc[] = {
	"", "ftp", "http", "gopher", "nntp", "telnet", "imap", "wais", "file", "mms", "https",
	"shttp", "snews", "prospero", "rtsp", "rtsps", "rtspu", "rsync", "svn", "svn+ssh",
	"sftp", "nfs", "git", "git+ssh", "ws", "wss", "itms-services",
};

static const char *const uses_params[] = {
	"", "ftp", "hdl", "prospero", "http", "imap", "https", "shttp", "rtsp", "rtsps",
	"rtspu", "sip", "sips", "mms", "sftp", "tel",
};

/* The code points whose compatibility normalisation holds one of "/?#@:". */

static const uint32_t delimiter_lookalikes[] = {
	0x2047, 0x2048, 0x2049, 0x2100, 0x2101, 0x2105, 0x2106, 0x2A74, 0xFE13, 0xFE16,
	0xFE55, 0xFE56, 0xFE5F, 0xFE6B, 0xFF03, 0xFF0F, 0xFF1A, 0xFF1F, 0xFF20,
};

/**
 * @brief Tells whether a scheme belongs to one of the scheme classes.
 *
 * @param list  One of the uses_ tables.
 * @param len   Its length.
 * @param s     Scheme, lower case.
 * @return True when s is listed.
 */

static bool listed(const char *const *list, size_t len, const char *s)
{
	size_t i;

	for (i = 0; i < len; i++)
		if (!strcmp(list[i], s))
			return true;

	return false;
}

/**
 * @brief Tells whether a byte may appear in a scheme name.
 *
 * @param c  Byte.
 * @return True for an ASCII letter, a digit, '+', '-' or '.'.
 */

static bool scheme_char(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '+' || c == '-' || c == '.';
}

/**
 * @brief Tells whether a byte is a hexadecimal digit, and gives its value.
 *
 * @param c  Byte.
 * @return 0 to 15; -1 when c is not a hexadecimal digit.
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
 * @brief Drops what a URL must not hold before it is split.
 *
 * @param s      Text; NULL reads as "".
 * @param right  True strips trailing control characters and spaces too.
 * @return The text without leading controls and spaces, and without any tab
 *         or line end.
 */

static char *cleaned(const char *s, bool right)
{
	size_t len, i, n = 0;
	char *out;

	if (!s)
		s = "";

	while (*s && (unsigned char)*s <= 0x20)
		s++;

	len = strlen(s);

	while (right && len && (unsigned char)s[len - 1] <= 0x20)
		len--;

	out = sp_alloc_atomic(len + 1);

	for (i = 0; i < len; i++)
		if (s[i] != '\t' && s[i] != '\r' && s[i] != '\n')
			out[n++] = s[i];

	out[n] = '\0';

	return out;
}

/**
 * @brief Splits the host part of a netloc from its port.
 *
 * @param netloc    user:password@host:port.
 * @param hostname  Receives the host, without brackets; never NULL.
 * @param port      Receives the port text; NULL when it is absent or empty.
 */

static void hostinfo(const char *netloc, const char **hostname, const char **port)
{
	const char *at = strrchr(netloc, '@');
	const char *info = at ? at + 1 : netloc;
	const char *open = strchr(info, '[');
	const char *rest, *colon;

	if (open) {
		const char *close = strchr(open + 1, ']');

		*hostname = close ? sp_strndup(open + 1, (size_t)(close - open - 1))
				  : sp_strdup(open + 1);
		rest = close ? close + 1 : "";
		colon = strchr(rest, ':');
	} else {
		colon = strchr(info, ':');
		*hostname = colon ? sp_strndup(info, (size_t)(colon - info)) : sp_strdup(info);
	}

	*port = colon && colon[1] ? sp_strdup(colon + 1) : NULL;
}

/**
 * @brief Checks the host found between brackets.
 *
 * @param hostname  Text between '[' and ']'.
 * @return 0; -1 with a pending error.
 * @exception ValueError when it is neither an IPv6 address nor an IPvFuture
 *            literal.
 */

static int check_bracketed_host(const char *hostname)
{
	struct sp_ip *ip;
	size_t i;

	if (hostname[0] == 'v') {
		for (i = 1; hex_value((unsigned char)hostname[i]) >= 0; i++)
			;

		if (i == 1 || hostname[i] != '.' || !hostname[i + 1])
			return SP_RAISE_INT(&ValueError, "IPvFuture address is invalid");

		return 0;
	}

	ip = sp_ip_parse(hostname);

	if (!ip)
		return -1;

	if (ip->version == 4)
		return SP_RAISE_INT(&ValueError, "An IPv4 address cannot be in brackets");

	return 0;
}

/**
 * @brief Checks a netloc that holds both brackets.
 *
 * @param netloc  user:password@[host]:port.
 * @return 0; -1 with a pending error.
 * @exception ValueError when text surrounds the brackets or the host between
 *            them is not valid.
 */

static int check_bracketed_netloc(const char *netloc)
{
	const char *at = strrchr(netloc, '@');
	const char *info = at ? at + 1 : netloc;
	const char *open = strchr(info, '[');
	const char *hostname;

	if (open) {
		const char *close = strchr(open + 1, ']');

		if (open != info)
			return SP_RAISE_INT(&ValueError, "Invalid IPv6 URL");

		if (close && close[1] && close[1] != ':')
			return SP_RAISE_INT(&ValueError, "Invalid IPv6 URL");

		hostname = close ? sp_strndup(open + 1, (size_t)(close - open - 1))
				 : sp_strdup(open + 1);
	} else {
		const char *colon = strchr(info, ':');

		hostname = colon ? sp_strndup(info, (size_t)(colon - info)) : info;
	}

	return check_bracketed_host(hostname);
}

/**
 * @brief Refuses a netloc that a resolver would read with another delimiter.
 *
 * Some characters normalise to text holding '/', '?', '#', '@' or ':': a
 * host written with them names another authority once normalised.
 *
 * @param netloc  The netloc.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the netloc holds such a character.
 */

static int check_netloc(const char *netloc)
{
	const char *p = netloc;
	size_t i;

	if (sp_isascii(netloc))
		return 0;

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);

		for (i = 0; i < SP_ARRAY_LEN(delimiter_lookalikes); i++)
			if (cp == delimiter_lookalikes[i])
				return SP_RAISE_INT(&ValueError,
						    "netloc '%s' contains invalid characters "
						    "under NFKC normalization", netloc);
	}

	return 0;
}

struct sp_url *sp_url_split_ex(const char *url, const char *scheme, bool allow_fragments)
{
	struct sp_url *out = SP_NEW(struct sp_url);
	char *u = cleaned(url, false);
	char *colon, *mark;
	size_t i;

	out->scheme = cleaned(scheme, true);
	out->netloc = out->params = out->query = out->fragment = "";
	colon = strchr(u, ':');

	if (colon && colon > u && ((u[0] >= 'a' && u[0] <= 'z') || (u[0] >= 'A' && u[0] <= 'Z'))) {
		for (i = 0; u + i < colon && scheme_char((unsigned char)u[i]); i++)
			;

		if (u + i == colon) {
			out->scheme = sp_lower(sp_strndup(u, i));
			u = colon + 1;
		}
	}

	if (u[0] == '/' && u[1] == '/') {
		size_t len = strcspn(u + 2, "/?#");
		bool open, close;

		out->netloc = sp_strndup(u + 2, len);
		u += 2 + len;
		open = strchr(out->netloc, '[') != NULL;
		close = strchr(out->netloc, ']') != NULL;

		if (open != close)
			return sp_raise(&ValueError, "Invalid IPv6 URL");

		if (open && check_bracketed_netloc(out->netloc) < 0)
			return NULL;
	}

	mark = allow_fragments ? strchr(u, '#') : NULL;

	if (mark) {
		out->fragment = sp_strdup(mark + 1);
		u = sp_strndup(u, (size_t)(mark - u));
	}

	mark = strchr(u, '?');

	if (mark) {
		out->query = sp_strdup(mark + 1);
		u = sp_strndup(u, (size_t)(mark - u));
	}

	if (check_netloc(out->netloc) < 0)
		return NULL;

	out->path = sp_strdup(u);

	return out;
}

struct sp_url *sp_url_split(const char *url)
{
	return sp_url_split_ex(url, "", true);
}

struct sp_url *sp_url_parse_ex(const char *url, const char *scheme, bool allow_fragments)
{
	struct sp_url *out = sp_url_split_ex(url, scheme, allow_fragments);
	const char *semi, *slash;

	if (!out)
		return NULL;

	if (!listed(uses_params, SP_ARRAY_LEN(uses_params), out->scheme))
		return out;

	slash = strrchr(out->path, '/');
	semi = strchr(slash ? slash : out->path, ';');

	if (semi) {
		out->params = sp_strdup(semi + 1);
		out->path = sp_strndup(out->path, (size_t)(semi - out->path));
	}

	return out;
}

struct sp_url *sp_url_parse(const char *url)
{
	return sp_url_parse_ex(url, "", true);
}

char *sp_url_unsplit(const struct sp_url *url)
{
	const char *scheme = sp_or(url->scheme, ""), *netloc = sp_or(url->netloc, "");
	const char *path = sp_or(url->path, "");
	struct sp_buf *buf = sp_buf_new();

	if (*scheme) {
		sp_buf_add(buf, scheme);
		sp_buf_addc(buf, ':');
	}

	if (*netloc || (*scheme && listed(uses_netloc, SP_ARRAY_LEN(uses_netloc), scheme) &&
			!sp_startswith(path, "//"))) {
		sp_buf_add(buf, "//");
		sp_buf_add(buf, netloc);

		if (*path && path[0] != '/')
			sp_buf_addc(buf, '/');
	}

	sp_buf_add(buf, path);

	if (!sp_empty(url->query)) {
		sp_buf_addc(buf, '?');
		sp_buf_add(buf, url->query);
	}

	if (!sp_empty(url->fragment)) {
		sp_buf_addc(buf, '#');
		sp_buf_add(buf, url->fragment);
	}

	return sp_strdup(sp_buf_str(buf));
}

char *sp_url_unparse(const struct sp_url *url)
{
	struct sp_url copy = *url;

	if (!sp_empty(url->params))
		copy.path = sp_cat(sp_or(url->path, ""), ";", url->params, NULL);

	return sp_url_unsplit(&copy);
}

const char *sp_url_username(const struct sp_url *url)
{
	const char *at = strrchr(url->netloc, '@');
	const char *colon;

	if (!at)
		return NULL;

	colon = memchr(url->netloc, ':', (size_t)(at - url->netloc));

	return sp_strndup(url->netloc, (size_t)((colon ? colon : at) - url->netloc));
}

const char *sp_url_password(const struct sp_url *url)
{
	const char *at = strrchr(url->netloc, '@');
	const char *colon;

	if (!at)
		return NULL;

	colon = memchr(url->netloc, ':', (size_t)(at - url->netloc));

	return colon ? sp_strndup(colon + 1, (size_t)(at - colon - 1)) : NULL;
}

const char *sp_url_hostname(const struct sp_url *url)
{
	const char *hostname, *port, *zone;

	hostinfo(url->netloc, &hostname, &port);

	if (!*hostname)
		return NULL;

	zone = strchr(hostname, '%');

	if (!zone)
		return sp_lower(hostname);

	return sp_cat(sp_lower(sp_strndup(hostname, (size_t)(zone - hostname))), zone, NULL);
}

int sp_url_port(const struct sp_url *url)
{
	const char *hostname, *port, *p;
	int value = 0;

	hostinfo(url->netloc, &hostname, &port);

	if (!port)
		return -1;

	for (p = port; *p; p++) {
		if (*p < '0' || *p > '9')
			return SP_RAISE_INT(&ValueError,
					    "Port could not be cast to integer value as %s",
					    sp_repr(port));

		if (value <= 65535)
			value = value * 10 + (*p - '0');
	}

	if (value > 65535)
		return SP_RAISE_INT(&ValueError, "Port out of range 0-65535");

	return value;
}

char *sp_url_join_ex(const char *base, const char *url, bool allow_fragments)
{
	struct sp_url *b, *u;
	struct sp_strv *base_parts, *segments, *resolved;
	const char *last;
	size_t i;

	if (sp_empty(base))
		return sp_strdup(sp_or(url, ""));

	if (sp_empty(url))
		return sp_strdup(base);

	b = sp_url_parse_ex(base, "", allow_fragments);

	if (!b)
		return NULL;

	u = sp_url_parse_ex(url, b->scheme, allow_fragments);

	if (!u)
		return NULL;

	if (strcmp(u->scheme, b->scheme) ||
	    !listed(uses_relative, SP_ARRAY_LEN(uses_relative), u->scheme))
		return sp_strdup(url);

	if (listed(uses_netloc, SP_ARRAY_LEN(uses_netloc), u->scheme)) {
		if (*u->netloc)
			return sp_url_unparse(u);

		u->netloc = b->netloc;
	}

	if (!*u->path && !*u->params) {
		u->path = b->path;
		u->params = b->params;

		if (!*u->query)
			u->query = b->query;

		return sp_url_unparse(u);
	}

	base_parts = sp_split(b->path, "/");

	/* The last item of the base is a file, not a directory to resolve in. */

	if (base_parts->len && *base_parts->items[base_parts->len - 1])
		sp_strv_pop(base_parts, -1);

	if (u->path[0] == '/') {
		segments = sp_split(u->path, "/");
	} else {
		struct sp_strv *all = sp_strv_copy(base_parts);

		sp_strv_extend(all, sp_split(u->path, "/"));
		segments = sp_strv_new();

		/* Empty inner items would come back as doubled slashes. */

		for (i = 0; i < all->len; i++)
			if (i == 0 || i + 1 == all->len || *all->items[i])
				sp_strv_push(segments, all->items[i]);
	}

	resolved = sp_strv_new();

	for (i = 0; i < segments->len; i++) {
		const char *seg = segments->items[i];

		if (!strcmp(seg, "..")) {
			if (resolved->len)
				sp_strv_pop(resolved, -1);
		} else if (strcmp(seg, ".")) {
			sp_strv_push(resolved, seg);
		}
	}

	last = segments->items[segments->len - 1];

	if (!strcmp(last, ".") || !strcmp(last, ".."))
		sp_strv_push(resolved, "");

	u->path = sp_join("/", resolved);

	if (!*u->path)
		u->path = "/";

	return sp_url_unparse(u);
}

char *sp_url_join(const char *base, const char *url)
{
	return sp_url_join_ex(base, url, true);
}

char *sp_url_defrag(const char *url, char **fragment)
{
	struct sp_url *u;

	if (fragment)
		*fragment = sp_strdup("");

	if (!url || !strchr(url, '#'))
		return sp_strdup(sp_or(url, ""));

	u = sp_url_parse(url);

	if (!u)
		return NULL;

	if (fragment)
		*fragment = sp_strdup(u->fragment);

	u->fragment = "";

	return sp_url_unparse(u);
}

/**
 * @brief Percent-encodes bytes.
 *
 * @param data  Bytes to encode.
 * @param len   Their number.
 * @param safe  ASCII characters left as they are, besides the unreserved.
 * @param plus  True writes a space as '+'.
 * @return The encoded text.
 */

static char *quote_impl(const uint8_t *data, size_t len, const char *safe, bool plus)
{
	static const char digits[] = "0123456789ABCDEF";
	bool keep[256] = { false };
	char *out = sp_alloc_atomic(len * 3 + 1);
	size_t i, n = 0;

	for (i = 0; i < 256; i++)
		keep[i] = (i >= 'a' && i <= 'z') || (i >= 'A' && i <= 'Z') ||
			  (i >= '0' && i <= '9') || i == '_' || i == '.' || i == '-' || i == '~';

	for (; *safe; safe++)
		if ((unsigned char)*safe < 128)
			keep[(unsigned char)*safe] = true;

	for (i = 0; i < len; i++) {
		if (plus && data[i] == ' ') {
			out[n++] = '+';
		} else if (keep[data[i]]) {
			out[n++] = (char)data[i];
		} else {
			out[n++] = '%';
			out[n++] = digits[data[i] >> 4];
			out[n++] = digits[data[i] & 15];
		}
	}

	out[n] = '\0';

	return out;
}

char *sp_url_quote(const char *s, const char *safe)
{
	s = sp_or(s, "");

	return quote_impl((const uint8_t *)s, strlen(s), safe ? safe : "/", false);
}

char *sp_url_quote_plus(const char *s, const char *safe)
{
	s = sp_or(s, "");

	return quote_impl((const uint8_t *)s, strlen(s), safe ? safe : "", true);
}

char *sp_url_quote_bytes(const uint8_t *data, size_t len, const char *safe)
{
	return quote_impl(data, len, safe ? safe : "/", false);
}

struct sp_bytes sp_url_unquote_to_bytes(const char *s)
{
	struct sp_bytes out;
	uint8_t *data;
	size_t n = 0;

	s = sp_or(s, "");
	data = sp_alloc_atomic(strlen(s) + 1);

	while (*s) {
		int hi = *s == '%' ? hex_value((unsigned char)s[1]) : -1;
		int lo = hi >= 0 ? hex_value((unsigned char)s[2]) : -1;

		if (lo >= 0) {
			data[n++] = (uint8_t)(hi << 4 | lo);
			s += 3;
		} else {
			data[n++] = (uint8_t)*s++;
		}
	}

	data[n] = 0;
	out.data = data;
	out.len = n;

	return out;
}

/**
 * @brief Length of the ill-formed sequence that starts a byte string.
 *
 * A sequence cut by the end of the data, or by a byte that cannot continue
 * it, is one error as long as its bytes were a valid beginning.
 *
 * @param p    First byte, not ASCII.
 * @param len  Bytes available, at least one.
 * @param cp   Receives the code point when the sequence is well formed.
 * @return 0 when the sequence is well formed (its length is then that of
 *         *cp in UTF-8), else the number of bytes the error covers.
 */

static size_t utf8_error(const uint8_t *p, size_t len, uint32_t *cp)
{
	size_t need, i;
	uint8_t low = 0x80, high = 0xBF;

	if (p[0] < 0xC2 || p[0] > 0xF4)
		return 1;

	need = p[0] < 0xE0 ? 2 : p[0] < 0xF0 ? 3 : 4;
	*cp = p[0] & (0xFF >> (need + 1));

	/* The second byte decides overlong forms, surrogates and the upper bound. */

	if (p[0] == 0xE0)
		low = 0xA0;
	else if (p[0] == 0xED)
		high = 0x9F;
	else if (p[0] == 0xF0)
		low = 0x90;
	else if (p[0] == 0xF4)
		high = 0x8F;

	for (i = 1; i < need; i++) {
		if (i == len)
			return len;

		if (p[i] < low || p[i] > high)
			return i;

		*cp = *cp << 6 | (p[i] & 0x3F);
		low = 0x80;
		high = 0xBF;
	}

	return 0;
}

/**
 * @brief Reads bytes as UTF-8, each ill-formed sequence becoming U+FFFD.
 *
 * @param data  Bytes.
 * @param len   Their number.
 * @return The text; a NUL byte becomes U+FFFD as well.
 */

static char *decode_replace(const uint8_t *data, size_t len)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i = 0;

	while (i < len) {
		uint32_t cp = 0;
		size_t bad;

		if (data[i] && data[i] < 0x80) {
			sp_buf_addc(buf, (char)data[i++]);
			continue;
		}

		bad = data[i] ? utf8_error(data + i, len - i, &cp) : 1;

		if (bad) {
			sp_buf_addcp(buf, 0xFFFD);
			i += bad;
		} else {
			sp_buf_addcp(buf, cp);
			i += cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
		}
	}

	return sp_strdup(sp_buf_str(buf));
}

char *sp_url_unquote(const char *s)
{
	struct sp_bytes raw;

	s = sp_or(s, "");

	if (!strchr(s, '%'))
		return sp_strdup(s);

	raw = sp_url_unquote_to_bytes(s);

	return decode_replace(raw.data, raw.len);
}

char *sp_url_unquote_plus(const char *s)
{
	return sp_url_unquote(sp_replace(sp_or(s, ""), "+", " "));
}

/**
 * @brief Adds the name=value items of one query entry.
 *
 * @param parts  Items collected so far.
 * @param name   Name, not yet encoded.
 * @param value  Its value, of any kind.
 * @param doseq  True writes one item per element of a list value.
 */

static void encode_entry(struct sp_strv *parts, const char *name, const sp_val *value, bool doseq)
{
	const char *key = sp_url_quote_plus(name, NULL);
	const sp_val *item;

	if (doseq && spv_is_list(value)) {
		SPV_LIST_FOREACH(value, item)
			sp_strv_push(parts, sp_cat(key, "=",
						   sp_url_quote_plus(spv_to_str(item), NULL),
						   NULL));
	} else if (doseq && spv_is_dict(value)) {
		struct sp_strv *keys = spv_keys(value);
		size_t i;

		for (i = 0; i < keys->len; i++)
			sp_strv_push(parts, sp_cat(key, "=",
						   sp_url_quote_plus(keys->items[i], NULL), NULL));
	} else {
		sp_strv_push(parts, sp_cat(key, "=", sp_url_quote_plus(spv_to_str(value), NULL),
					   NULL));
	}
}

char *sp_url_encode(const sp_val *query, bool doseq)
{
	struct sp_strv *parts = sp_strv_new();
	const sp_val *value, *pair;
	const char *name;

	if (spv_is_dict(query)) {
		SPV_DICT_FOREACH(query, name, value)
			encode_entry(parts, name, value, doseq);
	} else if (spv_is_list(query)) {
		SPV_LIST_FOREACH(query, pair) {
			if (!spv_is_list(pair) || spv_len(pair) != 2)
				return sp_raise(&TypeError, "not a valid non-string sequence "
						"or mapping object");

			encode_entry(parts, spv_to_str(spv_at(pair, 0)), spv_at(pair, 1), doseq);
		}
	} else {
		return sp_raise(&TypeError, "not a valid non-string sequence or mapping object");
	}

	return sp_join("&", parts);
}

char *sp_url_encode_of(const char *name, ...)
{
	struct sp_strv *parts = sp_strv_new();
	va_list ap;

	va_start(ap, name);

	while (name) {
		const char *value = va_arg(ap, const char *);

		sp_strv_push(parts, sp_cat(sp_url_quote_plus(name, NULL), "=",
					   sp_url_quote_plus(sp_or(value, ""), NULL), NULL));
		name = va_arg(ap, const char *);
	}

	va_end(ap);

	return sp_join("&", parts);
}

sp_val *sp_url_parse_qsl(const char *qs, bool keep_blank_values)
{
	sp_val *out = spv_list();
	struct sp_strv *fields;
	size_t i;

	if (sp_empty(qs))
		return out;

	fields = sp_split(qs, "&");

	for (i = 0; i < fields->len; i++) {
		char *name, *value;

		if (!*fields->items[i])
			continue;

		sp_partition(fields->items[i], "=", &name, &value);

		if (*value || keep_blank_values)
			spv_append(out, spv_list_of(2, spv_str(sp_url_unquote_plus(name)),
						    spv_str(sp_url_unquote_plus(value))));
	}

	return out;
}

sp_val *sp_url_parse_qs(const char *qs, bool keep_blank_values)
{
	sp_val *pairs = sp_url_parse_qsl(qs, keep_blank_values);
	sp_val *out = spv_dict();
	sp_val *pair;

	SPV_LIST_FOREACH(pairs, pair) {
		const char *name = spv_as_str(spv_at(pair, 0));
		sp_val *values = spv_get(out, name);

		if (!values) {
			values = spv_list();
			spv_set(out, name, values);
		}

		spv_append(values, spv_at(pair, 1));
	}

	return out;
}
