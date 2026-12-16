/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A small threaded HTTP/1.1 server: one thread per connection, one handler
 * for every request.
 *
 * The handler is given the parsed request line and headers. It reads the
 * body itself, if it wants it, and answers through the response object:
 * either in one call (HttpdResp::send(), Httpd::reply()) or as a stream
 * (HttpdResp::begin(), HttpdResp::write(), HttpdResp::end()).
 *
 * Connections are kept alive as HTTP/1.1 asks: until either side sends
 * "Connection: close", the handler calls HttpdResp::get_close(), or a request
 * body is left unread. An HTTP/1.0 client is kept only when it asks for it.
 */

#ifndef SP_HTTPD_H
#define SP_HTTPD_H

#include <common/sp_core.h>
#include <common/sp_str.h>

class Httpd;
class HttpdReq;
class HttpdResp;

/**
 * @brief Answers one request.
 *
 * Runs in the thread of the connection, so several run at once. A handler
 * that returns with a pending error, or without having answered, makes the
 * server answer 500 and close the connection.
 *
 * @param ctx   The pointer given to Httpd::create().
 * @param req   The request.
 * @param resp  Where to answer.
 */

typedef void (*sp_httpd_handler_fn)(void *ctx, HttpdReq *req,
				    HttpdResp *resp);

/**
 * @brief Is told of every error answer the server builds.
 *
 * @param ctx      The error_ctx of the options.
 * @param method   Method of the request; NULL when it could not be parsed.
 * @param status   Status sent.
 * @param message  Its explanation, e.g. "Bad request syntax ('x')".
 */

typedef void (*sp_httpd_error_fn)(void *ctx, const char *method, int status,
				  const char *message);

typedef struct ssl_ctx_st SSL_CTX;

struct sp_httpd_conn;

/**
 * @brief Settings of a server; a zeroed structure is a plain HTTP server on
 *        an ephemeral loopback port.
 */

struct sp_httpd_opts {
	const char *host;          /**< Address to bind; NULL for "127.0.0.1". */
	int port;                  /**< 0 lets the system choose. */
	int backlog;               /**< Pending connections; 0 for the system maximum. */
	double timeout;            /**< Seconds a read or a write may wait; 0 for ever. */
	size_t max_line_bytes;     /**< Request line and each header line; 0 for 65536. */
	size_t max_headers;        /**< Header lines per request; 0 for 100. */
	size_t max_body_bytes;     /**< Cap of HttpdReq::body(); 0 for 64 MiB. */
	double close_grace;        /**< Seconds Httpd::close() waits for handlers; 0 for 5. */
	bool http10;               /**< Answer as HTTP/1.0: every connection is closed. */
	const char *server_name;   /**< Server header; NULL for a default, "" for none. */
	const char *tls_cert_file; /**< PEM certificate chain; with the key, serves HTTPS. */
	const char *tls_key_file;  /**< PEM private key. */
	sp_httpd_error_fn on_error; /**< May be NULL. */
	void *error_ctx;
};

/**
 * @brief One request, as far as its headers.
 */

class HttpdReq {
public:
	const char *method;        /**< As sent: "GET", "POST"... */
	const char *target;        /**< Request target as sent: path and query. */
	const char *path;          /**< Target before '?', percent escapes kept. */
	const char *query;         /**< Target after '?', "" when there is none. */
	const char *version;       /**< "HTTP/1.1", "HTTP/1.0" or "HTTP/0.9". */
	Strv *headers;   /**< "Name: value", in order, values trimmed. */
	const char *client_host;   /**< Address of the peer. */
	int client_port;
	struct sp_httpd_conn *conn; /**< Private. */
	int64_t body_left;         /**< Private: unread bytes of a sized body. */
	bool chunked;              /**< Private: the body is chunked and unread. */

	/**
	 * @brief A request header, whatever its case.
	 *
	 * @param name  Header name.
	 * @return The value of the first header of that name; NULL when absent.
	 */

	const char *header(const char *name) const;

	/**
	 * @brief The declared size of the request body.
	 *
	 * @return The Content-Length; -1 when there is none, -2 when it is not a
	 *         non-negative number.
	 */

	int64_t content_length() const;

	/**
	 * @brief Reads the next bytes of the request body.
	 *
	 * Never reads past the body: at most Content-Length bytes in all, or up to
	 * the last chunk of a chunked body.
	 *
	 * @param max  Most bytes wanted.
	 * @param len  Receives the number of bytes read; fewer than max at the end
	 *             of the body or when the peer went away.
	 * @return The bytes, NUL-terminated; NULL with a pending error.
	 * @exception ValueError when the chunk framing is malformed.
	 * @exception OSError when reading fails; TimeoutError when it times out.
	 */

	char *read(size_t max, size_t *len);

	/**
	 * @brief Reads the whole request body.
	 *
	 * @param len  Receives its size; may be NULL.
	 * @return The body, NUL-terminated ("" when there is none); NULL with a
	 *         pending error.
	 * @exception ValueError when the Content-Length or the chunk framing is
	 *            malformed.
	 * @exception OverflowError when the body exceeds max_body_bytes.
	 * @exception OSError when reading fails; TimeoutError when it times out.
	 */

	char *body(size_t *len);
};

/**
 * @brief The answer to one request, while it is being built.
 */

class HttpdResp {
public:
	int status;                /**< 200 until HttpdResp::get_status(). */
	const char *reason;        /**< NULL for the standard phrase. */
	Strv *headers;   /**< "Name: value", in the order they were added. */
	HttpdReq *req;  /**< Private. */
	bool head_sent;            /**< Private: status line and headers are out. */
	bool chunked;              /**< Private: the body is sent in chunks. */
	bool ended;                /**< Private: the body is complete. */
	bool close;                /**< Private: no further request on the connection. */
	bool failed;               /**< Private: a write failed, the peer is gone. */

	/**
	 * @brief Sets the status of the answer.
	 *
	 * @param status  Status code.
	 * @param reason  Reason phrase; NULL for the standard one.
	 */

	void get_status(int status, const char *reason);

	/**
	 * @brief Adds a header to the answer.
	 *
	 * "Connection: close" also closes the connection after the answer, and
	 * "Connection: keep-alive" keeps it.
	 *
	 * @param name   Header name.
	 * @param value  Its value.
	 */

	void header(const char *name, const char *value);

	/**
	 * @brief Closes the connection once this request is answered.
	 *
	 */

	void get_close();

	/**
	 * @brief Sends the whole answer: status, headers, Content-Length and body.
	 *
	 * A HEAD request gets the headers of the body, without it.
	 *
	 * @param body  Body bytes; may be NULL when len is 0.
	 * @param len   Their number.
	 * @return 0; -1 with a pending error.
	 * @exception RuntimeError when the answer was already started.
	 * @exception OSError when the peer is gone.
	 */

	int send(const void *body, size_t len);

	/**
	 * @brief Sends an error page and closes the connection.
	 *
	 * The message is also the reason phrase of the status line, and is passed
	 * to the on_error callback of the server.
	 *
	 * @param status   Status code.
	 * @param message  Short explanation; NULL for the standard phrase.
	 * @return 0; -1 with a pending error.
	 * @exception RuntimeError when the answer was already started.
	 * @exception OSError when the peer is gone.
	 */

	int error(int status, const char *message);

	/**
	 * @brief Starts a streamed answer: sends the status line and the headers.
	 *
	 * Without a Content-Length header the body is sent chunked to an HTTP/1.1
	 * client; to an older one it ends when the connection closes.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception RuntimeError when the answer was already started.
	 * @exception OSError when the peer is gone.
	 */

	int begin();

	/**
	 * @brief Sends one piece of a streamed body at once, unbuffered.
	 *
	 * Starts the answer when HttpdResp::begin() was not called.
	 *
	 * @param data  Bytes to send.
	 * @param len   Their number.
	 * @return 0; -1 with a pending error.
	 * @exception OSError when the peer is gone: the handler should stop.
	 */

	int write(const void *data, size_t len);

	/**
	 * @brief Ends a streamed body; done by the server when the handler forgets.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception OSError when the peer is gone.
	 */

	int end();
};

/**
 * @brief The server: its socket, its settings and its live connections.
 */

class Httpd {
public:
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

	/**
	 * @brief The standard reason phrase of a status.
	 *
	 * @param status  HTTP status code.
	 * @return "OK", "Not Found"...; "" for a code that has none.
	 */

	static const char *reason(int status);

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

	static Httpd *create(const struct sp_httpd_opts *opts,
				       sp_httpd_handler_fn handler, void *ctx);

	/**
	 * @brief The port the server listens on.
	 *
	 * @return The bound port, also when 0 was asked.
	 */

	int get_port() const;

	/**
	 * @brief Accepts connections in a thread of its own, and returns.
	 *
	 * @param server  The server.
	 * @return 0; -1 with a pending error.
	 * @exception RuntimeError when the thread cannot be created or the server
	 *            was already started.
	 */

	static int start(Httpd *server);

	/**
	 * @brief Accepts connections in the calling thread until Httpd::shutdown().
	 *
	 * @return 0 after a shutdown; -1 with a pending error.
	 * @exception KeyboardInterrupt on SIGINT, in the main thread.
	 * @exception OSError when the listening socket fails.
	 */

	int serve_forever();

	/**
	 * @brief Stops accepting, from another thread, and waits until the accepting
	 *        loop has ended.
	 *
	 * Requests already being answered go on. Calling it from a handler is
	 * allowed; calling it from the thread that serves would never return.
	 *
	 * @param server  The server.
	 */

	static void shutdown(Httpd *server);

	/**
	 * @brief Shuts down, closes the listening socket and ends the connections.
	 *
	 * Idle connections are closed at once; a request being answered is given
	 * close_grace seconds to finish.
	 *
	 * @param server  The server; unusable afterwards.
	 */

	static void close(Httpd *server);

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

	static int reply(HttpdResp *resp, int status, const char *content_type,
			 const char *body);
};

#endif
