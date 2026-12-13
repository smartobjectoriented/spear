/* SPDX-License-Identifier: Apache-2.0 */
/* The expected strings are what the reference interpreter gives for the same input. */

#include <stdlib.h>
#include <unistd.h>

#include <common/sp_test.h>
#include <common/sp_net.h>

/**
 * @brief The text of an address and the rendering of its classification.
 */

struct ip_case {
	const char *text;
	const char *want;
};

/**
 * @brief The text of a block, the strictness and the block read back.
 */

struct net_case {
	const char *text;
	bool strict;
	const char *want;
};

/**
 * @brief A block, an address and whether the block holds it.
 */

struct member_case {
	const char *net;
	const char *ip;
	bool want;
};

static const struct ip_case ip_cases[] = {
	{ "0.0.0.0",
	  "0.0.0.0 v4 10000001 <None>" },
	{ "0.1.2.3",
	  "0.1.2.3 v4 10000000 <None>" },
	{ "10.1.2.3",
	  "10.1.2.3 v4 10000000 <None>" },
	{ "100.64.0.1",
	  "100.64.0.1 v4 00000000 <None>" },
	{ "100.127.255.255",
	  "100.127.255.255 v4 00000000 <None>" },
	{ "100.128.0.0",
	  "100.128.0.0 v4 01000000 <None>" },
	{ "127.0.0.1",
	  "127.0.0.1 v4 10100000 <None>" },
	{ "169.254.1.1",
	  "169.254.1.1 v4 10010000 <None>" },
	{ "172.15.255.255",
	  "172.15.255.255 v4 01000000 <None>" },
	{ "172.16.0.1",
	  "172.16.0.1 v4 10000000 <None>" },
	{ "172.31.255.255",
	  "172.31.255.255 v4 10000000 <None>" },
	{ "172.32.0.0",
	  "172.32.0.0 v4 01000000 <None>" },
	{ "192.0.0.1",
	  "192.0.0.1 v4 10000000 <None>" },
	{ "192.0.0.9",
	  "192.0.0.9 v4 01000000 <None>" },
	{ "192.0.0.10",
	  "192.0.0.10 v4 01000000 <None>" },
	{ "192.0.0.170",
	  "192.0.0.170 v4 10000000 <None>" },
	{ "192.0.0.171",
	  "192.0.0.171 v4 10000000 <None>" },
	{ "192.0.1.0",
	  "192.0.1.0 v4 01000000 <None>" },
	{ "192.0.2.1",
	  "192.0.2.1 v4 10000000 <None>" },
	{ "192.88.99.1",
	  "192.88.99.1 v4 01000000 <None>" },
	{ "192.168.1.1",
	  "192.168.1.1 v4 10000000 <None>" },
	{ "198.17.255.255",
	  "198.17.255.255 v4 01000000 <None>" },
	{ "198.18.0.1",
	  "198.18.0.1 v4 10000000 <None>" },
	{ "198.19.255.255",
	  "198.19.255.255 v4 10000000 <None>" },
	{ "198.51.100.7",
	  "198.51.100.7 v4 10000000 <None>" },
	{ "203.0.113.9",
	  "203.0.113.9 v4 10000000 <None>" },
	{ "224.0.0.1",
	  "224.0.0.1 v4 01000100 <None>" },
	{ "239.255.255.255",
	  "239.255.255.255 v4 01000100 <None>" },
	{ "240.0.0.1",
	  "240.0.0.1 v4 10000010 <None>" },
	{ "255.255.255.255",
	  "255.255.255.255 v4 10000010 <None>" },
	{ "8.8.8.8",
	  "8.8.8.8 v4 01000000 <None>" },
	{ "1.1.1.1",
	  "1.1.1.1 v4 01000000 <None>" },
	{ "::",
	  ":: v6 10000011 <None>" },
	{ "::1",
	  "::1 v6 10100010 <None>" },
	{ "::2",
	  "::2 v6 01000010 <None>" },
	{ "::ffff:10.0.0.1",
	  "::ffff:a00:1 v6 10000010 10.0.0.1" },
	{ "::ffff:8.8.8.8",
	  "::ffff:808:808 v6 01000010 8.8.8.8" },
	{ "::ffff:100.64.0.1",
	  "::ffff:6440:1 v6 01000010 100.64.0.1" },
	{ "::ffff:127.0.0.1",
	  "::ffff:7f00:1 v6 10000010 127.0.0.1" },
	{ "::ffff:224.0.0.1",
	  "::ffff:e000:1 v6 01000010 224.0.0.1" },
	{ "::ffff:0.0.0.0",
	  "::ffff:0:0 v6 10000010 0.0.0.0" },
	{ "::ffff:169.254.1.1",
	  "::ffff:a9fe:101 v6 10000010 169.254.1.1" },
	{ "::ffff:240.0.0.1",
	  "::ffff:f000:1 v6 10000010 240.0.0.1" },
	{ "64:ff9b::1.2.3.4",
	  "64:ff9b::102:304 v6 01000010 <None>" },
	{ "64:ff9b:1::1",
	  "64:ff9b:1::1 v6 10000010 <None>" },
	{ "100::1",
	  "100::1 v6 10000010 <None>" },
	{ "100:0:0:1::1",
	  "100:0:0:1::1 v6 01000010 <None>" },
	{ "2001::1",
	  "2001::1 v6 10000000 <None>" },
	{ "2001:1::1",
	  "2001:1::1 v6 01000000 <None>" },
	{ "2001:1::2",
	  "2001:1::2 v6 01000000 <None>" },
	{ "2001:1::3",
	  "2001:1::3 v6 10000000 <None>" },
	{ "2001:3::1",
	  "2001:3::1 v6 01000000 <None>" },
	{ "2001:4:112::1",
	  "2001:4:112::1 v6 01000000 <None>" },
	{ "2001:20::1",
	  "2001:20::1 v6 01000000 <None>" },
	{ "2001:30::1",
	  "2001:30::1 v6 01000000 <None>" },
	{ "2001:db8::1",
	  "2001:db8::1 v6 10000000 <None>" },
	{ "2001:4860:4860::8888",
	  "2001:4860:4860::8888 v6 01000000 <None>" },
	{ "2002:c000:204::1",
	  "2002:c000:204::1 v6 10000000 <None>" },
	{ "fc00::1",
	  "fc00::1 v6 10000000 <None>" },
	{ "fd12:3456::1",
	  "fd12:3456::1 v6 10000000 <None>" },
	{ "fe80::1",
	  "fe80::1 v6 10010000 <None>" },
	{ "fe80::1%eth0",
	  "fe80::1%eth0 v6 10010000 <None>" },
	{ "fec0::1",
	  "fec0::1 v6 01001000 <None>" },
	{ "ff02::1",
	  "ff02::1 v6 01000100 <None>" },
	{ "2606:4700:4700::1111",
	  "2606:4700:4700::1111 v6 01000000 <None>" },
	{ "1:2:3:4:5:6:7:8",
	  "1:2:3:4:5:6:7:8 v6 01000010 <None>" },
	{ "1:0:0:2:0:0:0:3",
	  "1:0:0:2::3 v6 01000010 <None>" },
	{ "0:0:1:0:0:1:0:0",
	  "::1:0:0:1:0:0 v6 01000010 <None>" },
	{ "1::",
	  "1:: v6 01000010 <None>" },
	{ "::1:0:0:0:0",
	  "0:0:0:1:: v6 01000010 <None>" },
	{ "ABCD:EF01::",
	  "abcd:ef01:: v6 01000010 <None>" },
	{ "1:2:3:4:5:6:1.2.3.4",
	  "1:2:3:4:5:6:102:304 v6 01000010 <None>" },
	{ "0:0:0:0:0:0:0:0",
	  ":: v6 10000011 <None>" },
	{ "1:0:0:0:0:0:0:0",
	  "1:: v6 01000010 <None>" },
	{ "0:1:0:1:0:1:0:1",
	  "0:1:0:1:0:1:0:1 v6 01000010 <None>" },
	{ "::2:3:4:5:6:7:8",
	  "0:2:3:4:5:6:7:8 v6 01000010 <None>" },
	{ "1:2:3:4:5:6:7::",
	  "1:2:3:4:5:6:7:0 v6 01000010 <None>" },
	{ "",
	  "ValueError: '' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3",
	  "ValueError: '1.2.3' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.4.5",
	  "ValueError: '1.2.3.4.5' does not appear to be an IPv4 or IPv6 address" },
	{ "01.2.3.4",
	  "ValueError: '01.2.3.4' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.256",
	  "ValueError: '1.2.3.256' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.4 ",
	  "ValueError: '1.2.3.4 ' does not appear to be an IPv4 or IPv6 address" },
	{ " 1.2.3.4",
	  "ValueError: ' 1.2.3.4' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.4/32",
	  "ValueError: '1.2.3.4/32' does not appear to be an IPv4 or IPv6 address" },
	{ ":::",
	  "ValueError: ':::' does not appear to be an IPv4 or IPv6 address" },
	{ "1::2::3",
	  "ValueError: '1::2::3' does not appear to be an IPv4 or IPv6 address" },
	{ "1:2:3:4:5:6:7",
	  "ValueError: '1:2:3:4:5:6:7' does not appear to be an IPv4 or IPv6 address" },
	{ "1:2:3:4:5:6:7:8:9",
	  "ValueError: '1:2:3:4:5:6:7:8:9' does not appear to be an IPv4 or IPv6 addres"
	  "s" },
	{ "::1%",
	  "ValueError: '::1%' does not appear to be an IPv4 or IPv6 address" },
	{ "::1%a%b",
	  "ValueError: '::1%a%b' does not appear to be an IPv4 or IPv6 address" },
	{ "g::1",
	  "ValueError: 'g::1' does not appear to be an IPv4 or IPv6 address" },
	{ "12345::",
	  "ValueError: '12345::' does not appear to be an IPv4 or IPv6 address" },
	{ ":1:2:3:4:5:6:7",
	  "ValueError: ':1:2:3:4:5:6:7' does not appear to be an IPv4 or IPv6 address" },
	{ "1:2:3:4:5:6:7:",
	  "ValueError: '1:2:3:4:5:6:7:' does not appear to be an IPv4 or IPv6 address" },
	{ "1::2:3:4:5:6:7:8",
	  "ValueError: '1::2:3:4:5:6:7:8' does not appear to be an IPv4 or IPv6 address" },
	{ "::1.2.3",
	  "ValueError: '::1.2.3' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.4::",
	  "ValueError: '1.2.3.4::' does not appear to be an IPv4 or IPv6 address" },
	{ "\357\274\221.2.3.4",
	  "ValueError: '\357\274\221.2.3.4' does not appear to be an IPv4 or IPv6 addre"
	  "ss" },
	{ "1:2:3:4:5:6:7::8",
	  "ValueError: '1:2:3:4:5:6:7::8' does not appear to be an IPv4 or IPv6 address" },
	{ "1.2.3.",
	  "ValueError: '1.2.3.' does not appear to be an IPv4 or IPv6 address" },
	{ "1..3.4",
	  "ValueError: '1..3.4' does not appear to be an IPv4 or IPv6 address" },
	{ "0x1.2.3.4",
	  "ValueError: '0x1.2.3.4' does not appear to be an IPv4 or IPv6 address" },
	{ "1234.1.1.1",
	  "ValueError: '1234.1.1.1' does not appear to be an IPv4 or IPv6 address" },
	{ "::fffff",
	  "ValueError: '::fffff' does not appear to be an IPv4 or IPv6 address" },
	{ "1:2:3:4:5:6:7:1.2.3.4",
	  "ValueError: '1:2:3:4:5:6:7:1.2.3.4' does not appear to be an IPv4 or IPv6 ad"
	  "dress" },
	{ "::1.2.3.4.5",
	  "ValueError: '::1.2.3.4.5' does not appear to be an IPv4 or IPv6 address" },
	{ "localhost",
	  "ValueError: 'localhost' does not appear to be an IPv4 or IPv6 address" },
};

static const struct net_case net_cases[] = {
	{ "10.0.0.0/8", true,
	  "10.0.0.0/8" },
	{ "10.0.0.1/8", true,
	  "ValueError: 10.0.0.1/8 has host bits set" },
	{ "10.0.0.1/8", false,
	  "10.0.0.0/8" },
	{ "192.168.1.0/255.255.255.0", true,
	  "192.168.1.0/24" },
	{ "192.168.1.0/0.0.0.255", true,
	  "192.168.1.0/24" },
	{ "192.168.1.7/0.0.0.255", false,
	  "192.168.1.0/24" },
	{ "1.2.3.4", true,
	  "1.2.3.4/32" },
	{ "1.2.3.4/33", true,
	  "ValueError: '1.2.3.4/33' does not appear to be an IPv4 or IPv6 network" },
	{ "1.2.3.4/", true,
	  "ValueError: '1.2.3.4/' does not appear to be an IPv4 or IPv6 network" },
	{ "1.2.3.4/255.0.255.0", true,
	  "ValueError: '1.2.3.4/255.0.255.0' does not appear to be an IPv4 or IPv6 netw"
	  "ork" },
	{ "0.0.0.0/0", true,
	  "0.0.0.0/0" },
	{ "0.0.0.0/0.0.0.0", true,
	  "0.0.0.0/0" },
	{ "2001:db8::/32", true,
	  "2001:db8::/32" },
	{ "2001:db8::1/32", true,
	  "ValueError: 2001:db8::1/32 has host bits set" },
	{ "2001:db8::1/32", false,
	  "2001:db8::/32" },
	{ "::/0", true,
	  "::/0" },
	{ "fe80::/129", true,
	  "ValueError: 'fe80::/129' does not appear to be an IPv4 or IPv6 network" },
	{ "1.2.3.0/24/1", true,
	  "ValueError: '1.2.3.0/24/1' does not appear to be an IPv4 or IPv6 network" },
	{ "2001:db8::/ffff::", true,
	  "ValueError: '2001:db8::/ffff::' does not appear to be an IPv4 or IPv6 networ"
	  "k" },
	{ "172.16.5.9/12", false,
	  "172.16.0.0/12" },
	{ "1.2.3.4/032", true,
	  "1.2.3.4/32" },
	{ "1.2.3.4/255.255.255.255", true,
	  "1.2.3.4/32" },
	{ "nonsense", true,
	  "ValueError: 'nonsense' does not appear to be an IPv4 or IPv6 network" },
	{ "255.255.255.255/0.0.0.0", false,
	  "0.0.0.0/0" },
	{ "1.2.3.128/255.255.255.128", true,
	  "1.2.3.128/25" },
};

static const struct member_case member_cases[] = {
	{ "10.0.0.0/8", "10.255.0.1", true },
	{ "10.0.0.0/8", "11.0.0.1", false },
	{ "192.168.1.0/25", "192.168.1.128", false },
	{ "192.168.1.0/25", "192.168.1.127", true },
	{ "2001:db8::/32", "2001:db8:ffff::1", true },
	{ "2001:db8::/32", "2001:db9::1", false },
	{ "0.0.0.0/0", "::1", false },
	{ "::/0", "1.2.3.4", false },
	{ "fe80::/10", "fe80::1%eth0", true },
	{ "172.16.0.0/12", "172.31.255.255", true },
	{ "172.16.0.0/12", "172.32.0.0", false },
	{ "fc00::/7", "fdff::1", true },
};

/**
 * @brief Renders an address: canonical text, version, the eight predicates
 *        as bits, and the IPv4 address it maps.
 *
 * @param text  Text to parse.
 * @return The rendering, or the error of the parse.
 */

static const char *render(const char *text)
{
	struct sp_ip *ip = sp_ip_parse(text), *mapped;
	const char *out;
	char flags[9];

	if (!ip) {
		out = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
		sp_err_clear();

		return out;
	}

	flags[0] = '0' + sp_ip_is_private(ip);
	flags[1] = '0' + sp_ip_is_global(ip);
	flags[2] = '0' + sp_ip_is_loopback(ip);
	flags[3] = '0' + sp_ip_is_link_local(ip);
	flags[4] = '0' + sp_ip_is_site_local(ip);
	flags[5] = '0' + sp_ip_is_multicast(ip);
	flags[6] = '0' + sp_ip_is_reserved(ip);
	flags[7] = '0' + sp_ip_is_unspecified(ip);
	flags[8] = '\0';
	mapped = sp_ip_ipv4_mapped(ip);

	return sp_fmt("%s v%d %s %s", sp_ip_str(ip), ip->version, flags,
		      mapped ? sp_ip_str(mapped) : "<None>");
}

/**
 * @brief Parsing, canonical text and classification of both versions.
 */

static void test_addresses(void)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(ip_cases); i++) {
		SP_EXPECT_STR(render(ip_cases[i].text), ip_cases[i].want);
		SP_EXPECT(sp_ip_valid(ip_cases[i].text) ==
			  !sp_startswith(ip_cases[i].want, "ValueError"));
	}

	SP_EXPECT(sp_ip_eq(sp_ip_parse("::FFFF:1.2.3.4"), sp_ip_parse("::ffff:102:304")));
	SP_EXPECT(!sp_ip_eq(sp_ip_parse("fe80::1%a"), sp_ip_parse("fe80::1")));
	SP_EXPECT(!sp_ip_valid(NULL));
}

/**
 * @brief Blocks: prefix and mask forms, host bits, membership.
 */

static void test_networks(void)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(net_cases); i++) {
		struct sp_ipnet *net = sp_ipnet_parse(net_cases[i].text, net_cases[i].strict);
		const char *got = net ? sp_ipnet_str(net)
				      : sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());

		sp_err_clear();
		SP_EXPECT_STR(got, net_cases[i].want);
	}

	for (i = 0; i < SP_ARRAY_LEN(member_cases); i++)
		SP_EXPECT(sp_ipnet_contains(sp_ipnet_parse(member_cases[i].net, true),
					    sp_ip_parse(member_cases[i].ip)) ==
			  member_cases[i].want);
}

/**
 * @brief Answers one connection on a listening socket with what it received,
 *        upper-cased.
 *
 * @param arg  The listening socket, as an integer.
 * @return NULL.
 */

static void *echo_once(void *arg)
{
	int fd = sp_net_accept((int)(intptr_t)arg, 5.0);
	size_t len, i;
	char *text;

	if (fd < 0)
		return NULL;

	text = sp_net_recv_all(fd, &len);

	for (i = 0; text && i < len; i++)
		if (text[i] >= 'a' && text[i] <= 'z')
			text[i] -= 32;

	if (text)
		sp_net_sendall(fd, text, len);

	sp_net_close(fd);

	return NULL;
}

/**
 * @brief Sends a text, half-closes and returns the answer.
 *
 * @param fd    Connected socket; closed before returning.
 * @param text  What to send.
 * @return The answer; NULL with a pending error.
 */

static char *exchange(int fd, const char *text)
{
	char *answer = NULL;

	if (fd < 0)
		return NULL;

	if (sp_net_sendall(fd, text, strlen(text)) == 0 && sp_net_shutdown_write(fd) == 0)
		answer = sp_net_recv_all(fd, NULL);

	sp_net_close(fd);

	return answer;
}

/**
 * @brief TCP and unix sockets: listen, connect, exchange, and the errors of
 *        a closed port, a silent peer and an unknown name.
 */

static void test_sockets(void)
{
	const char *tmp = getenv("TMPDIR");
	char *path = sp_fmt("%s/sp_test_net_%d.sock", tmp ? tmp : "/tmp", (int)getpid());
	unsigned long thread;
	struct sp_strv *addrs;
	int listener, port, fd, peer_port;
	char byte;

	listener = sp_net_listen("127.0.0.1", 0, 0);
	SP_EXPECT(listener >= 0);
	port = sp_net_local_port(listener);
	SP_EXPECT(port > 0);
	SP_EXPECT(sp_net_port_open("127.0.0.1", port, 2.0));

	/* The probe above sits in the backlog: the echo thread takes it first. */

	sp_thread_create(&thread, echo_once, (void *)(intptr_t)listener);
	sp_thread_join(thread, NULL);
	sp_thread_create(&thread, echo_once, (void *)(intptr_t)listener);
	fd = sp_net_connect("localhost", port, 2.0);
	SP_EXPECT(fd >= 0);
	SP_EXPECT_STR(sp_net_peer(fd, &peer_port), "127.0.0.1");
	SP_EXPECT_INT(peer_port, port);
	SP_EXPECT_STR(exchange(fd, "hello tcp"), "HELLO TCP");
	sp_thread_join(thread, NULL);

	/* Connected but never answered: the receive times out. */

	fd = sp_net_connect("127.0.0.1", port, 0.2);
	SP_EXPECT(fd >= 0);
	SP_EXPECT(sp_net_recv(fd, &byte, 1) < 0 && sp_err_is(&TimeoutError));
	SP_EXPECT_STR(sp_err_msg(), "timed out");
	sp_err_clear();
	sp_net_close(fd);

	SP_EXPECT(sp_net_accept(listener, 0.05) >= 0);
	SP_EXPECT(sp_net_accept(listener, 0.05) < 0 && sp_err_is(&TimeoutError));
	sp_err_clear();
	sp_net_close(listener);

	SP_EXPECT(!sp_net_port_open("127.0.0.1", port, 1.0) && !sp_err());
	SP_EXPECT(sp_net_connect("127.0.0.1", port, 1.0) < 0);
	SP_EXPECT(sp_err_is(&ConnectionRefusedError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 111] Connection refused");
	sp_err_clear();

	SP_EXPECT(sp_net_connect("no-such-host.invalid", 80, 1.0) < 0);
	SP_EXPECT(sp_err_is(&NetResolveError) && sp_err_is(&OSError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno -2] Name or service not known");
	sp_err_clear();
	SP_EXPECT(!sp_net_resolve("no-such-host.invalid", 0) && sp_err_is(&NetResolveError));
	sp_err_clear();

	addrs = sp_net_resolve("127.0.0.1", 0);
	SP_EXPECT(addrs && addrs->len == 1);
	SP_EXPECT_STR(sp_strv_at(addrs, 0), "127.0.0.1");
	addrs = sp_net_resolve("localhost", 80);
	SP_EXPECT(addrs && addrs->len >= 1 && sp_ip_is_loopback(sp_ip_parse(addrs->items[0])));

	unlink(path);
	SP_EXPECT(sp_net_connect_unix(path, 1.0) < 0 && sp_err_is(&FileNotFoundError));
	sp_err_clear();
	listener = sp_net_listen_unix(path, 4);
	SP_EXPECT(listener >= 0);
	SP_EXPECT(sp_net_listen_unix(path, 4) < 0 && sp_err_is(&OSError));
	sp_err_clear();
	sp_thread_create(&thread, echo_once, (void *)(intptr_t)listener);
	SP_EXPECT_STR(exchange(sp_net_connect_unix(path, 2.0), "hello unix"), "HELLO UNIX");
	sp_thread_join(thread, NULL);
	sp_net_close(listener);
	unlink(path);

	SP_EXPECT(!sp_empty(sp_net_hostname()));
	SP_EXPECT(!sp_empty(sp_net_fqdn()));
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_addresses);
	SP_RUN(test_networks);
	SP_RUN(test_sockets);

	return sp_test_report();
}
