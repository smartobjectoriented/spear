/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the HTTP client and server: an sp_httpd server on an ephemeral
 * loopback port answers the client, and raw sockets check the server's
 * framing and error pages byte for byte.
 */

#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_httpd.h>
#include <common/sp_net.h>
#include <common/sp_test.h>
#include <common/sp_url.h>

static int port;
static int tls_port;

/**
 * @brief Sleeps for some seconds.
 *
 * @param seconds  How long.
 */

static void nap(double seconds)
{
	struct timespec ts = { (time_t)seconds, (long)((seconds - (time_t)seconds) * 1e9) };

	nanosleep(&ts, NULL);
}

/**
 * @brief The URL of a path on the test server.
 *
 * @param path  Path and query.
 * @return The URL.
 */

static char *url(const char *path)
{
	return sp_fmt("http://127.0.0.1:%d%s", port, path);
}

/**
 * @brief Streams an event stream whose events are split across writes, a
 *        CR LF pair included.
 *
 * @param resp  Where to answer.
 */

static void serve_sse(struct sp_httpd_resp *resp)
{
	static const char *const pieces[] = {
		"data: {\"n\":", "1}\n\n", "event: delta\r", "\ndata: two\r\n",
		"data: lines\r\nid: 7\r\n\r\n: comment\n\n", "retry: 3000\n\n",
		"data: [DONE]\n\n",
	};

	sp_httpd_resp_header(resp, "Content-Type", "text/event-stream");
	for (size_t i = 0; i < SP_ARRAY_LEN(pieces); i++) {
		if (sp_httpd_resp_write(resp, pieces[i], strlen(pieces[i])) < 0)
			return;
		nap(0.02);
	}
	sp_httpd_resp_end(resp);
}

/**
 * @brief The test server's handler: one behaviour per path.
 *
 * @param ctx   Unused.
 * @param req   The request.
 * @param resp  Where to answer.
 */

static void handler(void *ctx, struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	const char *path = req->path;
	size_t len;
	char *body;

	if (strcmp(path, "/hello") == 0) {
		sp_httpd_resp_header(resp, "X-Reply", "yes");
		sp_httpd_reply(resp, 200, "text/plain", "hello");
	} else if (strcmp(path, "/echo") == 0) {
		body = sp_httpd_req_body(req, &len);
		if (!body)
			return;
		sp_httpd_resp_header(resp, "X-Method", req->method);
		sp_httpd_resp_header(resp, "X-Length", sp_fmt("%zu", len));
		sp_httpd_resp_header(resp, "Content-Type",
				     sp_or(sp_httpd_req_header(req, "content-type"), "none"));
		sp_httpd_resp_send(resp, body, len);
	} else if (strcmp(path, "/header") == 0) {
		sp_httpd_reply(resp, 200, NULL,
			       sp_or(sp_httpd_req_header(req, req->query), "missing"));
	} else if (strcmp(path, "/method") == 0) {
		sp_httpd_reply(resp, 200, NULL, req->method);
	} else if (sp_startswith(path, "/redirect/")) {
		int64_t n = sp_to_int(path + 10);

		if (n <= 0) {
			sp_httpd_reply(resp, 200, NULL, "done");

			return;
		}
		sp_httpd_resp_header(resp, "Location", sp_fmt("/redirect/%lld", (long long)n - 1));
		sp_httpd_reply(resp, 302, NULL, "moving");
	} else if (strcmp(path, "/see-other") == 0) {
		sp_httpd_req_body(req, &len);
		sp_httpd_resp_header(resp, "Location", "/method");
		sp_httpd_reply(resp, 303, NULL, "");
	} else if (strcmp(path, "/slow") == 0) {
		nap(3);
		sp_httpd_reply(resp, 200, NULL, "late");
	} else if (strcmp(path, "/big") == 0) {
		size_t n = (size_t)sp_to_int(req->query);

		body = static_cast<char*>(sp_alloc_atomic(n + 1));
		for (size_t i = 0; i < n; i++)
			body[i] = (char)('a' + i % 26);
		sp_httpd_resp_send(resp, body, n);
	} else if (strcmp(path, "/bigstream") == 0) {
		char block[1000];

		memset(block, 'z', sizeof(block));
		for (int i = 0; i < 50; i++)
			if (sp_httpd_resp_write(resp, block, sizeof(block)) < 0)
				return;
		sp_httpd_resp_end(resp);
	} else if (strcmp(path, "/sse") == 0) {
		serve_sse(resp);
	} else if (strcmp(path, "/sse-error") == 0) {
		sp_httpd_reply(resp, 500, "application/json", "{\"error\":\"boom\"}");
	} else if (sp_startswith(path, "/status/")) {
		sp_httpd_reply(resp, (int)sp_to_int(path + 8), NULL, "status");
	} else if (strcmp(path, "/fail") == 0) {
		sp_raise(&ValueError, "handler failed");
	} else if (strcmp(path, "/silent") == 0) {
		return;
	} else {
		sp_httpd_resp_error(resp, 404, NULL);
	}
}

/**
 * @brief Sends raw bytes to the server and reads until it closes.
 *
 * @param raw  The bytes.
 * @return What the server sent.
 */

static char *raw_exchange(const char *raw)
{
	int fd = sp_net_connect("127.0.0.1", port, 5);
	char *out;

	if (fd < 0)
		return NULL;
	sp_net_sendall(fd, raw, strlen(raw));
	sp_net_shutdown_write(fd);
	out = sp_net_recv_all(fd, NULL);
	sp_net_close(fd);

	return out;
}

/**
 * @brief Removes the Date header, which changes every second.
 *
 * @param text  A raw answer.
 * @return The answer without its Date lines.
 */

static char *no_date(const char *text)
{
	struct sp_buf *buf = sp_buf_new();
	struct sp_strv *lines = sp_split(text, "\r\n");

	for (size_t i = 0; i < lines->len; i++) {
		if (sp_startswith(lines->items[i], "Date: "))
			continue;
		sp_buf_add(buf, lines->items[i]);
		if (i + 1 < lines->len)
			sp_buf_add(buf, "\r\n");
	}

	return sp_buf_str(buf);
}

/**
 * @brief GET, headers, HEAD, POST of JSON and of raw bytes.
 */

static void test_basic(void)
{
	struct sp_http_resp *r = sp_http_get(url("/hello"), NULL, 5);
	struct sp_http_req *req;
	sp_val *doc;

	SP_EXPECT(r != NULL);
	SP_EXPECT_INT(r->status, 200);
	SP_EXPECT_STR(r->reason, "OK");
	SP_EXPECT_STR(r->version, "HTTP/1.1");
	SP_EXPECT_STR(r->body, "hello");
	SP_EXPECT_INT(r->body_len, 5);
	SP_EXPECT_STR(sp_http_resp_header(r, "x-reply"), "yes");
	SP_EXPECT_STR(sp_http_resp_header(r, "Content-Type"), "text/plain");
	SP_EXPECT_STR(sp_http_resp_header(r, "Server"), "BaseHTTP/0.6");
	SP_EXPECT(sp_http_resp_header(r, "Absent") == NULL);
	SP_EXPECT_STR(r->url, url("/hello"));
	SP_EXPECT_INT(r->history->len, 0);

	req = sp_http_req_new("HEAD", url("/hello"));
	r = sp_http_request(req);
	SP_EXPECT_INT(r->status, 200);
	SP_EXPECT_INT(r->body_len, 0);
	SP_EXPECT_STR(sp_http_resp_header(r, "Content-Length"), "5");

	doc = spv_dict_of("q", spv_str("caf\xC3\xA9"), "n", spv_int(3), NULL);
	r = sp_http_post_json(url("/echo"), doc, sp_strv_of("X-Extra: 1", NULL), 5);
	SP_EXPECT_INT(r->status, 200);
	SP_EXPECT_STR(sp_http_resp_header(r, "X-Method"), "POST");
	SP_EXPECT_STR(sp_http_resp_header(r, "Content-Type"), "application/json");
	SP_EXPECT_STR(r->body, "{\"q\":\"caf\xC3\xA9\",\"n\":3}");
	SP_EXPECT(spv_eq(sp_http_resp_json(r), doc));

	req = sp_http_req_new("PUT", url("/echo"));
	req->body = "raw\0bytes";
	req->body_len = 9;
	r = sp_http_request(req);
	SP_EXPECT_STR(sp_http_resp_header(r, "X-Method"), "PUT");
	SP_EXPECT_STR(sp_http_resp_header(r, "Content-Type"), "none");
	SP_EXPECT_INT(r->body_len, 9);
	SP_EXPECT(r->body && memcmp(r->body, "raw\0bytes", 9) == 0);

	req = sp_http_req_new(NULL, url("/header?X-Custom"));
	sp_http_req_header(req, "X-Custom", "value 42");
	r = sp_http_request(req);
	SP_EXPECT_STR(r->body, "value 42");

	req = sp_http_req_new("DELETE", url("/method"));
	r = sp_http_request(req);
	SP_EXPECT_STR(r->body, "DELETE");

	r = sp_http_get(url("/status/404"), NULL, 5);
	SP_EXPECT_INT(r->status, 404);
	SP_EXPECT_STR(r->reason, "Not Found");
	SP_EXPECT_INT(sp_http_raise_for_status(r), -1);
	SP_EXPECT(sp_err_is(&HTTPStatusError) && sp_err_is(&OSError));
	SP_EXPECT_STR(sp_err_msg(), sp_cat("404 Client Error: Not Found for url: ",
					   url("/status/404"), NULL));
	SP_EXPECT_INT(spv_get_int(sp_err_payload(), "status", 0), 404);
	sp_err_clear();
	r = sp_http_get(url("/status/503"), NULL, 5);
	sp_http_raise_for_status(r);
	SP_EXPECT_STR(sp_err_msg(), sp_cat("503 Server Error: Service Unavailable for url: ",
					   url("/status/503"), NULL));
	sp_err_clear();
	SP_EXPECT_INT(sp_http_raise_for_status(sp_http_get(url("/hello"), NULL, 5)), 0);

	SP_EXPECT(sp_http_get("ftp://127.0.0.1/", NULL, 5) == NULL);
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief Redirects: followed, limited, refused, and the method change.
 */

static void test_redirects(void)
{
	struct sp_http_resp *r = sp_http_get(url("/redirect/3"), NULL, 5);
	struct sp_http_req *req;

	SP_EXPECT_INT(r->status, 200);
	SP_EXPECT_STR(r->body, "done");
	SP_EXPECT_STR(r->url, url("/redirect/0"));
	SP_EXPECT_INT(r->history->len, 3);
	SP_EXPECT_STR(sp_strv_at(r->history, 0), url("/redirect/3"));

	req = sp_http_req_new(NULL, url("/redirect/3"));
	req->follow_redirects = true;
	req->max_redirects = 2;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPRedirectError));
	SP_EXPECT_STR(sp_err_msg(), "Exceeded 2 redirects.");
	sp_err_clear();

	req = sp_http_req_new(NULL, url("/redirect/1"));
	r = sp_http_request(req);
	SP_EXPECT_INT(r->status, 302);
	SP_EXPECT_STR(sp_http_resp_header(r, "Location"), "/redirect/0");
	SP_EXPECT_STR(r->body, "moving");

	req = sp_http_req_new("POST", url("/see-other"));
	req->body = "x=1";
	req->body_len = 3;
	req->follow_redirects = true;
	r = sp_http_request(req);
	SP_EXPECT_STR(r->body, "GET");
	SP_EXPECT_STR(r->url, url("/method"));
}

/**
 * @brief Total and idle timeouts, refused connections, pinned addresses.
 */

static void test_failures(void)
{
	struct sp_http_req *req = sp_http_req_new(NULL, url("/slow"));
	int fd, dead;

	req->timeout = 0.3;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPTimeoutError) && sp_err_is(&HTTPError));
	sp_err_clear();

	req = sp_http_req_new(NULL, url("/slow"));
	req->read_timeout = 0.3;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPTimeoutError));
	SP_EXPECT_STR(sp_err_msg(), "Read timed out. (read timeout=0.3)");
	sp_err_clear();

	fd = sp_net_listen("127.0.0.1", 0, 1);
	dead = sp_net_local_port(fd);
	sp_net_close(fd);
	SP_EXPECT(sp_http_get(sp_fmt("http://127.0.0.1:%d/", dead), NULL, 5) == NULL);
	SP_EXPECT(sp_err_is(&HTTPConnectError) && sp_err_is(&OSError));
	sp_err_clear();

	req = sp_http_req_new(NULL, sp_fmt("http://pinned.invalid:%d/hello", port));
	req->resolve_ip = "127.0.0.1";
	SP_EXPECT_STR(sp_http_request(req) ? "ok" : sp_err_format(), "ok");
	sp_err_clear();
}

/**
 * @brief A data callback that counts the bytes and stops at once.
 */

static int stop_at_first(void *ctx, const char *data, size_t len)
{
	(*(size_t *)ctx) += len;

	return 1;
}

/**
 * @brief A data callback that fails with an error of its own.
 */

static int fail_with_error(void *ctx, const char *data, size_t len)
{
	sp_raise(&KeyError, "mine");

	return 1;
}

/**
 * @brief A cancel hook that always asks to stop.
 */

static bool always_cancel(void *ctx)
{
	return true;
}

/**
 * @brief Size caps, large bodies, aborting callbacks.
 */

static void test_sizes(void)
{
	struct sp_http_req *req = sp_http_req_new(NULL, url("/big?100000"));
	struct sp_http_resp *r;
	size_t seen = 0;
	char *big;
	bool same = true;

	req->max_bytes = 1000;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPTooLarge));
	sp_err_clear();

	req->truncate = true;
	r = sp_http_request(req);
	SP_EXPECT(r && r->truncated);
	SP_EXPECT_INT(r ? r->body_len : 0, 1000);
	SP_EXPECT(r && strncmp(r->body, "abcdefghijklmnopqrstuvwxyzabcd", 30) == 0);

	req = sp_http_req_new(NULL, url("/bigstream"));
	req->max_bytes = 20000;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPTooLarge));
	sp_err_clear();
	req->max_bytes = 0;
	r = sp_http_request(req);
	SP_EXPECT_INT(r->body_len, 50000);
	SP_EXPECT_STR(sp_http_resp_header(r, "Transfer-Encoding"), "chunked");

	r = sp_http_get(url("/big?3000000"), NULL, 30);
	SP_EXPECT_INT(r->body_len, 3000000);
	for (size_t i = 0; r && i < r->body_len; i++)
		same = same && r->body[i] == (char)('a' + i % 26);
	SP_EXPECT(same);

	big = static_cast<char*>(sp_alloc_atomic(5000001));
	memset(big, 'q', 5000000);
	req = sp_http_req_new("POST", url("/echo"));
	req->body = big;
	req->body_len = 5000000;
	r = sp_http_request(req);
	SP_EXPECT_STR(sp_http_resp_header(r, "X-Length"), "5000000");
	SP_EXPECT_INT(r->body_len, 5000000);

	req = sp_http_req_new(NULL, url("/big?100000"));
	req->on_data = stop_at_first;
	req->data_ctx = &seen;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPAborted));
	SP_EXPECT(seen > 0 && seen < 100000);
	sp_err_clear();

	req->on_data = fail_with_error;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();

	req = sp_http_req_new(NULL, url("/slow"));
	req->cancel = always_cancel;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPAborted));
	sp_err_clear();
}

/**
 * @brief Collects the events of a stream.
 */

static int collect_event(void *ctx, const struct sp_sse_event *ev)
{
	sp_vec_push(static_cast<struct sp_vec*>(ctx), (void *)ev);

	return 0;
}

/**
 * @brief The event-stream parser alone, then over HTTP.
 */

static void test_sse(void)
{
	static const char stream[] = "data: a\n\nevent: e\r\ndata: x\rdata: y\r\n\r\n: note\n\n"
				     "id: 5\n\ndata\n\nretry: 10\ndata: z\n\nid: bad\0id\n\n"
				     "data: unterminated\n";
	struct sp_sse *sse = sp_sse_new();
	struct sp_sse_event *ev;
	struct sp_vec *events = sp_vec_new();
	struct sp_http_req *req;
	struct sp_http_resp *r;

	for (size_t i = 0; i < sizeof(stream) - 1; i++)
		sp_sse_feed(sse, stream + i, 1);
	sp_sse_finish(sse);

	ev = sp_sse_next(sse);
	SP_EXPECT(ev && ev->event == NULL && strcmp(ev->data, "a") == 0 && ev->id == NULL);
	ev = sp_sse_next(sse);
	SP_EXPECT(ev && sp_streq(ev->event, "e") && strcmp(ev->data, "x\ny") == 0);
	ev = sp_sse_next(sse);
	SP_EXPECT(ev && sp_streq(ev->id, "5") && strcmp(ev->data, "") == 0);
	ev = sp_sse_next(sse);
	SP_EXPECT(ev && sp_streq(ev->id, "5") && strcmp(ev->data, "") == 0 && ev->retry == -1);
	ev = sp_sse_next(sse);
	SP_EXPECT(ev && strcmp(ev->data, "z") == 0 && ev->retry == 10);
	ev = sp_sse_next(sse);
	SP_EXPECT(ev && sp_streq(ev->id, "bad"));
	SP_EXPECT(sp_sse_next(sse) == NULL);

	req = sp_http_req_new(NULL, url("/sse"));
	r = sp_http_stream_sse(req, collect_event, events);
	SP_EXPECT(r && r->status == 200);
	SP_EXPECT_INT(events->len, 5);
	if (events->len == 5) {
		ev = static_cast<struct sp_sse_event*>(events->items[0]);
		SP_EXPECT_STR(ev->data, "{\"n\":1}");
		ev = static_cast<struct sp_sse_event*>(events->items[1]);
		SP_EXPECT_STR(ev->event, "delta");
		SP_EXPECT_STR(ev->data, "two\nlines");
		SP_EXPECT_STR(ev->id, "7");
		ev = static_cast<struct sp_sse_event*>(events->items[2]);
		SP_EXPECT(ev->event == NULL);
		SP_EXPECT_STR(ev->data, "");
		ev = static_cast<struct sp_sse_event*>(events->items[3]);
		SP_EXPECT_INT(ev->retry, 3000);
		SP_EXPECT_STR(ev->data, "");
		ev = static_cast<struct sp_sse_event*>(events->items[4]);
		SP_EXPECT_STR(ev->data, "[DONE]");
		SP_EXPECT_STR(ev->id, "7");
	}

	events = sp_vec_new();
	r = sp_http_stream_sse(sp_http_req_new("POST", url("/sse-error")), collect_event, events);
	SP_EXPECT_INT(r->status, 500);
	SP_EXPECT_INT(events->len, 0);
	SP_EXPECT_STR(r->body, "{\"error\":\"boom\"}");
}

/**
 * @brief The server's framing, keep-alive and error pages on raw sockets.
 */

static void test_server_raw(void)
{
	static const char page400[] =
		"<!DOCTYPE HTML>\n<html lang=\"en\">\n    <head>\n"
		"        <meta charset=\"utf-8\">\n"
		"        <title>Error response</title>\n    </head>\n    <body>\n"
		"        <h1>Error response</h1>\n        <p>Error code: 400</p>\n"
		"        <p>Message: Bad request syntax ('BADLINE').</p>\n"
		"        <p>Error code explanation: 400 - Bad request syntax or unsupported "
		"method.</p>\n    </body>\n</html>\n";
	char *out;

	SP_EXPECT_STR(raw_exchange("BADLINE\r\n\r\n"), page400);
	SP_EXPECT(sp_contains(raw_exchange("GET / HTTP/2.0\r\n\r\n"),
			      "Message: Invalid HTTP version (2.0).</p>"));
	SP_EXPECT(sp_contains(raw_exchange("POST /\r\n\r\n"),
			      "Message: Bad HTTP/0.9 request type ('POST').</p>"));

	out = no_date(raw_exchange("GET /hello HTTP/1.1\r\nHost: x\r\n\r\n"
				   "GET /method HTTP/1.1\r\nConnection: close\r\n\r\n"));
	SP_EXPECT_STR(out, "HTTP/1.1 200 OK\r\nServer: BaseHTTP/0.6\r\nX-Reply: yes\r\n"
			   "Content-Type: text/plain\r\nContent-Length: 5\r\n\r\nhello"
			   "HTTP/1.1 200 OK\r\nServer: BaseHTTP/0.6\r\nContent-Length: 3\r\n"
			   "\r\nGET");

	out = no_date(raw_exchange("GET /hello HTTP/1.0\r\n\r\nGET /method HTTP/1.0\r\n\r\n"));
	SP_EXPECT(sp_endswith(out, "\r\n\r\nhello"));

	out = no_date(raw_exchange("POST /echo HTTP/1.1\r\nTransfer-Encoding: chunked\r\n"
				   "Content-Type: text/plain\r\n\r\n"
				   "4\r\nWiki\r\n5;ext=1\r\npedia\r\n0\r\nTrailer: x\r\n\r\n"
				   "GET /method HTTP/1.1\r\nConnection: close\r\n\r\n"));
	SP_EXPECT(sp_contains(out, "X-Length: 9\r\n"));
	SP_EXPECT(sp_contains(out, "\r\n\r\nWikipedia"));
	SP_EXPECT(sp_endswith(out, "\r\n\r\nGET"));

	out = no_date(raw_exchange("POST /echo HTTP/1.1\r\nContent-Length: 2\r\n"
				   "Expect: 100-continue\r\nConnection: close\r\n\r\nok"));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n"));

	out = no_date(raw_exchange("GET /fail HTTP/1.1\r\n\r\nGET /hello HTTP/1.1\r\n\r\n"));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 500 Internal Server Error\r\n"));
	SP_EXPECT(sp_contains(out, "Connection: close\r\n"));
	SP_EXPECT(!sp_contains(out, "hello"));

	out = no_date(raw_exchange("GET /silent HTTP/1.1\r\n\r\n"));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 500 Internal Server Error\r\n"));

	out = no_date(raw_exchange("GET /nowhere HTTP/1.1\r\n\r\n"));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 404 Not Found\r\nServer: BaseHTTP/0.6\r\n"
				     "Connection: close\r\n"
				     "Content-Type: text/html;charset=utf-8\r\n"
				     "Content-Length: 330\r\n\r\n<!DOCTYPE HTML>"));
	SP_EXPECT(sp_contains(out, "<p>Error code explanation: 404 - Nothing matches the given "
				   "URI.</p>"));

	out = raw_exchange(sp_cat("GET /", sp_repeat("a", 70000), " HTTP/1.1\r\n\r\n", NULL));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 414 Request-URI Too Long\r\n"));

	out = no_date(raw_exchange("GET /hello HTTP/1.1\r\nHost: x\r\nX: 1\r\nX: 2\r\nX: 3\r\n"
				   "X: 4\r\n\r\n"));
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 200 OK"));
	SP_EXPECT_STR(sp_httpd_reason(418), "I'm a Teapot");
	SP_EXPECT_STR(sp_httpd_reason(299), "");
}

/**
 * @brief Records the error answers of a server.
 */

static void on_error(void *ctx, const char *method, int status, const char *message)
{
	sp_strv_push(static_cast<struct sp_strv*>(ctx), sp_fmt("%s %d %s", method ? method : "-", status, message));
}

/**
 * @brief A server with small limits, an error hook and a short timeout.
 */

static void test_limits(void)
{
	struct sp_strv *errors = sp_strv_new();
	struct sp_httpd_opts opts = { .timeout = 0.5, .max_headers = 3, .max_body_bytes = 10,
				      .on_error = on_error, .error_ctx = errors };
	struct sp_httpd *server = sp_httpd_new(&opts, handler, NULL);
	int saved = port;
	char *out;

	SP_EXPECT(server && sp_httpd_start(server) == 0);
	port = sp_httpd_port(server);

	out = raw_exchange("GET /hello HTTP/1.1\r\nA: 1\r\nB: 2\r\nC: 3\r\n\r\n");
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 431 Too many headers\r\n"));
	SP_EXPECT(sp_contains(out, "got more than 3 headers"));

	out = raw_exchange("POST /echo HTTP/1.1\r\nContent-Length: 11\r\n\r\n01234567890");
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 500 "));

	out = raw_exchange("POST /echo HTTP/1.1\r\nContent-Length: 3\r\n\r\n12");
	SP_EXPECT(sp_startswith(out, "HTTP/1.1 200 OK\r\n"));
	SP_EXPECT(sp_contains(out, "X-Length: 2\r\n"));

	SP_EXPECT_INT(errors->len, 2);
	SP_EXPECT_STR(sp_strv_at(errors, 0), "GET 431 Too many headers");
	SP_EXPECT_STR(sp_strv_at(errors, 1), "POST 500 Internal Server Error");

	sp_httpd_close(server);
	SP_EXPECT(!sp_net_port_open("127.0.0.1", port, 1));
	port = saved;
}

/**
 * @brief HTTPS with a self-signed certificate made by the openssl program.
 */

static void test_tls(void)
{
	char dir[] = "/tmp/sp-http-tls-XXXXXX";
	struct sp_httpd_opts opts = { 0 };
	struct sp_httpd *server;
	struct sp_http_req *req;
	struct sp_http_resp *r;
	char *cmd;

	if (!mkdtemp(dir))
		return;
	cmd = sp_fmt("openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=localhost "
		     "-keyout %s/key.pem -out %s/cert.pem >/dev/null 2>&1", dir, dir);
	if (system(cmd) != 0) {
		fprintf(stderr, "openssl not available: TLS not tested\n");

		return;
	}
	opts.tls_cert_file = sp_fmt("%s/cert.pem", dir);
	opts.tls_key_file = sp_fmt("%s/key.pem", dir);
	server = sp_httpd_new(&opts, handler, NULL);
	SP_EXPECT(server && sp_httpd_start(server) == 0);
	tls_port = sp_httpd_port(server);

	req = sp_http_req_new(NULL, sp_fmt("https://localhost:%d/hello", tls_port));
	req->timeout = 5;
	SP_EXPECT(sp_http_request(req) == NULL);
	SP_EXPECT(sp_err_is(&HTTPTLSError));
	sp_err_clear();

	req->insecure = true;
	r = sp_http_request(req);
	SP_EXPECT_STR(r ? r->body : sp_err_format(), "hello");
	sp_err_clear();

	req->insecure = false;
	req->ca_file = opts.tls_cert_file;
	r = sp_http_request(req);
	SP_EXPECT_STR(r ? r->body : sp_err_format(), "hello");
	sp_err_clear();

	sp_httpd_close(server);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test against one server.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	struct sp_httpd *server;

	sp_init();
	server = sp_httpd_new(NULL, handler, NULL);
	if (!server || sp_httpd_start(server) < 0) {
		fprintf(stderr, "cannot start the server: %s\n", sp_err_format());

		return 1;
	}
	port = sp_httpd_port(server);

	SP_RUN(test_basic);
	SP_RUN(test_redirects);
	SP_RUN(test_failures);
	SP_RUN(test_sizes);
	SP_RUN(test_sse);
	SP_RUN(test_server_raw);
	SP_RUN(test_limits);
	SP_RUN(test_tls);

	sp_httpd_shutdown(server);
	sp_httpd_close(server);

	return sp_test_report();
}
