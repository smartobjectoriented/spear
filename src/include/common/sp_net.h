/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Sockets and IP addresses: name resolution, TCP and unix-socket connections
 * with a timeout, and the parsing and classification of IPv4 and IPv6
 * addresses against the IANA special-purpose registries.
 *
 * A socket is a plain file descriptor. A timeout is in seconds and bounds
 * each operation, not their sum; zero or less means no timeout.
 */

#ifndef SP_NET_H
#define SP_NET_H

#include <common/sp_core.h>
#include <common/sp_str.h>

/* A name that does not resolve; the message is "[Errno -2] Name or service not known". */

SP_EXC_DECLARE(NetResolveError);

/**
 * @brief One IPv4 or IPv6 address.
 */

struct sp_ip {
	int version;          /**< 4 or 6. */
	uint8_t addr[16];     /**< Network order; an IPv4 address uses addr[0..3]. */
	const char *scope_id; /**< Zone of a scoped IPv6 address, else NULL. */
};

/**
 * @brief An address block: its first address and the length of its prefix.
 */

struct sp_ipnet {
	struct sp_ip address;
	int prefixlen;
};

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

struct sp_ip *sp_ip_parse(const char *text);

/**
 * @brief Tells whether a text is an address, without raising.
 *
 * @param text  Candidate; NULL is not an address.
 * @return True when sp_ip_parse() would accept it.
 */

bool sp_ip_valid(const char *text);

/**
 * @brief The canonical text of an address.
 *
 * IPv6 is lower case with its longest run of zero groups compressed, and
 * never in dotted form; the zone follows a '%'.
 *
 * @param ip  The address.
 * @return Its text.
 */

char *sp_ip_str(const struct sp_ip *ip);

/**
 * @brief Compares two addresses.
 *
 * @param a  First address.
 * @param b  Second address.
 * @return True when version, bytes and zone are the same.
 */

bool sp_ip_eq(const struct sp_ip *a, const struct sp_ip *b);

/**
 * @brief The IPv4 address carried by an IPv4-mapped IPv6 address.
 *
 * @param ip  Any address.
 * @return The embedded address when ip is in ::ffff:0:0/96, else NULL.
 */

struct sp_ip *sp_ip_ipv4_mapped(const struct sp_ip *ip);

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

bool sp_ip_is_private(const struct sp_ip *ip);

/**
 * @brief Globally reachable.
 *
 * The opposite of sp_ip_is_private(), except in 100.64.0.0/10 where both
 * are false.
 *
 * @param ip  The address.
 * @return True for an address the public internet routes.
 */

bool sp_ip_is_global(const struct sp_ip *ip);

/**
 * @brief Loopback: 127.0.0.0/8 or ::1.
 *
 * @param ip  The address.
 * @return True for a loopback address.
 */

bool sp_ip_is_loopback(const struct sp_ip *ip);

/**
 * @brief Link-local: 169.254.0.0/16 or fe80::/10.
 *
 * @param ip  The address.
 * @return True for a link-local address.
 */

bool sp_ip_is_link_local(const struct sp_ip *ip);

/**
 * @brief Site-local: fec0::/10, which RFC 3879 deprecated.
 *
 * @param ip  The address.
 * @return True for a site-local IPv6 address; never for IPv4.
 */

bool sp_ip_is_site_local(const struct sp_ip *ip);

/**
 * @brief Multicast: 224.0.0.0/4 or ff00::/8.
 *
 * @param ip  The address.
 * @return True for a multicast address.
 */

bool sp_ip_is_multicast(const struct sp_ip *ip);

/**
 * @brief Reserved by the IETF: 240.0.0.0/4, or the unassigned IPv6 blocks.
 *
 * @param ip  The address.
 * @return True for a reserved address.
 */

bool sp_ip_is_reserved(const struct sp_ip *ip);

/**
 * @brief Unspecified: 0.0.0.0 or ::.
 *
 * @param ip  The address.
 * @return True for the unspecified address.
 */

bool sp_ip_is_unspecified(const struct sp_ip *ip);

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

struct sp_ipnet *sp_ipnet_parse(const char *text, bool strict);

/**
 * @brief The text of a block, "address/prefix".
 *
 * @param net  The block.
 * @return Its text.
 */

char *sp_ipnet_str(const struct sp_ipnet *net);

/**
 * @brief Tells whether an address belongs to a block.
 *
 * @param net  The block.
 * @param ip   The address; its zone is ignored.
 * @return True when ip has the version and the prefix of net.
 */

bool sp_ipnet_contains(const struct sp_ipnet *net, const struct sp_ip *ip);

/**
 * @brief Raises KeyboardInterrupt when SIGINT arrived, in the main thread.
 *
 * Only the main thread is interrupted: in another one the flag is left for
 * it, and this returns 0.
 *
 * @return 0; -1 with a pending error.
 * @exception KeyboardInterrupt when SIGINT is pending.
 */

int sp_net_check_interrupt(void);

/**
 * @brief Resolves a host name to its addresses, in the resolver's order.
 *
 * @param host  Name or literal address.
 * @param port  Port the addresses are meant for; 0 when it does not matter.
 * @return The addresses as text, IPv6 zone included; NULL with a pending
 *         error.
 * @exception NetResolveError when the name does not resolve.
 */

struct sp_strv *sp_net_resolve(const char *host, int port);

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

int sp_net_connect(const char *host, int port, double timeout);

/**
 * @brief Connects to a unix stream socket.
 *
 * @param path     Path of the socket.
 * @param timeout  Seconds allowed, also left on the socket; <= 0 for none.
 * @return The connected socket; -1 with a pending error.
 * @exception OSError FileNotFoundError, ConnectionRefusedError and the like.
 * @exception TimeoutError "timed out".
 */

int sp_net_connect_unix(const char *path, double timeout);

/**
 * @brief Tells whether something accepts TCP connections on a port.
 *
 * @param host     Name or literal address.
 * @param port     Port.
 * @param timeout  Seconds allowed; <= 0 for none.
 * @return True when a connection was established. False otherwise, with
 *         nothing pending except a KeyboardInterrupt.
 */

bool sp_net_port_open(const char *host, int port, double timeout);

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

int sp_net_listen(const char *host, int port, int backlog);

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

int sp_net_listen_unix(const char *path, int backlog);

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

int sp_net_accept(int fd, double timeout);

/**
 * @brief The port a socket is bound to.
 *
 * @param fd  A bound TCP socket.
 * @return The port; -1 with a pending error.
 * @exception OSError when the socket has no address.
 */

int sp_net_local_port(int fd);

/**
 * @brief The address of the other end of a connection.
 *
 * @param fd    A connected socket.
 * @param port  Receives the peer's port (0 for a unix socket); may be NULL.
 * @return The peer's address as text, "" for a unix socket; NULL with a
 *         pending error.
 * @exception OSError when the socket is not connected.
 */

char *sp_net_peer(int fd, int *port);

/**
 * @brief Bounds every later send and receive on a socket.
 *
 * @param fd       The socket.
 * @param timeout  Seconds per operation; <= 0 removes the bound.
 * @return 0; -1 with a pending error.
 * @exception OSError when the option cannot be set.
 */

int sp_net_set_timeout(int fd, double timeout);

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

int sp_net_sendall(int fd, const void *data, size_t len);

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

ssize_t sp_net_recv(int fd, void *buf, size_t len);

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

char *sp_net_recv_all(int fd, size_t *len);

/**
 * @brief Tells the peer nothing more will be sent; receiving stays possible.
 *
 * @param fd  Connected socket.
 * @return 0; -1 with a pending error.
 * @exception OSError when the socket is not connected.
 */

int sp_net_shutdown_write(int fd);

/**
 * @brief Closes a socket; an fd below zero is ignored.
 *
 * @param fd  The socket.
 */

void sp_net_close(int fd);

/**
 * @brief The host name of this machine.
 *
 * @return The name the kernel holds.
 */

char *sp_net_hostname(void);

/**
 * @brief The fully qualified name of this machine.
 *
 * @return The first name the resolver gives for the host name that holds a
 *         dot; the host name itself when it knows none.
 */

char *sp_net_fqdn(void);

#endif
