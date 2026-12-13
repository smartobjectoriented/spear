/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Threaded HTTP/1.1 server: an accepting loop, one detached thread per
 * connection, request parsing and error pages in the manner of the standard
 * library's BaseHTTPRequestHandler, optional TLS on OpenSSL.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <common/sp_httpd.h>
#include <common/sp_net.h>

#define DEFAULT_SERVER_NAME "BaseHTTP/0.6"
#define DEFAULT_MAX_LINE 65536
#define DEFAULT_MAX_HEADERS 100
#define DEFAULT_MAX_BODY (64 * 1024 * 1024)
#define DEFAULT_CLOSE_GRACE 5.0
#define READ_BUFFER 65536
#define ACCEPT_POLL_MS 500

static const char error_page[] =
	"<!DOCTYPE HTML>\n"
	"<html lang=\"en\">\n"
	"    <head>\n"
	"        <meta charset=\"utf-8\">\n"
	"        <title>Error response</title>\n"
	"    </head>\n"
	"    <body>\n"
	"        <h1>Error response</h1>\n"
	"        <p>Error code: %d</p>\n"
	"        <p>Message: %s.</p>\n"
	"        <p>Error code explanation: %d - %s.</p>\n"
	"    </body>\n"
	"</html>\n";

/**
 * @brief A status code, its reason phrase and its longer explanation.
 */

struct status_text {
	int code;
	const char *phrase;
	const char *explain;
};

static const struct status_text statuses[] = {
	{ 100, "Continue", "Request received, please continue" },
	{ 101, "Switching Protocols", "Switching to new protocol; obey Upgrade header" },
	{ 102, "Processing", "" },
	{ 103, "Early Hints", "" },
	{ 200, "OK", "Request fulfilled, document follows" },
	{ 201, "Created", "Document created, URL follows" },
	{ 202, "Accepted", "Request accepted, processing continues off-line" },
	{ 203, "Non-Authoritative Information", "Request fulfilled from cache" },
	{ 204, "No Content", "Request fulfilled, nothing follows" },
	{ 205, "Reset Content", "Clear input form for further input" },
	{ 206, "Partial Content", "Partial content follows" },
	{ 207, "Multi-Status", "" },
	{ 208, "Already Reported", "" },
	{ 226, "IM Used", "" },
	{ 300, "Multiple Choices", "Object has several resources -- see URI list" },
	{ 301, "Moved Permanently", "Object moved permanently -- see URI list" },
	{ 302, "Found", "Object moved temporarily -- see URI list" },
	{ 303, "See Other", "Object moved -- see Method and URL list" },
	{ 304, "Not Modified", "Document has not changed since given time" },
	{ 305, "Use Proxy", "You must use proxy specified in Location to access this resource" },
	{ 307, "Temporary Redirect", "Object moved temporarily -- see URI list" },
	{ 308, "Permanent Redirect", "Object moved permanently -- see URI list" },
	{ 400, "Bad Request", "Bad request syntax or unsupported method" },
	{ 401, "Unauthorized", "No permission -- see authorization schemes" },
	{ 402, "Payment Required", "No payment -- see charging schemes" },
	{ 403, "Forbidden", "Request forbidden -- authorization will not help" },
	{ 404, "Not Found", "Nothing matches the given URI" },
	{ 405, "Method Not Allowed", "Specified method is invalid for this resource" },
	{ 406, "Not Acceptable", "URI not available in preferred format" },
	{ 407, "Proxy Authentication Required",
	  "You must authenticate with this proxy before proceeding" },
	{ 408, "Request Timeout", "Request timed out; try again later" },
	{ 409, "Conflict", "Request conflict" },
	{ 410, "Gone", "URI no longer exists and has been permanently removed" },
	{ 411, "Length Required", "Client must specify Content-Length" },
	{ 412, "Precondition Failed", "Precondition in headers is false" },
	{ 413, "Request Entity Too Large", "Entity is too large" },
	{ 414, "Request-URI Too Long", "URI is too long" },
	{ 415, "Unsupported Media Type", "Entity body in unsupported format" },
	{ 416, "Requested Range Not Satisfiable", "Cannot satisfy request range" },
	{ 417, "Expectation Failed", "Expect condition could not be satisfied" },
	{ 418, "I'm a Teapot", "Server refuses to brew coffee because it is a teapot." },
	{ 421, "Misdirected Request", "Server is not able to produce a response" },
	{ 422, "Unprocessable Entity", "" },
	{ 423, "Locked", "" },
	{ 424, "Failed Dependency", "" },
	{ 425, "Too Early", "" },
	{ 426, "Upgrade Required", "" },
	{ 428, "Precondition Required",
	  "The origin server requires the request to be conditional" },
	{ 429, "Too Many Requests",
	  "The user has sent too many requests in a given amount of time (\"rate limiting\")" },
	{ 431, "Request Header Fields Too Large",
	  "The server is unwilling to process the request because its header fields are "
	  "too large" },
	{ 451, "Unavailable For Legal Reasons",
	  "The server is denying access to the resource as a consequence of a legal demand" },
	{ 500, "Internal Server Error", "Server got itself in trouble" },
	{ 501, "Not Implemented", "Server does not support this operation" },
	{ 502, "Bad Gateway", "Invalid responses from another server/proxy" },
	{ 503, "Service Unavailable", "The server cannot process the request due to a high load" },
	{ 504, "Gateway Timeout", "The gateway server did not receive a timely response" },
	{ 505, "HTTP Version Not Supported", "Cannot fulfill request" },
	{ 506, "Variant Also Negotiates", "" },
	{ 507, "Insufficient Storage", "" },
	{ 508, "Loop Detected", "" },
	{ 510, "Not Extended", "" },
	{ 511, "Network Authentication Required",
	  "The client needs to authenticate to gain network access" },
};

/**
 * @brief One accepted connection, served by a thread of its own.
 */

struct sp_httpd_conn {
	struct sp_httpd *server;
	int fd;
	SSL *ssl;
	const char *peer;          /**< Address of the client. */
	int peer_port;
	char *rbuf;                /**< Bytes received and not yet consumed. */
	size_t rpos, rlen;
	bool busy;                 /**< A request is being answered. */
	bool body_bad;             /**< The body framing is unknown: close afterwards. */
	int64_t chunk_left;        /**< Bytes left in the current chunk; -1 before a size line. */
	bool chunk_crlf;           /**< A chunk's data ended: its CR LF is still to read. */
	struct sp_httpd_conn *prev, *next;
};

/**
 * @brief The server: its socket, its settings and its live connections.
 */

struct sp_httpd {
	struct sp_httpd_opts opts;
	sp_httpd_handler_fn handler;
	void *ctx;
	int fd;
	int port;
	SSL_CTX *tls;
	int wake[2];               /**< Written to stop the accepting loop's poll(). */
	pthread_mutex_t lock;
	pthread_cond_t cond;       /**< Signalled when serving or busy changes. */
	bool started;
	bool serving;
	bool stop;
	bool closed;
	int busy;                  /**< Connections answering a request. */
	struct sp_httpd_conn *conns;
};

/**
 * @brief The standard reason phrase of a status.
 *
 * @param status  HTTP status code.
 * @return "OK", "Not Found"...; "" for a code that has none.
 */

const char *sp_httpd_reason(int status)
{
	for (size_t i = 0; i < SP_ARRAY_LEN(statuses); i++)
		if (statuses[i].code == status)
			return statuses[i].phrase;

	return "";
}

/**
 * @brief The phrase and explanation of a status, as error pages show them.
 *
 * @param status  Status code.
 * @return The entry; NULL for a code the table does not know.
 */

static const struct status_text *status_lookup(int status)
{
	for (size_t i = 0; i < SP_ARRAY_LEN(statuses); i++)
		if (statuses[i].code == status)
			return &statuses[i];

	return NULL;
}

/**
 * @brief The current time as an HTTP date, in English whatever the locale.
 *
 * @return E.g. "Sun, 13 Dec 2026 10:00:00 GMT".
 */

static char *http_date(void)
{
	static const char *const days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
	static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
					      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	time_t t = time(NULL);
	struct tm tm;

	gmtime_r(&t, &tm);

	return sp_fmt("%s, %02d %s %04d %02d:%02d:%02d GMT", days[tm.tm_wday], tm.tm_mday,
		      months[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

/**
 * @brief Decodes ISO-8859-1 bytes into UTF-8 text.
 *
 * @param data  The bytes.
 * @param len   Their number.
 * @return The text.
 */

static char *latin1(const char *data, size_t len)
{
	struct sp_buf *buf = sp_buf_new();

	for (size_t i = 0; i < len; i++)
		sp_buf_addcp(buf, (unsigned char)data[i]);

	return sp_buf_str(buf);
}

/**
 * @brief Escapes &, < and > for HTML text.
 *
 * @param s  The text.
 * @return The escaped text.
 */

static char *html_escape(const char *s)
{
	struct sp_buf *buf = sp_buf_new();

	for (; *s; s++) {
		if (*s == '&')
			sp_buf_add(buf, "&amp;");
		else if (*s == '<')
			sp_buf_add(buf, "&lt;");
		else if (*s == '>')
			sp_buf_add(buf, "&gt;");
		else
			sp_buf_addc(buf, *s);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Receives bytes from a connection, through TLS when it has it.
 *
 * @param conn  The connection.
 * @param buf   Where to put them.
 * @param len   Room in buf.
 * @return The number received, 0 at the end of the stream; -1 with a
 *         pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError when the connection fails.
 */

static ssize_t conn_recv(struct sp_httpd_conn *conn, char *buf, size_t len)
{
	int n, err;

	if (!conn->ssl)
		return sp_net_recv(conn->fd, buf, len);

	errno = 0;
	n = SSL_read(conn->ssl, buf, (int)(len > INT32_MAX ? INT32_MAX : len));
	if (n > 0)
		return n;

	err = SSL_get_error(conn->ssl, n);
	if (err == SSL_ERROR_ZERO_RETURN)
		return 0;
	if (err == SSL_ERROR_WANT_READ || errno == EAGAIN || errno == EWOULDBLOCK) {
		ERR_clear_error();

		return SP_RAISE_INT(&TimeoutError, "timed out");
	}
	if (err == SSL_ERROR_SYSCALL && errno == 0) {
		ERR_clear_error();

		return 0;
	}
	ERR_clear_error();
	if (errno)
		sp_raise_errno(errno, NULL);
	else
		sp_raise(&OSError, "TLS read failed");

	return -1;
}

/**
 * @brief Sends all the bytes on a connection, through TLS when it has it.
 *
 * @param conn  The connection.
 * @param data  The bytes.
 * @param len   Their number.
 * @return 0; -1 with a pending error.
 * @exception TimeoutError "timed out".
 * @exception OSError when the peer is gone.
 */

static int conn_send(struct sp_httpd_conn *conn, const void *data, size_t len)
{
	const char *p = static_cast<const char*>(data);

	if (!conn->ssl)
		return sp_net_sendall(conn->fd, data, len);

	while (len) {
		int chunk = (int)(len > INT32_MAX ? INT32_MAX : len), n;

		errno = 0;
		n = SSL_write(conn->ssl, p, chunk);
		if (n <= 0) {
			int err = SSL_get_error(conn->ssl, n);

			ERR_clear_error();
			if (err == SSL_ERROR_WANT_WRITE || errno == EAGAIN || errno == EWOULDBLOCK)
				return SP_RAISE_INT(&TimeoutError, "timed out");
			if (errno)
				sp_raise_errno(errno, NULL);
			else
				sp_raise(&BrokenPipeError, "TLS write failed");

			return -1;
		}
		p += n;
		len -= (size_t)n;
	}

	return 0;
}

/**
 * @brief Makes sure the read buffer holds at least one byte.
 *
 * @param conn  The connection.
 * @return Bytes available, 0 at the end of the stream; -1 with a pending
 *         error.
 */

static ssize_t conn_fill(struct sp_httpd_conn *conn)
{
	ssize_t n;

	if (conn->rpos < conn->rlen)
		return (ssize_t)(conn->rlen - conn->rpos);

	conn->rpos = conn->rlen = 0;
	n = conn_recv(conn, conn->rbuf, READ_BUFFER);
	if (n > 0)
		conn->rlen = (size_t)n;

	return n;
}

/**
 * @brief Reads one line, its end included, of at most limit bytes.
 *
 * @param conn   The connection.
 * @param limit  Most bytes to read; the line is cut there.
 * @param len    Receives the number of bytes read.
 * @return The bytes (NUL-terminated), empty at the end of the stream; NULL
 *         with a pending error.
 */

static char *read_line(struct sp_httpd_conn *conn, size_t limit, size_t *len)
{
	struct sp_buf *buf = sp_buf_new();

	while (buf->len < limit) {
		ssize_t avail = conn_fill(conn);
		const char *start, *nl;
		size_t take;

		if (avail < 0)
			return NULL;
		if (avail == 0)
			break;

		start = conn->rbuf + conn->rpos;
		take = (size_t)avail < limit - buf->len ? (size_t)avail : limit - buf->len;
		nl = static_cast<const char*>(memchr(start, '\n', take));
		if (nl)
			take = (size_t)(nl - start) + 1;
		sp_buf_addn(buf, start, take);
		conn->rpos += take;
		if (nl)
			break;
	}
	*len = buf->len;

	return sp_buf_str(buf);
}

/**
 * @brief Reads raw bytes from the connection, at most max.
 *
 * @param conn  The connection.
 * @param out   Where to put them.
 * @param max   Most bytes wanted.
 * @return Bytes read, 0 at the end of the stream; -1 with a pending error.
 */

static ssize_t read_some(struct sp_httpd_conn *conn, char *out, size_t max)
{
	ssize_t avail = conn_fill(conn);
	size_t take;

	if (avail <= 0)
		return avail;

	take = (size_t)avail < max ? (size_t)avail : max;
	memcpy(out, conn->rbuf + conn->rpos, take);
	conn->rpos += take;

	return (ssize_t)take;
}

/**
 * @brief A request header, whatever its case.
 *
 * @param req   The request.
 * @param name  Header name.
 * @return The value of the first header of that name; NULL when absent.
 */

const char *sp_httpd_req_header(const struct sp_httpd_req *req, const char *name)
{
	size_t nlen = strlen(name);

	for (size_t i = 0; req->headers && i < req->headers->len; i++) {
		const char *h = req->headers->items[i];

		if (strncasecmp(h, name, nlen) == 0 && h[nlen] == ':')
			return h[nlen + 1] == ' ' ? h + nlen + 2 : h + nlen + 1;
	}

	return NULL;
}

/**
 * @brief The declared size of the request body.
 *
 * @param req  The request.
 * @return The Content-Length; -1 when there is none, -2 when it is not a
 *         non-negative number.
 */

int64_t sp_httpd_req_content_length(const struct sp_httpd_req *req)
{
	const char *cl = sp_httpd_req_header(req, "Content-Length");
	int64_t n;

	if (!cl)
		return -1;
	if (!sp_parse_int(cl, &n) || n < 0)
		return -2;

	return n;
}

/**
 * @brief Reads the size line of the next chunk, and the trailer after the
 *        last one.
 *
 * @param req  The request.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the framing is malformed.
 */

static int next_chunk(struct sp_httpd_req *req)
{
	struct sp_httpd_conn *conn = req->conn;
	size_t limit = conn->server->opts.max_line_bytes, len;
	char *line, *end;
	long long size;

	if (conn->chunk_crlf) {
		line = read_line(conn, limit + 1, &len);
		if (!line)
			return -1;
		conn->chunk_crlf = false;
	}

	line = read_line(conn, limit + 1, &len);
	if (!line)
		return -1;
	if (len > limit)
		return SP_RAISE_INT(&ValueError, "chunk size line too long");
	if (len == 0) {
		conn->body_bad = true;
		req->chunked = false;

		return 0;
	}

	if (strchr(line, ';'))
		*strchr(line, ';') = '\0';
	line = sp_strip(line);
	errno = 0;
	size = strtoll(line, &end, 16);
	if (!*line || *end || errno || size < 0) {
		conn->body_bad = true;
		req->chunked = false;

		return SP_RAISE_INT(&ValueError, "invalid chunk size: %s", sp_repr(line));
	}

	if (size == 0) {
		for (;;) {
			line = read_line(conn, limit + 1, &len);
			if (!line)
				return -1;
			if (len == 0 || strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0)
				break;
		}
		req->chunked = false;

		return 0;
	}

	conn->chunk_left = size;

	return 0;
}

/**
 * @brief Reads the next bytes of the request body.
 *
 * Never reads past the body: at most Content-Length bytes in all, or up to
 * the last chunk of a chunked body.
 *
 * @param req  The request.
 * @param max  Most bytes wanted.
 * @param len  Receives the number of bytes read; fewer than max at the end
 *             of the body or when the peer went away.
 * @return The bytes, NUL-terminated; NULL with a pending error.
 * @exception ValueError when the chunk framing is malformed.
 * @exception OSError when reading fails; TimeoutError when it times out.
 */

char *sp_httpd_req_read(struct sp_httpd_req *req, size_t max, size_t *len)
{
	struct sp_httpd_conn *conn = req->conn;
	char *out = static_cast<char*>(sp_alloc_atomic(max + 1));
	size_t got = 0;

	while (got < max) {
		size_t want;
		ssize_t n;

		if (req->chunked) {
			if (conn->chunk_left <= 0) {
				if (next_chunk(req) < 0)
					return NULL;
				continue;
			}
			want = (uint64_t)conn->chunk_left < max - got ? (size_t)conn->chunk_left
								      : max - got;
		} else if (req->body_left > 0) {
			want = (uint64_t)req->body_left < max - got ? (size_t)req->body_left
								    : max - got;
		} else {
			break;
		}

		n = read_some(conn, out + got, want);
		if (n < 0)
			return NULL;
		if (n == 0) {
			conn->body_bad = true;
			req->chunked = false;
			req->body_left = 0;
			break;
		}
		got += (size_t)n;
		if (req->chunked) {
			conn->chunk_left -= n;
			if (conn->chunk_left == 0)
				conn->chunk_crlf = true;
		} else {
			req->body_left -= n;
		}
	}
	out[got] = '\0';
	*len = got;

	return out;
}

/**
 * @brief Reads the whole request body.
 *
 * @param req  The request.
 * @param len  Receives its size; may be NULL.
 * @return The body, NUL-terminated ("" when there is none); NULL with a
 *         pending error.
 * @exception ValueError when the Content-Length or the chunk framing is
 *            malformed.
 * @exception OverflowError when the body exceeds max_body_bytes.
 * @exception OSError when reading fails; TimeoutError when it times out.
 */

char *sp_httpd_req_body(struct sp_httpd_req *req, size_t *len)
{
	size_t cap = req->conn->server->opts.max_body_bytes, n;
	int64_t cl = sp_httpd_req_content_length(req);
	struct sp_buf *buf = sp_buf_new();
	char *part;

	if (!req->chunked && cl == -2)
		return static_cast<char*>(sp_raise(&ValueError, "invalid Content-Length: %s",
				sp_repr(sp_httpd_req_header(req, "Content-Length"))));
	if (!req->chunked && req->body_left > (int64_t)cap)
		return static_cast<char*>(sp_raise(&OverflowError, "request body exceeds %zu bytes", cap));

	for (;;) {
		part = sp_httpd_req_read(req, 65536, &n);
		if (!part)
			return NULL;
		if (!n)
			break;
		if (buf->len + n > cap)
			return static_cast<char*>(sp_raise(&OverflowError, "request body exceeds %zu bytes", cap));
		sp_buf_addn(buf, part, n);
	}
	if (len)
		*len = buf->len;

	return sp_buf_str(buf);
}

/**
 * @brief Sets the status of the answer.
 *
 * @param resp    The response.
 * @param status  Status code.
 * @param reason  Reason phrase; NULL for the standard one.
 */

void sp_httpd_resp_status(struct sp_httpd_resp *resp, int status, const char *reason)
{
	resp->status = status;
	resp->reason = reason;
}

/**
 * @brief Adds a header to the answer.
 *
 * "Connection: close" also closes the connection after the answer, and
 * "Connection: keep-alive" keeps it.
 *
 * @param resp   The response.
 * @param name   Header name.
 * @param value  Its value.
 */

void sp_httpd_resp_header(struct sp_httpd_resp *resp, const char *name, const char *value)
{
	if (strcasecmp(name, "Connection") == 0) {
		if (strcasecmp(value, "close") == 0)
			resp->close = true;
		else if (strcasecmp(value, "keep-alive") == 0)
			resp->close = false;
	}
	sp_strv_push(resp->headers, sp_cat(name, ": ", value, NULL));
}

/**
 * @brief Closes the connection once this request is answered.
 *
 * @param resp  The response.
 */

void sp_httpd_resp_close(struct sp_httpd_resp *resp)
{
	resp->close = true;
}

/**
 * @brief Finds a header the handler added to the answer.
 *
 * @param resp  The response.
 * @param name  Header name, any case.
 * @return Its value; NULL when absent.
 */

static const char *resp_header_get(const struct sp_httpd_resp *resp, const char *name)
{
	size_t nlen = strlen(name);

	for (size_t i = 0; i < resp->headers->len; i++) {
		const char *h = resp->headers->items[i];

		if (strncasecmp(h, name, nlen) == 0 && h[nlen] == ':')
			return h[nlen + 1] == ' ' ? h + nlen + 2 : h + nlen + 1;
	}

	return NULL;
}

/**
 * @brief Tells whether the answer may carry a body.
 *
 * @param resp  The response.
 * @return false for HEAD, 1xx, 204 and 304.
 */

static bool body_allowed(const struct sp_httpd_resp *resp)
{
	return strcmp(resp->req->method, "HEAD") != 0 && resp->status >= 200 &&
	       resp->status != 204 && resp->status != 304;
}

/**
 * @brief Builds the status line and the headers, blank line included.
 *
 * A request without version (HTTP/0.9) gets no head at all.
 *
 * @param resp  The response.
 * @return The head.
 */

static struct sp_buf *build_head(struct sp_httpd_resp *resp)
{
	const struct sp_httpd_opts *opts = &resp->req->conn->server->opts;
	struct sp_buf *head = sp_buf_new();
	const char *reason = resp->reason ? resp->reason : sp_httpd_reason(resp->status);

	if (strcmp(resp->req->version, "HTTP/0.9") == 0)
		return head;

	sp_buf_addf(head, "%s %d %s\r\n", opts->http10 ? "HTTP/1.0" : "HTTP/1.1", resp->status,
		    reason);
	if (!opts->server_name || *opts->server_name)
		sp_buf_addf(head, "Server: %s\r\n", opts->server_name ? opts->server_name
								      : DEFAULT_SERVER_NAME);
	sp_buf_addf(head, "Date: %s\r\n", http_date());
	for (size_t i = 0; i < resp->headers->len; i++)
		sp_buf_addf(head, "%s\r\n", resp->headers->items[i]);

	return head;
}

/**
 * @brief Sends bytes of the answer, remembering a failure.
 *
 * @param resp  The response.
 * @param data  The bytes.
 * @param len   Their number.
 * @return 0; -1 with a pending error.
 */

static int resp_send_raw(struct sp_httpd_resp *resp, const void *data, size_t len)
{
	if (resp->failed)
		return SP_RAISE_INT(&BrokenPipeError, "the connection is closed");
	if (conn_send(resp->req->conn, data, len) < 0) {
		resp->failed = true;
		resp->close = true;

		return -1;
	}

	return 0;
}

/**
 * @brief Sends the whole answer: status, headers, Content-Length and body.
 *
 * A HEAD request gets the headers of the body, without it.
 *
 * @param resp  The response.
 * @param body  Body bytes; may be NULL when len is 0.
 * @param len   Their number.
 * @return 0; -1 with a pending error.
 * @exception RuntimeError when the answer was already started.
 * @exception OSError when the peer is gone.
 */

int sp_httpd_resp_send(struct sp_httpd_resp *resp, const void *body, size_t len)
{
	struct sp_buf *head;

	if (resp->head_sent)
		return SP_RAISE_INT(&RuntimeError, "the answer was already started");

	if (!resp_header_get(resp, "Content-Length"))
		sp_httpd_resp_header(resp, "Content-Length", sp_fmt("%zu", len));
	head = build_head(resp);
	if (strcmp(resp->req->version, "HTTP/0.9") != 0)
		sp_buf_add(head, "\r\n");
	if (len && strcmp(resp->req->method, "HEAD") != 0)
		sp_buf_addn(head, static_cast<const char*>(body), len);
	resp->head_sent = true;
	resp->ended = true;

	return resp_send_raw(resp, head->data, head->len);
}

/**
 * @brief Status, Content-Type and body in one call.
 *
 * @param resp          The response.
 * @param status        Status code.
 * @param content_type  Content-Type; NULL sends none.
 * @param body          Body text; NULL for an empty one.
 * @return 0; -1 with a pending error.
 * @exception RuntimeError when the answer was already started.
 * @exception OSError when the peer is gone.
 */

int sp_httpd_reply(struct sp_httpd_resp *resp, int status, const char *content_type,
		   const char *body)
{
	sp_httpd_resp_status(resp, status, NULL);
	if (content_type)
		sp_httpd_resp_header(resp, "Content-Type", content_type);

	return sp_httpd_resp_send(resp, body, body ? strlen(body) : 0);
}

/**
 * @brief Sends an error page with an explanation, and closes the connection.
 *
 * @param resp     The response.
 * @param status   Status code.
 * @param message  Reason phrase and message; NULL for the standard phrase.
 * @param explain  Explanation; NULL for the standard one.
 * @return 0; -1 with a pending error.
 */

static int send_error(struct sp_httpd_resp *resp, int status, const char *message,
		      const char *explain)
{
	const struct sp_httpd_opts *opts = &resp->req->conn->server->opts;
	const struct status_text *known = status_lookup(status);
	char *body = NULL;
	struct sp_buf *head;

	if (resp->head_sent)
		return SP_RAISE_INT(&RuntimeError, "the answer was already started");

	if (!message)
		message = known ? known->phrase : "???";
	if (!explain)
		explain = known ? known->explain : "???";

	if (opts->on_error)
		opts->on_error(opts->error_ctx, resp->req->method, status, message);

	resp->status = status;
	resp->reason = message;
	sp_httpd_resp_header(resp, "Connection", "close");
	if (status >= 200 && status != 204 && status != 205 && status != 304) {
		body = sp_fmt(error_page, status, html_escape(message), status,
			      html_escape(explain));
		sp_httpd_resp_header(resp, "Content-Type", "text/html;charset=utf-8");
		sp_httpd_resp_header(resp, "Content-Length", sp_fmt("%zu", strlen(body)));
	}
	head = build_head(resp);
	if (strcmp(resp->req->version, "HTTP/0.9") != 0)
		sp_buf_add(head, "\r\n");
	if (body && (!resp->req->method || strcmp(resp->req->method, "HEAD") != 0))
		sp_buf_add(head, body);
	resp->head_sent = true;
	resp->ended = true;
	resp->close = true;

	return resp_send_raw(resp, head->data, head->len);
}

/**
 * @brief Sends an error page and closes the connection.
 *
 * The message is also the reason phrase of the status line, and is passed
 * to the on_error callback of the server.
 *
 * @param resp     The response.
 * @param status   Status code.
 * @param message  Short explanation; NULL for the standard phrase.
 * @return 0; -1 with a pending error.
 * @exception RuntimeError when the answer was already started.
 * @exception OSError when the peer is gone.
 */

int sp_httpd_resp_error(struct sp_httpd_resp *resp, int status, const char *message)
{
	return send_error(resp, status, message, NULL);
}

/**
 * @brief Starts a streamed answer: sends the status line and the headers.
 *
 * Without a Content-Length header the body is sent chunked to an HTTP/1.1
 * client; to an older one it ends when the connection closes.
 *
 * @param resp  The response.
 * @return 0; -1 with a pending error.
 * @exception RuntimeError when the answer was already started.
 * @exception OSError when the peer is gone.
 */

int sp_httpd_resp_begin(struct sp_httpd_resp *resp)
{
	struct sp_buf *head;
	bool old_client = strcmp(resp->req->version, "HTTP/1.1") < 0 ||
			  resp->req->conn->server->opts.http10;

	if (resp->head_sent)
		return SP_RAISE_INT(&RuntimeError, "the answer was already started");

	if (body_allowed(resp) && !resp_header_get(resp, "Content-Length")) {
		if (old_client)
			resp->close = true;
		else if (!resp_header_get(resp, "Transfer-Encoding"))
			sp_httpd_resp_header(resp, "Transfer-Encoding", "chunked");
		resp->chunked = !old_client;
	}
	head = build_head(resp);
	if (strcmp(resp->req->version, "HTTP/0.9") != 0)
		sp_buf_add(head, "\r\n");
	resp->head_sent = true;

	return resp_send_raw(resp, head->data, head->len);
}

/**
 * @brief Sends one piece of a streamed body at once, unbuffered.
 *
 * Starts the answer when sp_httpd_resp_begin() was not called.
 *
 * @param resp  The response.
 * @param data  Bytes to send.
 * @param len   Their number.
 * @return 0; -1 with a pending error.
 * @exception OSError when the peer is gone: the handler should stop.
 */

int sp_httpd_resp_write(struct sp_httpd_resp *resp, const void *data, size_t len)
{
	if (!resp->head_sent && sp_httpd_resp_begin(resp) < 0)
		return -1;
	if (resp->ended)
		return SP_RAISE_INT(&RuntimeError, "the answer is complete");
	if (!len || !body_allowed(resp))
		return 0;

	if (resp->chunked) {
		char *size = sp_fmt("%zx\r\n", len);

		if (resp_send_raw(resp, size, strlen(size)) < 0 ||
		    resp_send_raw(resp, data, len) < 0)
			return -1;

		return resp_send_raw(resp, "\r\n", 2);
	}

	return resp_send_raw(resp, data, len);
}

/**
 * @brief Ends a streamed body; done by the server when the handler forgets.
 *
 * @param resp  The response.
 * @return 0; -1 with a pending error.
 * @exception OSError when the peer is gone.
 */

int sp_httpd_resp_end(struct sp_httpd_resp *resp)
{
	if (!resp->head_sent && sp_httpd_resp_begin(resp) < 0)
		return -1;
	if (resp->ended)
		return 0;
	resp->ended = true;
	if (resp->chunked)
		return resp_send_raw(resp, "0\r\n\r\n", 5);

	return 0;
}

/**
 * @brief Parses the request line, as BaseHTTPRequestHandler does.
 *
 * @param req    The request, filled in.
 * @param resp   Where an error is answered.
 * @param line   The request line, decoded, without its end.
 * @param close  Receives whether the connection closes after the answer.
 * @return true when the request may be served; false when an error was
 *         answered or the line was empty.
 */

static bool parse_request_line(struct sp_httpd_req *req, struct sp_httpd_resp *resp,
			       const char *line, bool *close)
{
	const struct sp_httpd_opts *opts = &req->conn->server->opts;
	struct sp_strv *words = sp_split(line, NULL);
	const char *path;

	*close = true;
	if (!words->len)
		return false;

	if (words->len >= 3) {
		const char *version = words->items[words->len - 1];
		struct sp_strv *parts = NULL;
		bool ok = sp_startswith(version, "HTTP/");
		int64_t major = 0, minor = 0;

		if (ok) {
			parts = sp_split(version + 5, ".");
			ok = parts->len == 2;
		}
		for (size_t i = 0; ok && i < 2; i++)
			ok = sp_isdigit(parts->items[i]) && strlen(parts->items[i]) <= 10;
		if (ok) {
			major = sp_to_int(parts->items[0]);
			minor = sp_to_int(parts->items[1]);
		} else {
			send_error(resp, 400, sp_fmt("Bad request version (%s)", sp_repr(version)),
				   NULL);

			return false;
		}
		if ((major > 1 || (major == 1 && minor >= 1)) && !opts->http10)
			*close = false;
		if (major >= 2) {
			send_error(resp, 505, sp_fmt("Invalid HTTP version (%s)", version + 5),
				   NULL);

			return false;
		}
		req->version = version;
	}

	if (words->len < 2 || words->len > 3) {
		send_error(resp, 400, sp_fmt("Bad request syntax (%s)", sp_repr(line)), NULL);

		return false;
	}

	req->method = words->items[0];
	path = words->items[1];
	if (words->len == 2) {
		*close = true;
		if (strcmp(req->method, "GET") != 0) {
			send_error(resp, 400,
				   sp_fmt("Bad HTTP/0.9 request type (%s)", sp_repr(req->method)),
				   NULL);

			return false;
		}
	}
	if (sp_startswith(path, "//"))
		path = sp_cat("/", sp_lstrip_chars(path, "/"), NULL);
	req->target = path;

	return true;
}

/**
 * @brief Reads the header lines up to the blank line.
 *
 * @param req   The request, whose headers are filled in.
 * @param resp  Where an error is answered.
 * @return 1 when read; 0 when an error was answered; -1 with a pending
 *         error when reading failed.
 */

static int read_headers(struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	const struct sp_httpd_opts *opts = &req->conn->server->opts;
	size_t count = 0, len;

	for (;;) {
		char *raw = read_line(req->conn, opts->max_line_bytes + 1, &len), *line;
		char *name, *value;

		if (!raw)
			return -1;
		if (len > opts->max_line_bytes) {
			send_error(resp, 431, "Line too long",
				   sp_fmt("got more than %zu bytes when reading header line",
					  opts->max_line_bytes));

			return 0;
		}
		if (++count > opts->max_headers) {
			send_error(resp, 431, "Too many headers",
				   sp_fmt("got more than %zu headers", opts->max_headers));

			return 0;
		}
		if (len == 0 || strcmp(raw, "\r\n") == 0 || strcmp(raw, "\n") == 0)
			return 1;

		line = latin1(raw, len);
		line = sp_rstrip_chars(line, "\r\n");
		if ((*line == ' ' || *line == '\t') && req->headers->len) {
			size_t last = req->headers->len - 1;

			req->headers->items[last] = sp_cat(req->headers->items[last], " ",
							   sp_strip(line), NULL);
		} else if (sp_partition(line, ":", &name, &value)) {
			sp_strv_push(req->headers, sp_cat(name, ": ", sp_strip(value), NULL));
		}
	}
}

/**
 * @brief Decides how the request body is framed.
 *
 * @param req  The request, headers read.
 */

static void body_framing(struct sp_httpd_req *req)
{
	const char *te = sp_httpd_req_header(req, "Transfer-Encoding");
	int64_t cl;

	req->conn->chunk_left = 0;
	req->conn->chunk_crlf = false;
	if (te) {
		struct sp_strv *codings = sp_split(te, ",");
		const char *last = sp_strip(codings->items[codings->len - 1]);

		if (strcasecmp(last, "chunked") == 0) {
			req->chunked = true;

			return;
		}
	}

	cl = sp_httpd_req_content_length(req);
	if (cl >= 0)
		req->body_left = cl;
	else if (cl == -2 || te)
		req->conn->body_bad = true;
}

/**
 * @brief Marks a connection busy or idle, so that sp_httpd_close() knows
 *        which ones it may cut at once.
 *
 * @param conn  The connection.
 * @param busy  The new state.
 * @return false when the server is closing and busy was asked.
 */

static bool set_busy(struct sp_httpd_conn *conn, bool busy)
{
	struct sp_httpd *server = conn->server;
	bool ok = true;

	pthread_mutex_lock(&server->lock);
	if (busy && server->closed) {
		ok = false;
	} else if (conn->busy != busy) {
		conn->busy = busy;
		server->busy += busy ? 1 : -1;
		pthread_cond_broadcast(&server->cond);
	}
	pthread_mutex_unlock(&server->lock);

	return ok;
}

/**
 * @brief Reads one request, has it answered and decides whether the
 *        connection goes on.
 *
 * @param conn  The connection.
 * @return true to read another request.
 */

static bool handle_one(struct sp_httpd_conn *conn)
{
	struct sp_httpd *server = conn->server;
	struct sp_httpd_req *req = SP_NEW(struct sp_httpd_req);
	struct sp_httpd_resp *resp = SP_NEW(struct sp_httpd_resp);
	const char *expect;
	char *raw, *line, *query;
	size_t len;
	bool close;
	int rc;

	req->conn = conn;
	req->headers = sp_strv_new();
	req->version = "HTTP/0.9";
	req->client_host = conn->peer;
	req->client_port = conn->peer_port;
	resp->req = req;
	resp->status = 200;
	resp->headers = sp_strv_new();
	conn->body_bad = false;

	raw = read_line(conn, server->opts.max_line_bytes + 1, &len);
	if (!raw || len == 0) {
		sp_err_clear();

		return false;
	}
	if (!set_busy(conn, true))
		return false;

	if (len > server->opts.max_line_bytes) {
		req->version = "";
		req->method = "";
		send_error(resp, 414, NULL, NULL);
		sp_err_clear();

		return false;
	}

	line = sp_rstrip_chars(latin1(raw, len), "\r\n");
	if (!parse_request_line(req, resp, line, &close)) {
		sp_err_clear();

		return false;
	}
	resp->close = close;

	rc = read_headers(req, resp);
	if (rc <= 0) {
		sp_err_clear();

		return false;
	}

	if (sp_partition(req->target, "?", (char **)&req->path, &query))
		req->query = query;
	else
		req->query = "";

	line = (char *)sp_httpd_req_header(req, "Connection");
	if (line && strcasecmp(line, "close") == 0)
		resp->close = true;
	else if (line && strcasecmp(line, "keep-alive") == 0 && !server->opts.http10)
		resp->close = false;

	body_framing(req);

	expect = sp_httpd_req_header(req, "Expect");
	if (expect && strcasecmp(expect, "100-continue") == 0 && !server->opts.http10 &&
	    strcmp(req->version, "HTTP/1.1") >= 0) {
		static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";

		if (conn_send(conn, cont, sizeof(cont) - 1) < 0) {
			sp_err_clear();

			return false;
		}
	}

	server->handler(server->ctx, req, resp);

	if (sp_err()) {
		sp_err_clear();
		if (!resp->head_sent)
			send_error(resp, 500, NULL, NULL);
		resp->close = true;
	} else if (!resp->head_sent) {
		send_error(resp, 500, NULL, NULL);
	} else if (!resp->ended) {
		sp_httpd_resp_end(resp);
	}
	sp_err_clear();

	if (req->body_left > 0 || req->chunked || conn->body_bad || resp->failed)
		resp->close = true;

	return !resp->close;
}

/**
 * @brief Removes a connection from the server's list.
 *
 * @param conn  The connection.
 */

static void unregister(struct sp_httpd_conn *conn)
{
	struct sp_httpd *server = conn->server;

	pthread_mutex_lock(&server->lock);
	if (conn->busy) {
		conn->busy = false;
		server->busy--;
	}
	if (conn->prev)
		conn->prev->next = conn->next;
	else if (server->conns == conn)
		server->conns = conn->next;
	if (conn->next)
		conn->next->prev = conn->prev;
	conn->prev = conn->next = NULL;
	pthread_cond_broadcast(&server->cond);
	pthread_mutex_unlock(&server->lock);
}

/**
 * @brief Body of a connection's thread: handshake, then requests until the
 *        connection closes.
 *
 * @param arg  The connection.
 * @return NULL.
 */

static void *conn_main(void *arg)
{
	struct sp_httpd_conn *conn = static_cast<sp_httpd_conn*>(arg);
	struct sp_httpd *server = conn->server;
	bool ok = true;

	if (server->opts.timeout > 0 && sp_net_set_timeout(conn->fd, server->opts.timeout) < 0)
		ok = false;

	if (ok && server->tls) {
		conn->ssl = SSL_new(server->tls);
		ok = conn->ssl && SSL_set_fd(conn->ssl, conn->fd) == 1 &&
		     SSL_accept(conn->ssl) == 1;
		ERR_clear_error();
	}

	while (ok && handle_one(conn)) {
		set_busy(conn, false);
		pthread_mutex_lock(&server->lock);
		ok = !server->closed;
		pthread_mutex_unlock(&server->lock);
	}
	sp_err_clear();

	unregister(conn);
	if (conn->ssl) {
		SSL_shutdown(conn->ssl);
		SSL_free(conn->ssl);
		ERR_clear_error();
	}
	close(conn->fd);

	return NULL;
}

/**
 * @brief Starts serving an accepted connection in a new thread.
 *
 * @param server  The server.
 * @param fd      The accepted socket.
 */

static void spawn(struct sp_httpd *server, int fd)
{
	struct sp_httpd_conn *conn = SP_NEW(struct sp_httpd_conn);
	unsigned long thread;

	conn->server = server;
	conn->fd = fd;
	conn->rbuf = static_cast<char*>(sp_alloc_atomic(READ_BUFFER));
	conn->peer = sp_net_peer(fd, &conn->peer_port);
	if (!conn->peer) {
		sp_err_clear();
		conn->peer = "";
	}

	pthread_mutex_lock(&server->lock);
	if (server->closed) {
		pthread_mutex_unlock(&server->lock);
		close(fd);

		return;
	}
	conn->next = server->conns;
	if (server->conns)
		server->conns->prev = conn;
	server->conns = conn;
	pthread_mutex_unlock(&server->lock);

	if (sp_thread_create(&thread, conn_main, conn) != 0) {
		unregister(conn);
		close(fd);

		return;
	}
	sp_thread_detach(thread);
}

/**
 * @brief The accepting loop, until sp_httpd_shutdown().
 *
 * serving is already set by the caller; it is cleared on the way out.
 *
 * @param server  The server.
 * @return 0; -1 with a pending error.
 */

static int serve_loop(struct sp_httpd *server)
{
	int rc = 0;

	for (;;) {
		struct pollfd fds[2] = {
			{ .fd = server->fd, .events = POLLIN },
			{ .fd = server->wake[0], .events = POLLIN },
		};
		bool stop;
		int n = poll(fds, 2, ACCEPT_POLL_MS);

		pthread_mutex_lock(&server->lock);
		stop = server->stop;
		pthread_mutex_unlock(&server->lock);
		if (stop)
			break;

		if (n < 0 && errno != EINTR) {
			sp_raise_errno(errno, NULL);
			rc = -1;
			break;
		}
		if (sp_net_check_interrupt() < 0) {
			rc = -1;
			break;
		}
		if (n <= 0)
			continue;

		if (fds[1].revents & POLLIN) {
			char drain[64];

			while (read(server->wake[0], drain, sizeof(drain)) > 0)
				;
		}
		if (fds[0].revents & POLLIN) {
			int fd = accept4(server->fd, NULL, NULL, SOCK_CLOEXEC);

			if (fd >= 0) {
				spawn(server, fd);
			} else if (errno == EMFILE || errno == ENFILE) {
				usleep(100000);
			} else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR &&
				   errno != ECONNABORTED && errno != EPROTO) {
				sp_raise_errno(errno, NULL);
				rc = -1;
				break;
			}
		}
	}

	pthread_mutex_lock(&server->lock);
	server->serving = false;
	server->stop = false;
	pthread_cond_broadcast(&server->cond);
	pthread_mutex_unlock(&server->lock);

	return rc;
}

/**
 * @brief Raises ValueError with OpenSSL's last error.
 *
 * @param what  What failed.
 * @return NULL, always.
 */

static void *raise_tls(const char *what)
{
	char msg[256] = "";
	unsigned long err = ERR_get_error();

	if (err)
		ERR_error_string_n(err, msg, sizeof(msg));
	ERR_clear_error();

	return sp_raise(&ValueError, "%s: %s", what, msg);
}

/**
 * @brief Creates a server and binds its socket; nothing is accepted yet.
 *
 * @param opts     Settings, copied; NULL for the defaults.
 * @param handler  Answers every request.
 * @param ctx      Passed to the handler.
 * @return The server; NULL with a pending error.
 * @exception OSError when the address cannot be bound.
 * @exception ValueError when the certificate or the key cannot be loaded.
 */

struct sp_httpd *sp_httpd_new(const struct sp_httpd_opts *opts, sp_httpd_handler_fn handler,
			      void *ctx)
{
	struct sp_httpd *server = SP_NEW(struct sp_httpd);
	pthread_condattr_t attr;
	int flags;

	if (opts)
		server->opts = *opts;
	if (!server->opts.host)
		server->opts.host = "127.0.0.1";
	if (!server->opts.max_line_bytes)
		server->opts.max_line_bytes = DEFAULT_MAX_LINE;
	if (!server->opts.max_headers)
		server->opts.max_headers = DEFAULT_MAX_HEADERS;
	if (!server->opts.max_body_bytes)
		server->opts.max_body_bytes = DEFAULT_MAX_BODY;
	if (server->opts.close_grace <= 0)
		server->opts.close_grace = DEFAULT_CLOSE_GRACE;
	server->handler = handler;
	server->ctx = ctx;
	server->wake[0] = server->wake[1] = -1;

	if (server->opts.tls_cert_file || server->opts.tls_key_file) {
		server->tls = SSL_CTX_new(TLS_server_method());
		if (!server->tls)
			return static_cast<sp_httpd*>(raise_tls("cannot create the TLS context"));
		SSL_CTX_set_min_proto_version(server->tls, TLS1_2_VERSION);
		SSL_CTX_set_options(server->tls, SSL_OP_IGNORE_UNEXPECTED_EOF);
		if (SSL_CTX_use_certificate_chain_file(server->tls,
						       sp_or(server->opts.tls_cert_file, "")) != 1)
			return static_cast<sp_httpd*>(raise_tls("cannot load the certificate"));
		if (SSL_CTX_use_PrivateKey_file(server->tls, sp_or(server->opts.tls_key_file, ""),
						SSL_FILETYPE_PEM) != 1)
			return static_cast<sp_httpd*>(raise_tls("cannot load the private key"));
		if (SSL_CTX_check_private_key(server->tls) != 1)
			return static_cast<sp_httpd*>(raise_tls("the private key does not match the certificate"));
	}

	server->fd = sp_net_listen(server->opts.host, server->opts.port, server->opts.backlog);
	if (server->fd < 0)
		return NULL;
	server->port = sp_net_local_port(server->fd);
	if (server->port < 0) {
		close(server->fd);

		return NULL;
	}
	flags = fcntl(server->fd, F_GETFL);
	fcntl(server->fd, F_SETFL, flags | O_NONBLOCK);

	if (pipe2(server->wake, O_CLOEXEC | O_NONBLOCK) < 0) {
		sp_raise_errno(errno, NULL);
		close(server->fd);

		return NULL;
	}

	pthread_mutex_init(&server->lock, NULL);
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&server->cond, &attr);
	pthread_condattr_destroy(&attr);

	return server;
}

/**
 * @brief The port the server listens on.
 *
 * @param server  The server.
 * @return The bound port, also when 0 was asked.
 */

int sp_httpd_port(const struct sp_httpd *server)
{
	return server->port;
}

/**
 * @brief Body of the thread sp_httpd_start() creates.
 *
 * @param arg  The server.
 * @return NULL.
 */

static void *accept_main(void *arg)
{
	serve_loop(static_cast<sp_httpd*>(arg));
	sp_err_clear();

	return NULL;
}

/**
 * @brief Claims the accepting role for the caller.
 *
 * @param server  The server.
 * @return 0; -1 with a pending error.
 */

static int claim_serving(struct sp_httpd *server)
{
	int rc = 0;

	pthread_mutex_lock(&server->lock);
	if (server->closed)
		rc = SP_RAISE_INT(&RuntimeError, "the server is closed");
	else if (server->serving)
		rc = SP_RAISE_INT(&RuntimeError, "the server is already serving");
	else
		server->serving = true;
	pthread_mutex_unlock(&server->lock);

	return rc;
}

/**
 * @brief Accepts connections in a thread of its own, and returns.
 *
 * @param server  The server.
 * @return 0; -1 with a pending error.
 * @exception RuntimeError when the thread cannot be created or the server
 *            was already started.
 */

int sp_httpd_start(struct sp_httpd *server)
{
	unsigned long thread;
	int err;

	if (server->started)
		return SP_RAISE_INT(&RuntimeError, "the server was already started");
	if (claim_serving(server) < 0)
		return -1;
	server->started = true;

	err = sp_thread_create(&thread, accept_main, server);
	if (err) {
		pthread_mutex_lock(&server->lock);
		server->serving = false;
		pthread_mutex_unlock(&server->lock);

		return SP_RAISE_INT(&RuntimeError, "cannot start the server thread: %s",
				    strerror(err));
	}
	sp_thread_detach(thread);

	return 0;
}

/**
 * @brief Accepts connections in the calling thread until sp_httpd_shutdown().
 *
 * @param server  The server.
 * @return 0 after a shutdown; -1 with a pending error.
 * @exception KeyboardInterrupt on SIGINT, in the main thread.
 * @exception OSError when the listening socket fails.
 */

int sp_httpd_serve_forever(struct sp_httpd *server)
{
	if (claim_serving(server) < 0)
		return -1;

	return serve_loop(server);
}

/**
 * @brief Stops accepting, from another thread, and waits until the accepting
 *        loop has ended.
 *
 * Requests already being answered go on. Calling it from a handler is
 * allowed; calling it from the thread that serves would never return.
 *
 * @param server  The server.
 */

void sp_httpd_shutdown(struct sp_httpd *server)
{
	pthread_mutex_lock(&server->lock);
	if (server->serving) {
		server->stop = true;
		/* A full pipe wakes the loop as well, so a failed write is harmless. */

		if (write(server->wake[1], "x", 1) < 0)
			errno = 0;
		while (server->serving)
			pthread_cond_wait(&server->cond, &server->lock);
	}
	pthread_mutex_unlock(&server->lock);
}

/**
 * @brief Shuts down, closes the listening socket and ends the connections.
 *
 * Idle connections are closed at once; a request being answered is given
 * close_grace seconds to finish.
 *
 * @param server  The server; unusable afterwards.
 */

void sp_httpd_close(struct sp_httpd *server)
{
	struct timespec deadline;
	double grace = server->opts.close_grace;

	sp_httpd_shutdown(server);

	pthread_mutex_lock(&server->lock);
	if (server->closed) {
		pthread_mutex_unlock(&server->lock);

		return;
	}
	server->closed = true;
	close(server->fd);
	close(server->wake[0]);
	close(server->wake[1]);
	server->fd = server->wake[0] = server->wake[1] = -1;

	for (struct sp_httpd_conn *c = server->conns; c; c = c->next)
		if (!c->busy)
			shutdown(c->fd, SHUT_RDWR);

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec += (time_t)grace;
	deadline.tv_nsec += (long)((grace - (double)(time_t)grace) * 1e9);
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}
	while (server->busy > 0 &&
	       pthread_cond_timedwait(&server->cond, &server->lock, &deadline) != ETIMEDOUT)
		;

	for (struct sp_httpd_conn *c = server->conns; c; c = c->next)
		shutdown(c->fd, SHUT_RDWR);
	pthread_mutex_unlock(&server->lock);
}
