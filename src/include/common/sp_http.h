/* SPDX-License-Identifier: Apache-2.0 */
/*
 * HTTP(S) client on libcurl, and an incremental Server-Sent Events parser.
 *
 * One call, sp_http_request(), does a whole exchange: it sends the request,
 * follows redirects when asked, and either collects the body or hands it to
 * a callback piece by piece. A 4xx or 5xx answer is a response like any
 * other; sp_http_raise_for_status() turns it into an error. Transport
 * failures are pending errors of the HTTPError family:
 *
 *   HTTPError (OSError)
 *     HTTPConnectError      name resolution, refused or unreachable peer
 *     HTTPTimeoutError      connect, idle or total timeout
 *     HTTPTLSError          handshake or certificate failure
 *     HTTPTooLarge          body over max_bytes
 *     HTTPRedirectError     too many redirects, or a redirect that may not be followed
 *     HTTPAborted           a callback or the cancel hook stopped the transfer
 *     HTTPStatusError       raised only by sp_http_raise_for_status()
 *
 * HTTPTimeoutError derives from HTTPError, not from TimeoutError: the type
 * system has one base per type, and "every failure of this exchange" is the
 * test callers make most. Test HTTPTimeoutError to single out timeouts.
 *
 * A SIGINT during a transfer stops it with KeyboardInterrupt. Requests use
 * HTTP/1.1 and honour the proxy environment variables (http_proxy,
 * https_proxy, HTTPS_PROXY, all_proxy, no_proxy) unless told otherwise.
 * Every function is safe to call from several threads at once.
 */

#ifndef SP_HTTP_H
#define SP_HTTP_H

#include <common/sp_core.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

SP_EXC_DECLARE(HTTPError);
SP_EXC_DECLARE(HTTPConnectError);
SP_EXC_DECLARE(HTTPTimeoutError);
SP_EXC_DECLARE(HTTPTLSError);
SP_EXC_DECLARE(HTTPTooLarge);
SP_EXC_DECLARE(HTTPRedirectError);
SP_EXC_DECLARE(HTTPAborted);
SP_EXC_DECLARE(HTTPStatusError);

struct sp_http_resp;

/**
 * @brief Receives one piece of the response body.
 *
 * @param ctx   The data_ctx of the request.
 * @param data  The bytes.
 * @param len   Their number, never 0.
 * @return 0 to go on; non-zero stops the transfer. A pending error left by
 *         the callback is what sp_http_request() raises; otherwise it
 *         raises HTTPAborted.
 */

typedef int (*sp_http_data_fn)(void *ctx, const char *data, size_t len);

/**
 * @brief Is told of the status and headers of the final response, before
 *        any of its body.
 *
 * @param ctx   The response_ctx of the request.
 * @param resp  Status, reason and headers are set; the body is not.
 * @return 0 to go on; non-zero stops the transfer, as for sp_http_data_fn.
 */

typedef int (*sp_http_response_fn)(void *ctx, const struct sp_http_resp *resp);

/**
 * @brief Polled during the transfer, at least once a second.
 *
 * @param ctx  The cancel_ctx of the request.
 * @return true to stop the transfer with HTTPAborted.
 */

typedef bool (*sp_http_cancel_fn)(void *ctx);

/**
 * @brief One request. A zeroed structure with a url is a plain GET with no
 *        timeout, no redirect following and no size cap.
 */

struct sp_http_req {
	const char *method;        /**< NULL: "POST" when there is a body, else "GET". */
	const char *url;           /**< http:// or https:// URL. */
	struct sp_strv *headers;   /**< "Name: value" lines; "Name:" removes a default. */
	const void *body;          /**< Request body; NULL for none. */
	size_t body_len;           /**< Its size. */
	double timeout;            /**< Seconds for the whole exchange; 0 for none. */
	double connect_timeout;    /**< Seconds to connect (and handshake); 0 for none. */
	double read_timeout;       /**< Seconds without any byte moving; 0 for none. */
	bool follow_redirects;     /**< Follow 301, 302, 303, 307 and 308. */
	int max_redirects;         /**< Redirects followed at most; 0 for 30. */
	size_t max_bytes;          /**< Body bytes allowed; 0 for no cap. */
	bool truncate;             /**< At max_bytes stop and keep the first max_bytes. */
	bool decompress;           /**< Ask for gzip/deflate/br and decode it. */
	bool insecure;             /**< Do not verify the peer's certificate and name. */
	const char *ca_file;       /**< PEM bundle of trusted CAs; NULL for the system's. */
	const char *proxy;         /**< NULL: from the environment; "": none. */
	const char *unix_socket;   /**< Connect to this unix socket instead of the host. */
	const char *resolve_ip;    /**< Connect to this address for the URL's host. */
	sp_http_data_fn on_data;   /**< Streams the body instead of collecting it. */
	void *data_ctx;
	sp_http_response_fn on_response; /**< May be NULL. */
	void *response_ctx;
	sp_http_cancel_fn cancel;  /**< May be NULL. */
	void *cancel_ctx;
};

/**
 * @brief The response, final after redirects.
 */

struct sp_http_resp {
	int status;                /**< Status code, e.g. 200. */
	const char *reason;        /**< Reason phrase of the status line, "" when none. */
	const char *version;       /**< "HTTP/1.1"... */
	struct sp_strv *headers;   /**< "Name: value" lines as received, values trimmed. */
	char *body;                /**< NUL-terminated; "" when streamed or empty. */
	size_t body_len;           /**< Bytes in body. */
	bool truncated;            /**< The body reached max_bytes with truncate set. */
	const char *url;           /**< URL of the final response. */
	struct sp_strv *history;   /**< URLs that answered with a followed redirect. */
	double elapsed;            /**< Seconds the whole exchange took. */
};

/**
 * @brief A new request with a method and a URL; every other field zeroed.
 *
 * @param method  Method; NULL for the default.
 * @param url     URL.
 * @return The request.
 */

struct sp_http_req *sp_http_req_new(const char *method, const char *url);

/**
 * @brief Appends a "Name: value" header to a request.
 *
 * @param req    The request.
 * @param name   Header name.
 * @param value  Its value.
 */

void sp_http_req_header(struct sp_http_req *req, const char *name, const char *value);

/**
 * @brief Does one exchange.
 *
 * On a redirect that is followed, a 302 or 303 answering anything but HEAD
 * and a 301 answering a POST become a GET; the body (with its Content-Type
 * and Content-Length) is sent again only on 307 and 308; Authorization
 * headers are dropped when the host changes. A redirect without Location is
 * the final response. With resolve_ip, a redirect to another host is
 * refused.
 *
 * @param req  The request.
 * @return The response, also for a 4xx or 5xx status; NULL with a pending
 *         error.
 * @exception HTTPConnectError, HTTPTimeoutError, HTTPTLSError, HTTPTooLarge,
 *            HTTPRedirectError, HTTPAborted, HTTPError (any other failure).
 * @exception ValueError when the URL is not http(s) or the method is empty.
 * @exception KeyboardInterrupt on SIGINT, in whichever thread runs the
 *            transfer.
 */

struct sp_http_resp *sp_http_request(const struct sp_http_req *req);

/**
 * @brief GET a URL, following redirects.
 *
 * @param url      URL.
 * @param headers  "Name: value" lines; may be NULL.
 * @param timeout  Seconds for the whole exchange; 0 for none.
 * @return The response; NULL with a pending error, as sp_http_request().
 */

struct sp_http_resp *sp_http_get(const char *url, struct sp_strv *headers, double timeout);

/**
 * @brief POST a JSON document (compact UTF-8, Content-Type application/json).
 *
 * @param url      URL.
 * @param body     Document to send.
 * @param headers  More "Name: value" lines; may be NULL.
 * @param timeout  Seconds for the whole exchange; 0 for none.
 * @return The response; NULL with a pending error, as sp_http_request().
 */

struct sp_http_resp *sp_http_post_json(const char *url, const sp_val *body,
				       struct sp_strv *headers, double timeout);

/**
 * @brief A response header, whatever its case.
 *
 * @param resp  The response.
 * @param name  Header name.
 * @return The value of the first header of that name; NULL when absent.
 */

const char *sp_http_resp_header(const struct sp_http_resp *resp, const char *name);

/**
 * @brief Every value of a repeated response header, whatever its case.
 *
 * @param resp  The response.
 * @param name  Header name.
 * @return The values in order; empty when absent.
 */

struct sp_strv *sp_http_resp_header_all(const struct sp_http_resp *resp, const char *name);

/**
 * @brief The body parsed as JSON.
 *
 * @param resp  The response.
 * @return The value; NULL with a pending error.
 * @exception JSONDecodeError when the body is not JSON.
 */

sp_val *sp_http_resp_json(const struct sp_http_resp *resp);

/**
 * @brief Raises for a 4xx or 5xx status.
 *
 * The message reads "404 Client Error: Not Found for url: <url>" ("Server
 * Error" for 5xx); the payload is a dict with "status", "reason", "url" and
 * "body".
 *
 * @param resp  The response.
 * @return 0 for any other status; -1 with a pending error.
 * @exception HTTPStatusError for a status from 400 to 599.
 */

int sp_http_raise_for_status(const struct sp_http_resp *resp);

/**
 * @brief One Server-Sent Event.
 */

struct sp_sse_event {
	const char *event;         /**< "event:" field; NULL when not given. */
	const char *data;          /**< "data:" lines joined by "\n"; "" when none. */
	const char *id;            /**< Last event id seen on the stream; NULL when none. */
	int64_t retry;             /**< "retry:" field; -1 when not given. */
};

/**
 * @brief Incremental parser of an event stream: bytes in, events out.
 *
 * Lines end with CR, LF or CRLF, also when the pair is split between two
 * feeds. A blank line dispatches the event gathered so far, unless it has
 * no event name, no data, no id and no retry. The id is kept from one event
 * to the next, as the event-stream format asks.
 */

struct sp_sse {
	struct sp_buf *line;       /**< Private: the incomplete line. */
	bool last_cr;              /**< Private: the last byte fed was a CR. */
	const char *event;         /**< Private: fields of the event being read. */
	struct sp_strv *data;
	const char *id;
	int64_t retry;
	struct sp_vec *ready;      /**< Private: complete events not yet taken. */
	size_t next;               /**< Private: index of the next one to take. */
};

/**
 * @brief A new, empty parser.
 *
 * @return The parser.
 */

struct sp_sse *sp_sse_new(void);

/**
 * @brief Feeds bytes; complete events become available to sp_sse_next().
 *
 * @param sse   The parser.
 * @param data  Bytes of the stream.
 * @param len   Their number.
 */

void sp_sse_feed(struct sp_sse *sse, const char *data, size_t len);

/**
 * @brief Ends the stream: a last unterminated line is read, and an event
 *        that no blank line closed is dropped.
 *
 * @param sse  The parser.
 */

void sp_sse_finish(struct sp_sse *sse);

/**
 * @brief Takes the next complete event.
 *
 * @param sse  The parser.
 * @return The event; NULL when none is ready.
 */

struct sp_sse_event *sp_sse_next(struct sp_sse *sse);

/**
 * @brief Receives one event of a stream.
 *
 * @param ctx    The ctx given to sp_http_stream_sse().
 * @param event  The event.
 * @return 0 to go on; non-zero stops the stream, as for sp_http_data_fn.
 */

typedef int (*sp_http_sse_fn)(void *ctx, const struct sp_sse_event *event);

/**
 * @brief Does an exchange whose body is an event stream.
 *
 * Adds "Accept: text/event-stream" unless the request has an Accept
 * header. When the status is not 2xx the body is not parsed but collected
 * in resp->body (capped at max_bytes, or 1 MiB), so that the caller can
 * report the error. The request's on_data and on_response are not used.
 *
 * @param req       The request.
 * @param on_event  Called for each event, in the transfer's thread.
 * @param ctx       Passed to on_event.
 * @return The response; NULL with a pending error, as sp_http_request().
 */

struct sp_http_resp *sp_http_stream_sse(const struct sp_http_req *req, sp_http_sse_fn on_event,
					void *ctx);

#endif
