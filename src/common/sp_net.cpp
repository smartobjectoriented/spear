/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Sockets and IP addresses: name resolution, TCP and unix-socket connections
 * with a timeout, and the parsing and classification of IPv4 and IPv6
 * addresses against the IANA special-purpose registries.
 */

#include <common/sp_net.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

SP_EXC_DEFINE(NetResolveError, OSError);

/**
 * @brief An IPv4 block of the classification tables.
 */

struct net4 {
	uint8_t addr[4];
	int prefix;
};

/**
 * @brief An IPv6 block of the classification tables, as 16-bit groups.
 */

struct net6 {
	uint16_t groups[8];
	int prefix;
};

/**
 * @brief One colon-separated part of an IPv6 text.
 */

struct part {
	const char *text;
	size_t len;
	int value; /**< Already known (from a dotted suffix), or -1. */
};

static const struct net4 private4[] = {
	{ { 0, 0, 0, 0 }, 8 },       { { 10, 0, 0, 0 }, 8 },      { { 127, 0, 0, 0 }, 8 },
	{ { 169, 254, 0, 0 }, 16 },  { { 172, 16, 0, 0 }, 12 },   { { 192, 0, 0, 0 }, 24 },
	{ { 192, 0, 0, 170 }, 31 },  { { 192, 0, 2, 0 }, 24 },    { { 192, 168, 0, 0 }, 16 },
	{ { 198, 18, 0, 0 }, 15 },   { { 198, 51, 100, 0 }, 24 }, { { 203, 0, 113, 0 }, 24 },
	{ { 240, 0, 0, 0 }, 4 },     { { 255, 255, 255, 255 }, 32 },
};

static const struct net4 private4_exceptions[] = {
	{ { 192, 0, 0, 9 }, 32 },
	{ { 192, 0, 0, 10 }, 32 },
};

static const struct net4 shared4 = { { 100, 64, 0, 0 }, 10 };
static const struct net4 loopback4 = { { 127, 0, 0, 0 }, 8 };
static const struct net4 linklocal4 = { { 169, 254, 0, 0 }, 16 };
static const struct net4 multicast4 = { { 224, 0, 0, 0 }, 4 };
static const struct net4 reserved4 = { { 240, 0, 0, 0 }, 4 };

static const struct net6 private6[] = {
	{ { 0, 0, 0, 0, 0, 0, 0, 1 }, 128 }, { { 0 }, 128 },
	{ { 0, 0, 0, 0, 0, 0xffff }, 96 },   { { 0x64, 0xff9b, 1 }, 48 },
	{ { 0x100 }, 64 },                   { { 0x2001 }, 23 },
	{ { 0x2001, 0xdb8 }, 32 },           { { 0x2002 }, 16 },
	{ { 0xfc00 }, 7 },                   { { 0xfe80 }, 10 },
};

static const struct net6 private6_exceptions[] = {
	{ { 0x2001, 1, 0, 0, 0, 0, 0, 1 }, 128 }, { { 0x2001, 1, 0, 0, 0, 0, 0, 2 }, 128 },
	{ { 0x2001, 3 }, 32 },                    { { 0x2001, 4, 0x112 }, 48 },
	{ { 0x2001, 0x20 }, 28 },                 { { 0x2001, 0x30 }, 28 },
};

static const struct net6 reserved6[] = {
	{ { 0 }, 8 },      { { 0x100 }, 8 },  { { 0x200 }, 7 },  { { 0x400 }, 6 },
	{ { 0x800 }, 5 },  { { 0x1000 }, 4 }, { { 0x4000 }, 3 }, { { 0x6000 }, 3 },
	{ { 0x8000 }, 3 }, { { 0xa000 }, 3 }, { { 0xc000 }, 3 }, { { 0xe000 }, 4 },
	{ { 0xf000 }, 5 }, { { 0xf800 }, 6 }, { { 0xfe00 }, 9 },
};

static const struct net6 linklocal6 = { { 0xfe80 }, 10 };
static const struct net6 sitelocal6 = { { 0xfec0 }, 10 };
static const struct net6 multicast6 = { { 0xff00 }, 8 };

/**
 * @brief Compares the leading bits of two addresses.
 *
 * @param addr    Address bytes.
 * @param net     First address of the block.
 * @param prefix  Number of leading bits that must agree.
 * @return True when addr is in the block.
 */

static bool prefix_match(const uint8_t *addr, const uint8_t *net, int prefix)
{
	int bytes = prefix / 8, bits = prefix % 8;

	if (memcmp(addr, net, (size_t)bytes))
		return false;

	if (!bits)
		return true;

	return ((addr[bytes] ^ net[bytes]) & (0xff << (8 - bits)) & 0xff) == 0;
}

/**
 * @brief Tells whether an IPv4 address is in one of the listed blocks.
 *
 * @param ip    The address.
 * @param nets  Blocks.
 * @param len   Their number.
 * @return True when ip is IPv4 and in one of them.
 */

static bool in_nets4(const struct sp_ip *ip, const struct net4 *nets, size_t len)
{
	size_t i;

	if (ip->version != 4)
		return false;

	for (i = 0; i < len; i++)
		if (prefix_match(ip->addr, nets[i].addr, nets[i].prefix))
			return true;

	return false;
}

/**
 * @brief Tells whether an IPv6 address is in one of the listed blocks.
 *
 * @param ip    The address.
 * @param nets  Blocks.
 * @param len   Their number.
 * @return True when ip is IPv6 and in one of them.
 */

static bool in_nets6(const struct sp_ip *ip, const struct net6 *nets, size_t len)
{
	uint8_t net[16];
	size_t i, g;

	if (ip->version != 6)
		return false;

	for (i = 0; i < len; i++) {
		for (g = 0; g < 8; g++) {
			net[2 * g] = (uint8_t)(nets[i].groups[g] >> 8);
			net[2 * g + 1] = (uint8_t)nets[i].groups[g];
		}

		if (prefix_match(ip->addr, net, nets[i].prefix))
			return true;
	}

	return false;
}

/**
 * @brief Parses a dotted IPv4 address: four decimal octets, no leading zero.
 *
 * @param s    Text, not NUL-terminated.
 * @param len  Its length.
 * @param out  Receives the four bytes.
 * @return True when the text is an IPv4 address.
 */

static bool parse_v4(const char *s, size_t len, uint8_t out[4])
{
	size_t i = 0;
	int octet;

	for (octet = 0; octet < 4; octet++) {
		size_t start = i;
		unsigned value = 0;

		while (i < len && s[i] >= '0' && s[i] <= '9' && i - start < 4)
			value = value * 10 + (unsigned)(s[i++] - '0');

		if (i == start || i - start > 3 || value > 255)
			return false;

		if (i - start > 1 && s[start] == '0')
			return false;

		out[octet] = (uint8_t)value;

		if (octet < 3 && (i >= len || s[i++] != '.'))
			return false;
	}

	return i == len;
}

/**
 * @brief Tells whether a part of an IPv6 text is empty, as around "::".
 *
 * @param part  The part.
 * @return True when it holds no text and no value.
 */

static bool part_empty(const struct part *part)
{
	return part->value < 0 && part->len == 0;
}

/**
 * @brief Reads one group of an IPv6 text: one to four hexadecimal digits.
 *
 * @param part  The part.
 * @param out   Receives its value.
 * @return True when the part is a valid group.
 */

static bool parse_group(const struct part *part, uint16_t *out)
{
	unsigned value = 0;
	size_t i;

	if (part->value >= 0) {
		*out = (uint16_t)part->value;

		return true;
	}

	if (part->len == 0 || part->len > 4)
		return false;

	for (i = 0; i < part->len; i++) {
		char c = part->text[i];

		if (c >= '0' && c <= '9')
			value = value * 16 + (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f')
			value = value * 16 + (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			value = value * 16 + (unsigned)(c - 'A' + 10);
		else
			return false;
	}

	*out = (uint16_t)value;

	return true;
}

/**
 * @brief Parses an IPv6 address without its zone.
 *
 * @param s    Text, not NUL-terminated.
 * @param len  Its length.
 * @param out  Receives the sixteen bytes.
 * @return True when the text is an IPv6 address.
 */

static bool parse_v6(const char *s, size_t len, uint8_t out[16])
{
	struct part parts[11];
	uint16_t groups[8] = { 0 };
	size_t n = 0, i, start = 0, hi, lo, skip = 0;
	uint8_t v4[4];

	if (!len)
		return false;

	for (i = 0; i <= len; i++) {
		if (i < len && s[i] != ':')
			continue;

		if (n == 10)
			return false;

		parts[n].text = s + start;
		parts[n].len = i - start;
		parts[n++].value = -1;
		start = i + 1;
	}

	if (n < 3)
		return false;

	if (memchr(parts[n - 1].text, '.', parts[n - 1].len)) {
		if (!parse_v4(parts[n - 1].text, parts[n - 1].len, v4))
			return false;

		parts[n - 1].value = v4[0] << 8 | v4[1];
		parts[n].text = "";
		parts[n].len = 0;
		parts[n++].value = v4[2] << 8 | v4[3];
	}

	if (n > 9)
		return false;

	/* An empty part away from both ends is the "::" of a run of zeros. */

	for (i = 1; i + 1 < n; i++) {
		if (!part_empty(&parts[i]))
			continue;

		if (skip)
			return false;

		skip = i;
	}

	if (skip) {
		hi = skip;
		lo = n - skip - 1;

		if (part_empty(&parts[0]) && --hi)
			return false;

		if (part_empty(&parts[n - 1]) && --lo)
			return false;

		if (hi + lo > 7)
			return false;
	} else {
		if (n != 8)
			return false;

		hi = 8;
		lo = 0;
	}

	for (i = 0; i < hi; i++)
		if (!parse_group(&parts[i], &groups[i]))
			return false;

	for (i = 0; i < lo; i++)
		if (!parse_group(&parts[n - lo + i], &groups[8 - lo + i]))
			return false;

	for (i = 0; i < 8; i++) {
		out[2 * i] = (uint8_t)(groups[i] >> 8);
		out[2 * i + 1] = (uint8_t)groups[i];
	}

	return true;
}

/**
 * @brief Parses an address of either version into caller storage.
 *
 * @param text  Text of the address, without any "/prefix".
 * @param out   Receives the address; its zone is a fresh string.
 * @return True when the text is an address.
 */

static bool parse_ip(const char *text, struct sp_ip *out)
{
	const char *zone = strchr(text, '%');
	size_t len = zone ? (size_t)(zone - text) : strlen(text);

	memset(out, 0, sizeof(*out));

	if (parse_v4(text, strlen(text), out->addr)) {
		out->version = 4;

		return true;
	}

	if (zone && (!zone[1] || strchr(zone + 1, '%')))
		return false;

	memset(out->addr, 0, sizeof(out->addr));

	if (!parse_v6(text, len, out->addr))
		return false;

	out->version = 6;
	out->scope_id = zone ? sp_strdup(zone + 1) : NULL;

	return true;
}

/**
 * @brief Parses the text of an address, strictly.
 *
 * IPv4 is four decimal octets without leading zeros; IPv6 is any RFC 4291
 * form, with an optional "%zone". Nothing is trimmed.
 *
 * @param text  The address.
 * @return The address; NULL with a pending error.
 * @exception ValueError "'x' does not appear to be an IPv4 or IPv6 address".
 */

struct sp_ip *sp_ip_parse(const char *text)
{
	struct sp_ip *ip = SP_NEW(struct sp_ip);

	if (text && !strchr(text, '/') && parse_ip(text, ip))
		return ip;

	return static_cast<sp_ip*>(sp_raise(&ValueError, "%s does not appear to be an IPv4 or IPv6 address",
			text ? sp_repr(text) : "None"));
}

/**
 * @brief Tells whether a text is an address, without raising.
 *
 * @param text  Candidate; NULL is not an address.
 * @return True when sp_ip_parse() would accept it.
 */

bool sp_ip_valid(const char *text)
{
	struct sp_ip ip;

	return text && !strchr(text, '/') && parse_ip(text, &ip);
}

/**
 * @brief The canonical text of an address.
 *
 * IPv6 is lower case with its longest run of zero groups compressed, and
 * never in dotted form; the zone follows a '%'.
 *
 * @param ip  The address.
 * @return Its text.
 */

char *sp_ip_str(const struct sp_ip *ip)
{
	struct sp_buf *buf;
	unsigned groups[8];
	int best_start = -1, best_len = 0, start = -1, len = 0, i;

	if (ip->version == 4)
		return sp_fmt("%u.%u.%u.%u", ip->addr[0], ip->addr[1], ip->addr[2], ip->addr[3]);

	for (i = 0; i < 8; i++) {
		groups[i] = (unsigned)ip->addr[2 * i] << 8 | ip->addr[2 * i + 1];

		if (groups[i]) {
			len = 0;
			start = -1;
			continue;
		}

		if (start < 0)
			start = i;

		if (++len > best_len) {
			best_len = len;
			best_start = start;
		}
	}

	buf = sp_buf_new();

	for (i = 0; i < 8; i++) {
		if (best_len > 1 && i == best_start) {
			sp_buf_add(buf, "::");
			i += best_len - 1;
			continue;
		}

		if (i && !(best_len > 1 && i == best_start + best_len))
			sp_buf_addc(buf, ':');

		sp_buf_addf(buf, "%x", groups[i]);
	}

	if (ip->scope_id) {
		sp_buf_addc(buf, '%');
		sp_buf_add(buf, ip->scope_id);
	}

	return sp_strdup(sp_buf_str(buf));
}

/**
 * @brief Compares two addresses.
 *
 * @param a  First address.
 * @param b  Second address.
 * @return True when version, bytes and zone are the same.
 */

bool sp_ip_eq(const struct sp_ip *a, const struct sp_ip *b)
{
	return a->version == b->version && !memcmp(a->addr, b->addr, sizeof(a->addr)) &&
	       sp_streq(a->scope_id, b->scope_id);
}

/**
 * @brief The IPv4 address carried by an IPv4-mapped IPv6 address.
 *
 * @param ip  Any address.
 * @return The embedded address when ip is in ::ffff:0:0/96, else NULL.
 */

struct sp_ip *sp_ip_ipv4_mapped(const struct sp_ip *ip)
{
	static const uint8_t prefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
	struct sp_ip *out;

	if (ip->version != 6 || memcmp(ip->addr, prefix, sizeof(prefix)))
		return NULL;

	out = SP_NEW(struct sp_ip);
	out->version = 4;
	memcpy(out->addr, ip->addr + 12, 4);

	return out;
}

/**
 * @brief Not globally reachable, per the IANA special-purpose registries.
 *
 * False for the shared address space 100.64.0.0/10. An IPv4-mapped IPv6
 * address answers as the IPv4 address it carries.
 *
 * @param ip  The address.
 * @return True for a private, loopback, link-local, documentation or
 *         otherwise non-routable address.
 */

bool sp_ip_is_private(const struct sp_ip *ip)
{
	const struct sp_ip *mapped = sp_ip_ipv4_mapped(ip);

	if (mapped)
		ip = mapped;

	if (ip->version == 4)
		return in_nets4(ip, private4, SP_ARRAY_LEN(private4)) &&
		       !in_nets4(ip, private4_exceptions, SP_ARRAY_LEN(private4_exceptions));

	return in_nets6(ip, private6, SP_ARRAY_LEN(private6)) &&
	       !in_nets6(ip, private6_exceptions, SP_ARRAY_LEN(private6_exceptions));
}

/**
 * @brief Globally reachable.
 *
 * The opposite of sp_ip_is_private(), except in 100.64.0.0/10 where both
 * are false.
 *
 * @param ip  The address.
 * @return True for an address the public internet routes.
 */

bool sp_ip_is_global(const struct sp_ip *ip)
{
	if (ip->version == 4 && in_nets4(ip, &shared4, 1))
		return false;

	return !sp_ip_is_private(ip);
}

/**
 * @brief Loopback: 127.0.0.0/8 or ::1.
 *
 * @param ip  The address.
 * @return True for a loopback address.
 */

bool sp_ip_is_loopback(const struct sp_ip *ip)
{
	static const uint8_t one[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };

	if (ip->version == 4)
		return in_nets4(ip, &loopback4, 1);

	return !memcmp(ip->addr, one, sizeof(one));
}

/**
 * @brief Link-local: 169.254.0.0/16 or fe80::/10.
 *
 * @param ip  The address.
 * @return True for a link-local address.
 */

bool sp_ip_is_link_local(const struct sp_ip *ip)
{
	return in_nets4(ip, &linklocal4, 1) || in_nets6(ip, &linklocal6, 1);
}

/**
 * @brief Site-local: fec0::/10, which RFC 3879 deprecated.
 *
 * @param ip  The address.
 * @return True for a site-local IPv6 address; never for IPv4.
 */

bool sp_ip_is_site_local(const struct sp_ip *ip)
{
	return in_nets6(ip, &sitelocal6, 1);
}

/**
 * @brief Multicast: 224.0.0.0/4 or ff00::/8.
 *
 * @param ip  The address.
 * @return True for a multicast address.
 */

bool sp_ip_is_multicast(const struct sp_ip *ip)
{
	return in_nets4(ip, &multicast4, 1) || in_nets6(ip, &multicast6, 1);
}

/**
 * @brief Reserved by the IETF: 240.0.0.0/4, or the unassigned IPv6 blocks.
 *
 * @param ip  The address.
 * @return True for a reserved address.
 */

bool sp_ip_is_reserved(const struct sp_ip *ip)
{
	return in_nets4(ip, &reserved4, 1) || in_nets6(ip, reserved6, SP_ARRAY_LEN(reserved6));
}

/**
 * @brief Unspecified: 0.0.0.0 or ::.
 *
 * @param ip  The address.
 * @return True for the unspecified address.
 */

bool sp_ip_is_unspecified(const struct sp_ip *ip)
{
	static const uint8_t zero[16] = {};

	return !memcmp(ip->addr, zero, ip->version == 4 ? 4 : 16);
}

/**
 * @brief Reads the prefix length written after the slash of a block.
 *
 * @param mask  Text after the slash.
 * @param max   32 or 128.
 * @return The length; -1 when the text is not a number from 0 to max.
 */

static int parse_prefix(const char *mask, int max)
{
	int value = 0;

	if (!*mask)
		return -1;

	for (; *mask; mask++) {
		if (*mask < '0' || *mask > '9')
			return -1;

		if (value <= max)
			value = value * 10 + (*mask - '0');
	}

	return value <= max ? value : -1;
}

/**
 * @brief Reads a dotted IPv4 netmask, or host mask, as a prefix length.
 *
 * @param mask  "255.255.255.0" or "0.0.0.255".
 * @return The length; -1 when the bits are not one run of ones.
 */

static int parse_mask4(const char *mask)
{
	uint8_t bytes[4];
	uint32_t value;
	int pass, zeros;

	if (!parse_v4(mask, strlen(mask), bytes))
		return -1;

	value = (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 |
		bytes[3];

	for (pass = 0; pass < 2; pass++, value = ~value) {
		zeros = value ? __builtin_ctz(value) : 32;

		if (zeros == 32 || (value >> zeros) == (0xffffffffu >> zeros))
			return 32 - zeros;
	}

	return -1;
}

/**
 * @brief Parses "address/prefix"; a bare address is a block of one.
 *
 * An IPv4 block also takes a dotted netmask or host mask after the slash.
 *
 * @param text    The block.
 * @param strict  True refuses an address with bits set past the prefix;
 *                false clears them.
 * @return The block; NULL with a pending error.
 * @exception ValueError "'x' does not appear to be an IPv4 or IPv6 network",
 *            or "x has host bits set".
 */

struct sp_ipnet *sp_ipnet_parse(const char *text, bool strict)
{
	struct sp_ipnet *net = SP_NEW(struct sp_ipnet);
	const char *slash = text ? strchr(text, '/') : NULL;
	const char *addr = slash ? sp_strndup(text, (size_t)(slash - text)) : text;
	int bits, i;
	bool host_bits = false;

	if (!text || (slash && strchr(slash + 1, '/')) || !parse_ip(addr, &net->address))
		goto invalid;

	bits = net->address.version == 4 ? 32 : 128;
	net->prefixlen = slash ? parse_prefix(slash + 1, bits) : bits;

	if (net->prefixlen < 0 && net->address.version == 4)
		net->prefixlen = parse_mask4(slash + 1);

	if (net->prefixlen < 0)
		goto invalid;

	for (i = net->prefixlen; i < bits; i++)
		if (net->address.addr[i / 8] & (0x80 >> (i % 8)))
			host_bits = true;

	if (host_bits && strict)
		return static_cast<sp_ipnet*>(sp_raise(&ValueError, "%s has host bits set", sp_ipnet_str(net)));

	for (i = net->prefixlen; i < bits; i++)
		net->address.addr[i / 8] &= (uint8_t)~(0x80 >> (i % 8));

	return net;

invalid:
	return static_cast<sp_ipnet*>(sp_raise(&ValueError, "%s does not appear to be an IPv4 or IPv6 network",
			text ? sp_repr(text) : "None"));
}

/**
 * @brief The text of a block, "address/prefix".
 *
 * @param net  The block.
 * @return Its text.
 */

char *sp_ipnet_str(const struct sp_ipnet *net)
{
	return sp_fmt("%s/%d", sp_ip_str(&net->address), net->prefixlen);
}

/**
 * @brief Tells whether an address belongs to a block.
 *
 * @param net  The block.
 * @param ip   The address; its zone is ignored.
 * @return True when ip has the version and the prefix of net.
 */

bool sp_ipnet_contains(const struct sp_ipnet *net, const struct sp_ip *ip)
{
	return net->address.version == ip->version &&
	       prefix_match(ip->addr, net->address.addr, net->prefixlen);
}

/**
 * @brief Raises KeyboardInterrupt when SIGINT arrived, in the main thread.
 *
 * Only the main thread is interrupted: in another one the flag is left for
 * it, and this returns 0.
 *
 * @return 0; -1 with a pending error.
 * @exception KeyboardInterrupt when SIGINT is pending.
 */

int sp_net_check_interrupt(void)
{
	if (!sp_sigint_pending() || syscall(SYS_gettid) != getpid())
		return 0;

	return sp_check_interrupt();
}

/**
 * @brief Seconds on the monotonic clock.
 *
 * @return The current time.
 */

static double now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Waits until a socket can be read or written.
 *
 * @param fd       The socket.
 * @param events   POLLIN or POLLOUT.
 * @param timeout  Seconds to wait; <= 0 waits for ever.
 * @return 1 when ready, 0 when the time ran out; -1 with a pending error.
 * @exception OSError when polling fails.
 * @exception KeyboardInterrupt on SIGINT.
 */

static int wait_ready(int fd, short events, double timeout)
{
	double deadline = now_s() + timeout;
	struct pollfd pfd = { .fd = fd, .events = events };

	for (;;) {
		int ms = -1, rc;

		if (timeout > 0) {
			double left = deadline - now_s();

			if (left <= 0)
				return 0;

			ms = (int)ceil(left * 1000.0);
		}

		rc = poll(&pfd, 1, ms);

		if (rc > 0)
			return 1;

		if (rc < 0 && errno != EINTR) {
			sp_raise_errno(errno, NULL);

			return -1;
		}

		if (rc < 0 && sp_net_check_interrupt() < 0)
			return -1;
	}
}

/**
 * @brief Raises the error of a failed name resolution.
 *
 * @param rc  Code returned by getaddrinfo().
 * @return NULL, always.
 */

static void *raise_resolve(int rc)
{
	if (rc == EAI_SYSTEM)
		return sp_raise_errno(errno, NULL);

	return sp_raise(&NetResolveError, "[Errno %d] %s", rc, gai_strerror(rc));
}

/**
 * @brief Resolves a host for stream sockets.
 *
 * @param host   Name or literal address; NULL for the wildcard address.
 * @param port   Port.
 * @param flags  AI_ flags.
 * @return The address list, to free with freeaddrinfo(); NULL with a pending
 *         error.
 * @exception NetResolveError when the name does not resolve.
 */

static struct addrinfo *resolve(const char *host, int port, int flags)
{
	struct addrinfo hints = {};

	hints.ai_flags = flags;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *list = NULL;
	char service[16];
	int rc;

	if (!host)
		hints.ai_family = AF_INET;

	snprintf(service, sizeof(service), "%d", port);
	rc = getaddrinfo(host, service, &hints, &list);

	if (rc)
		return static_cast<addrinfo*>(raise_resolve(rc));

	return list;
}

/**
 * @brief Resolves a host name to its addresses, in the resolver's order.
 *
 * @param host  Name or literal address.
 * @param port  Port the addresses are meant for; 0 when it does not matter.
 * @return The addresses as text, IPv6 zone included; NULL with a pending
 *         error.
 * @exception NetResolveError when the name does not resolve.
 */

struct sp_strv *sp_net_resolve(const char *host, int port)
{
	struct sp_strv *out = sp_strv_new();
	struct addrinfo *list = resolve(host, port, 0), *ai;
	char text[NI_MAXHOST];

	if (!list)
		return NULL;

	for (ai = list; ai; ai = ai->ai_next)
		if (!getnameinfo(ai->ai_addr, ai->ai_addrlen, text, sizeof(text), NULL, 0,
				 NI_NUMERICHOST))
			sp_strv_push(out, sp_strdup(text));

	freeaddrinfo(list);

	return out;
}

/**
 * @brief Bounds every later send and receive on a socket.
 *
 * @param fd       The socket.
 * @param timeout  Seconds per operation; <= 0 removes the bound.
 * @return 0; -1 with a pending error.
 * @exception OSError when the option cannot be set.
 */

int sp_net_set_timeout(int fd, double timeout)
{
	struct timeval tv = { 0, 0 };

	if (timeout > 0) {
		tv.tv_sec = (time_t)timeout;
		tv.tv_usec = (suseconds_t)((timeout - (double)tv.tv_sec) * 1e6);

		if (!tv.tv_sec && !tv.tv_usec)
			tv.tv_usec = 1;
	}

	if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0 ||
	    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Connects a fresh socket to one address within a timeout.
 *
 * @param fd       Unconnected socket; closed on failure.
 * @param addr     Address to connect to.
 * @param len      Its size.
 * @param timeout  Seconds allowed, then left on the socket; <= 0 for none.
 * @return fd; -1 with a pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError when the connection fails.
 * @exception KeyboardInterrupt on SIGINT.
 */

static int connect_fd(int fd, const struct sockaddr *addr, socklen_t len, double timeout)
{
	int flags = fcntl(fd, F_GETFL), err = 0, ready;
	socklen_t err_len = sizeof(err);

	fcntl(fd, F_SETFL, flags | O_NONBLOCK);

	if (connect(fd, addr, len) < 0) {
		if (errno != EINPROGRESS && errno != EINTR) {
			sp_raise_errno(errno, NULL);
			goto fail;
		}

		ready = wait_ready(fd, POLLOUT, timeout);

		if (ready < 0)
			goto fail;

		if (!ready) {
			sp_raise(&TimeoutError, "timed out");
			goto fail;
		}

		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &err_len) < 0)
			err = errno;

		if (err) {
			sp_raise_errno(err, NULL);
			goto fail;
		}
	}

	fcntl(fd, F_SETFL, flags);

	if (sp_net_set_timeout(fd, timeout) < 0)
		goto fail;

	return fd;

fail:
	close(fd);

	return -1;
}

/**
 * @brief Opens a TCP connection, trying each address of the host in turn.
 *
 * The timeout then stays on the socket, as sp_net_set_timeout() sets it.
 *
 * @param host     Name or literal address.
 * @param port     Port.
 * @param timeout  Seconds allowed per address; <= 0 for none.
 * @return The connected socket; -1 with a pending error.
 * @exception NetResolveError when the name does not resolve.
 * @exception TimeoutError "timed out".
 * @exception OSError the failure of the last address tried
 *            (ConnectionRefusedError and the like).
 * @exception KeyboardInterrupt on SIGINT.
 */

int sp_net_connect(const char *host, int port, double timeout)
{
	struct addrinfo *list = resolve(sp_or(host, ""), port, 0), *ai;
	int fd = -1;

	if (!list)
		return -1;

	for (ai = list; ai; ai = ai->ai_next) {
		sp_err_clear();
		fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);

		if (fd < 0) {
			sp_raise_errno(errno, NULL);
			continue;
		}

		fd = connect_fd(fd, ai->ai_addr, ai->ai_addrlen, timeout);

		if (fd >= 0 || sp_err_is(&KeyboardInterrupt))
			break;
	}

	freeaddrinfo(list);

	return fd;
}

/**
 * @brief Fills the address of a unix socket.
 *
 * @param path  Path of the socket.
 * @param addr  Receives the address.
 * @return 0; -1 with a pending error.
 * @exception OSError when the path does not fit in an address.
 */

static int unix_addr(const char *path, struct sockaddr_un *addr)
{
	memset(addr, 0, sizeof(*addr));
	addr->sun_family = AF_UNIX;

	if (!path || strlen(path) >= sizeof(addr->sun_path))
		return SP_RAISE_INT(&OSError, "AF_UNIX path too long");

	strcpy(addr->sun_path, path);

	return 0;
}

/**
 * @brief Connects to a unix stream socket.
 *
 * @param path     Path of the socket.
 * @param timeout  Seconds allowed, also left on the socket; <= 0 for none.
 * @return The connected socket; -1 with a pending error.
 * @exception OSError FileNotFoundError, ConnectionRefusedError and the like.
 * @exception TimeoutError "timed out".
 */

int sp_net_connect_unix(const char *path, double timeout)
{
	struct sockaddr_un addr;
	int fd;

	if (unix_addr(path, &addr) < 0)
		return -1;

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

	if (fd < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return connect_fd(fd, (const struct sockaddr *)&addr, sizeof(addr), timeout);
}

/**
 * @brief Tells whether something accepts TCP connections on a port.
 *
 * @param host     Name or literal address.
 * @param port     Port.
 * @param timeout  Seconds allowed; <= 0 for none.
 * @return True when a connection was established. False otherwise, with
 *         nothing pending except a KeyboardInterrupt.
 */

bool sp_net_port_open(const char *host, int port, double timeout)
{
	int fd = sp_net_connect(host, port, timeout);

	if (fd < 0) {
		if (!sp_err_is(&KeyboardInterrupt))
			sp_err_clear();

		return false;
	}

	close(fd);

	return true;
}

/**
 * @brief Opens a listening TCP socket, with SO_REUSEADDR.
 *
 * @param host     Address to bind; NULL or "" for every interface.
 * @param port     Port; 0 lets the system choose (see sp_net_local_port()).
 * @param backlog  Pending connections allowed; <= 0 for the system maximum.
 * @return The listening socket; -1 with a pending error.
 * @exception OSError when the address cannot be bound.
 * @exception NetResolveError when the host does not resolve.
 */

int sp_net_listen(const char *host, int port, int backlog)
{
	struct addrinfo *list = resolve(sp_empty(host) ? NULL : host, port, AI_PASSIVE);
	int fd, one = 1;

	if (!list)
		return -1;

	fd = socket(list->ai_family, list->ai_socktype | SOCK_CLOEXEC, list->ai_protocol);

	if (fd >= 0)
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	if (fd < 0 || bind(fd, list->ai_addr, list->ai_addrlen) < 0 ||
	    listen(fd, backlog > 0 ? backlog : SOMAXCONN) < 0) {
		sp_raise_errno(errno, NULL);

		if (fd >= 0)
			close(fd);

		fd = -1;
	}

	freeaddrinfo(list);

	return fd;
}

/**
 * @brief Opens a listening unix stream socket.
 *
 * The path is not removed first: an existing one is an error.
 *
 * @param path     Path to bind.
 * @param backlog  Pending connections allowed; <= 0 for the system maximum.
 * @return The listening socket; -1 with a pending error.
 * @exception OSError when the path cannot be bound.
 */

int sp_net_listen_unix(const char *path, int backlog)
{
	struct sockaddr_un addr;
	int fd;

	if (unix_addr(path, &addr) < 0)
		return -1;

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

	if (fd < 0 || bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(fd, backlog > 0 ? backlog : SOMAXCONN) < 0) {
		sp_raise_errno(errno, path);

		if (fd >= 0)
			close(fd);

		return -1;
	}

	return fd;
}

/**
 * @brief Accepts one connection.
 *
 * @param fd       Listening socket.
 * @param timeout  Seconds to wait; <= 0 waits for ever.
 * @return The connected socket; -1 with a pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError when accepting fails.
 * @exception KeyboardInterrupt on SIGINT.
 */

int sp_net_accept(int fd, double timeout)
{
	for (;;) {
		int ready = wait_ready(fd, POLLIN, timeout), conn;

		if (ready < 0)
			return -1;

		if (!ready)
			return SP_RAISE_INT(&TimeoutError, "timed out");

		conn = accept4(fd, NULL, NULL, SOCK_CLOEXEC);

		if (conn >= 0)
			return conn;

		if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED)
			continue;

		sp_raise_errno(errno, NULL);

		return -1;
	}
}

/**
 * @brief The port a socket is bound to.
 *
 * @param fd  A bound TCP socket.
 * @return The port; -1 with a pending error.
 * @exception OSError when the socket has no address.
 */

int sp_net_local_port(int fd)
{
	struct sockaddr_storage addr;
	socklen_t len = sizeof(addr);

	if (getsockname(fd, (struct sockaddr *)&addr, &len) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	if (addr.ss_family == AF_INET)
		return ntohs(((struct sockaddr_in *)&addr)->sin_port);

	if (addr.ss_family == AF_INET6)
		return ntohs(((struct sockaddr_in6 *)&addr)->sin6_port);

	return SP_RAISE_INT(&OSError, "socket has no port");
}

/**
 * @brief The address of the other end of a connection.
 *
 * @param fd    A connected socket.
 * @param port  Receives the peer's port (0 for a unix socket); may be NULL.
 * @return The peer's address as text, "" for a unix socket; NULL with a
 *         pending error.
 * @exception OSError when the socket is not connected.
 */

char *sp_net_peer(int fd, int *port)
{
	struct sockaddr_storage addr;
	socklen_t len = sizeof(addr);
	char host[NI_MAXHOST], service[NI_MAXSERV];

	if (port)
		*port = 0;

	if (getpeername(fd, (struct sockaddr *)&addr, &len) < 0)
		return static_cast<char*>(sp_raise_errno(errno, NULL));

	if (addr.ss_family != AF_INET && addr.ss_family != AF_INET6)
		return sp_strdup("");

	if (getnameinfo((struct sockaddr *)&addr, len, host, sizeof(host), service,
			sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV))
		return static_cast<char*>(sp_raise(&OSError, "cannot format the peer address"));

	if (port)
		*port = atoi(service);

	return sp_strdup(host);
}

/**
 * @brief Sends all the bytes, or fails.
 *
 * @param fd    Connected socket.
 * @param data  Bytes to send.
 * @param len   Their number.
 * @return 0; -1 with a pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError BrokenPipeError, ConnectionResetError and the like.
 * @exception KeyboardInterrupt on SIGINT.
 */

int sp_net_sendall(int fd, const void *data, size_t len)
{
	const char *p = static_cast<const char*>(data);

	while (len) {
		ssize_t n = send(fd, p, len, MSG_NOSIGNAL);

		if (n >= 0) {
			p += n;
			len -= (size_t)n;
			continue;
		}

		if (errno == EINTR) {
			if (sp_net_check_interrupt() < 0)
				return -1;

			continue;
		}

		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return SP_RAISE_INT(&TimeoutError, "timed out");

		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Receives what is available, up to a size.
 *
 * @param fd   Connected socket.
 * @param buf  Where to put the bytes.
 * @param len  Room in buf.
 * @return The number of bytes, 0 once the peer has closed; -1 with a pending
 *         error.
 * @exception TimeoutError "timed out".
 * @exception OSError ConnectionResetError and the like.
 * @exception KeyboardInterrupt on SIGINT.
 */

ssize_t sp_net_recv(int fd, void *buf, size_t len)
{
	for (;;) {
		ssize_t n = recv(fd, buf, len, 0);

		if (n >= 0)
			return n;

		if (errno == EINTR) {
			if (sp_net_check_interrupt() < 0)
				return -1;

			continue;
		}

		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return SP_RAISE_INT(&TimeoutError, "timed out");

		sp_raise_errno(errno, NULL);

		return -1;
	}
}

/**
 * @brief Receives until the peer closes.
 *
 * @param fd   Connected socket.
 * @param len  Receives the number of bytes; may be NULL.
 * @return The bytes, NUL-terminated; NULL with a pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError ConnectionResetError and the like.
 * @exception KeyboardInterrupt on SIGINT.
 */

char *sp_net_recv_all(int fd, size_t *len)
{
	struct sp_buf *buf = sp_buf_new();
	char chunk[65536];

	for (;;) {
		ssize_t n = sp_net_recv(fd, chunk, sizeof(chunk));

		if (n < 0)
			return NULL;

		if (!n)
			break;

		sp_buf_addn(buf, chunk, (size_t)n);
	}

	if (len)
		*len = buf->len;

	return sp_buf_str(buf);
}

/**
 * @brief Tells the peer nothing more will be sent; receiving stays possible.
 *
 * @param fd  Connected socket.
 * @return 0; -1 with a pending error.
 * @exception OSError when the socket is not connected.
 */

int sp_net_shutdown_write(int fd)
{
	if (shutdown(fd, SHUT_WR) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Closes a socket; an fd below zero is ignored.
 *
 * @param fd  The socket.
 */

void sp_net_close(int fd)
{
	if (fd >= 0)
		close(fd);
}

/**
 * @brief The host name of this machine.
 *
 * @return The name the kernel holds.
 */

char *sp_net_hostname(void)
{
	char name[256] = "";

	gethostname(name, sizeof(name) - 1);

	return sp_strdup(name);
}

/**
 * @brief The fully qualified name of this machine.
 *
 * @return The first name the resolver gives for the host name that holds a
 *         dot; the host name itself when it knows none.
 */

char *sp_net_fqdn(void)
{
	char *name = sp_net_hostname();
	struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *list = NULL;
	struct hostent entry, *found = NULL;
	char buf[8192];
	const void *addr;
	socklen_t addr_len;
	int err, i;

	if (getaddrinfo(name, NULL, &hints, &list) || !list)
		return name;

	if (list->ai_family == AF_INET6) {
		addr = &((struct sockaddr_in6 *)list->ai_addr)->sin6_addr;
		addr_len = sizeof(struct in6_addr);
	} else {
		addr = &((struct sockaddr_in *)list->ai_addr)->sin_addr;
		addr_len = sizeof(struct in_addr);
	}

	if (!gethostbyaddr_r(addr, addr_len, list->ai_family, &entry, buf, sizeof(buf), &found,
			     &err) && found) {
		name = sp_strdup(found->h_name);

		for (i = 0; !strchr(name, '.') && found->h_aliases && found->h_aliases[i]; i++)
			if (strchr(found->h_aliases[i], '.'))
				name = sp_strdup(found->h_aliases[i]);
	}

	freeaddrinfo(list);

	return name;
}
