/* SPDX-License-Identifier: Apache-2.0 */
/*
 * HTTP(S) client on libcurl: one easy handle per exchange, redirects
 * followed here rather than by libcurl so that each hop is checked and only
 * the final body reaches the caller. Server-Sent Events parser.
 */

#include <pthread.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>

#include <curl/curl.h>

#include <common/sp_coll.h>
#include <common/sp_http.h>
#include <common/sp_url.h>

SP_EXC_DEFINE(HTTPError, OSError);
SP_EXC_DEFINE(HTTPConnectError, HTTPError);
SP_EXC_DEFINE(HTTPTimeoutError, HTTPError);
SP_EXC_DEFINE(HTTPTLSError, HTTPError);
SP_EXC_DEFINE(HTTPTooLarge, HTTPError);
SP_EXC_DEFINE(HTTPRedirectError, HTTPError);
SP_EXC_DEFINE(HTTPAborted, HTTPError);
SP_EXC_DEFINE(HTTPStatusError, HTTPError);

#define DEFAULT_MAX_REDIRECTS 30
#define SSE_ERROR_BODY_CAP (1024 * 1024)

/**
 * @brief Why a transfer was stopped by one of our callbacks.
 */

enum abort_reason {
	ABORT_NONE,
	ABORT_TRUNCATED,           /**< max_bytes reached with truncate: not an error. */
	ABORT_TOO_LARGE,
	ABORT_CALLBACK,            /**< on_data or on_response returned non-zero. */
	ABORT_CANCEL,
	ABORT_SIGINT,
	ABORT_IDLE,                /**< read_timeout elapsed without traffic. */
};

/**
 * @brief State of one hop of an exchange, shared with the libcurl callbacks.
 */

struct xfer {
	const struct sp_http_req *req;
	struct sp_http_resp *resp;
	CURL *curl;
	struct sp_buf *body;       /**< Collected body, when not streamed. */
	size_t received;           /**< Body bytes of the final response so far. */
	bool follow;               /**< A redirect answer will be followed. */
	bool skip_body;            /**< This answer is a redirect: drop its body. */
	const char *redirect;      /**< Absolute target of that redirect. */
	enum abort_reason abort;
	double last_activity;
	curl_off_t last_dl, last_ul;
};

static pthread_once_t curl_once = PTHREAD_ONCE_INIT;

/**
 * @brief Initialises libcurl once for the process.
 */

static void curl_init_once(void)
{
	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
		sp_panic("curl_global_init failed");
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
 * @brief A new request with a method and a URL; every other field zeroed.
 *
 * @param method  Method; NULL for the default.
 * @param url     URL.
 * @return The request.
 */

struct sp_http_req *sp_http_req_new(const char *method, const char *url)
{
	struct sp_http_req *req = SP_NEW(struct sp_http_req);

	req->method = method;
	req->url = url;

	return req;
}

/**
 * @brief Appends a "Name: value" header to a request.
 *
 * @param req    The request.
 * @param name   Header name.
 * @param value  Its value.
 */

void sp_http_req_header(struct sp_http_req *req, const char *name, const char *value)
{
	if (!req->headers)
		req->headers = sp_strv_new();
	sp_strv_push(req->headers, sp_cat(name, ": ", value, NULL));
}

/**
 * @brief Finds a header in a list of "Name: value" lines.
 *
 * @param headers  The lines; may be NULL.
 * @param name     Header name, any case.
 * @param from     Index to start at.
 * @return Index of the line; -1 when absent.
 */

static ssize_t header_index(const struct sp_strv *headers, const char *name, size_t from)
{
	size_t nlen = strlen(name);

	for (size_t i = from; headers && i < headers->len; i++) {
		const char *h = headers->items[i];

		if (strncasecmp(h, name, nlen) == 0 && h[nlen] == ':')
			return (ssize_t)i;
	}

	return -1;
}

/**
 * @brief The value part of a "Name: value" line.
 *
 * @param line  The line.
 * @return The value, leading blanks skipped.
 */

static const char *header_value(const char *line)
{
	const char *p = strchr(line, ':');

	p = p ? p + 1 : line + strlen(line);
	while (*p == ' ' || *p == '\t')
		p++;

	return p;
}

/**
 * @brief A response header, whatever its case.
 *
 * @param resp  The response.
 * @param name  Header name.
 * @return The value of the first header of that name; NULL when absent.
 */

const char *sp_http_resp_header(const struct sp_http_resp *resp, const char *name)
{
	ssize_t i = header_index(resp->headers, name, 0);

	return i < 0 ? NULL : header_value(resp->headers->items[i]);
}

/**
 * @brief Every value of a repeated response header, whatever its case.
 *
 * @param resp  The response.
 * @param name  Header name.
 * @return The values in order; empty when absent.
 */

struct sp_strv *sp_http_resp_header_all(const struct sp_http_resp *resp, const char *name)
{
	struct sp_strv *out = sp_strv_new();
	ssize_t i = -1;

	while ((i = header_index(resp->headers, name, (size_t)(i + 1))) >= 0)
		sp_strv_push(out, header_value(resp->headers->items[i]));

	return out;
}

/**
 * @brief The body parsed as JSON.
 *
 * @param resp  The response.
 * @return The value; NULL with a pending error.
 * @exception JSONDecodeError when the body is not JSON.
 */

sp_val *sp_http_resp_json(const struct sp_http_resp *resp)
{
	return sp_json_loads(resp->body ? resp->body : "");
}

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

int sp_http_raise_for_status(const struct sp_http_resp *resp)
{
	const char *kind;
	sp_val *payload;

	if (resp->status >= 400 && resp->status < 500)
		kind = "Client";
	else if (resp->status >= 500 && resp->status < 600)
		kind = "Server";
	else
		return 0;

	payload = spv_dict_of("status", spv_int(resp->status), "reason", spv_str(resp->reason),
			      "url", spv_str(resp->url),
			      "body", spv_str(sp_utf8_replace(resp->body ? resp->body : "",
							      resp->body_len)),
			      NULL);
	sp_raise_with(&HTTPStatusError, payload, "%d %s Error: %s for url: %s", resp->status,
		      kind, resp->reason ? resp->reason : "", resp->url ? resp->url : "");

	return -1;
}

/**
 * @brief Strips a trailing CR LF (or either) from a header line.
 *
 * @param data  The line as libcurl hands it.
 * @param len   Its length.
 * @return The line as a string.
 */

static char *chomp(const char *data, size_t len)
{
	while (len && (data[len - 1] == '\n' || data[len - 1] == '\r'))
		len--;

	return sp_strndup(data, len);
}

/**
 * @brief Tells whether a status is a redirect this client follows.
 *
 * @param status  Status code.
 * @return true for 301, 302, 303, 307 and 308.
 */

static bool is_redirect(int status)
{
	return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/**
 * @brief Called when the headers of an answer are complete.
 *
 * Decides whether its body is the caller's, applies the size cap to the
 * announced length and tells the caller.
 *
 * @param x  The transfer.
 * @return true to go on; false to stop the transfer.
 */

static bool headers_complete(struct xfer *x)
{
	const char *cl;
	int64_t length;

	x->skip_body = x->follow && is_redirect(x->resp->status) &&
		       sp_http_resp_header(x->resp, "Location");
	if (x->skip_body)
		return true;

	cl = sp_http_resp_header(x->resp, "Content-Length");
	if (x->req->max_bytes && !x->req->truncate && cl && sp_parse_int(cl, &length) &&
	    length > (int64_t)x->req->max_bytes) {
		x->abort = ABORT_TOO_LARGE;

		return false;
	}

	if (x->req->on_response && x->req->on_response(x->req->response_ctx, x->resp)) {
		x->abort = ABORT_CALLBACK;

		return false;
	}

	return true;
}

/**
 * @brief libcurl header callback: one status line or header line at a time.
 *
 * @param data   The line, CR LF included.
 * @param size   Always 1.
 * @param n      Length of the line.
 * @param arg    The transfer.
 * @return n to go on; 0 stops the transfer.
 */

static size_t on_header(char *data, size_t size, size_t n, void *arg)
{
	struct xfer *x = static_cast<xfer*>(arg);
	struct sp_http_resp *resp = x->resp;
	size_t len = size * n;
	char *line = chomp(data, len);

	if (sp_startswith(line, "HTTP/")) {
		const char *sp = strchr(line, ' ');

		resp->headers = sp_strv_new();
		resp->version = sp ? sp_strndup(line, (size_t)(sp - line)) : line;
		resp->status = sp ? atoi(sp + 1) : 0;
		sp = sp ? strchr(sp + 1, ' ') : NULL;
		resp->reason = sp ? sp_strip(sp + 1) : "";

		return len;
	}

	if (!*line) {
		if (resp->status >= 100 && resp->status < 200)
			return len;

		return headers_complete(x) ? len : 0;
	}

	if ((*line == ' ' || *line == '\t') && resp->headers->len) {
		size_t last = resp->headers->len - 1;

		resp->headers->items[last] = sp_cat(resp->headers->items[last], " ",
						    sp_strip(line), NULL);
	} else {
		char *name, *value;

		if (sp_partition(line, ":", &name, &value))
			sp_strv_push(resp->headers, sp_cat(sp_rstrip(name), ": ", sp_strip(value),
							   NULL));
		else
			sp_strv_push(resp->headers, line);
	}

	return len;
}

/**
 * @brief libcurl write callback: one piece of the body.
 *
 * @param data  The bytes.
 * @param size  Always 1.
 * @param n     Their number.
 * @param arg   The transfer.
 * @return n to go on; anything else stops the transfer.
 */

static size_t on_write(char *data, size_t size, size_t n, void *arg)
{
	struct xfer *x = static_cast<xfer*>(arg);
	size_t len = size * n, keep = len;
	bool cap_hit = false;

	if (x->skip_body)
		return len;

	if (x->abort != ABORT_NONE)
		return 0;

	if (x->req->max_bytes && x->received + len >= x->req->max_bytes) {
		if (!x->req->truncate) {
			if (x->received + len > x->req->max_bytes) {
				x->abort = ABORT_TOO_LARGE;

				return 0;
			}
		} else {
			keep = x->req->max_bytes - x->received;
			cap_hit = true;
		}
	}

	x->received += keep;
	if (keep) {
		if (x->req->on_data) {
			if (x->req->on_data(x->req->data_ctx, data, keep)) {
				x->abort = ABORT_CALLBACK;

				return 0;
			}
		} else {
			sp_buf_addn(x->body, data, keep);
		}
	}

	if (cap_hit) {
		x->resp->truncated = true;
		x->abort = ABORT_TRUNCATED;

		return 0;
	}

	return len;
}

/**
 * @brief libcurl progress callback: interrupts, cancellation, idle timeout.
 *
 * @param arg      The transfer.
 * @param dltotal  Bytes expected down (unused).
 * @param dlnow    Bytes received so far.
 * @param ultotal  Bytes expected up (unused).
 * @param ulnow    Bytes sent so far.
 * @return 0 to go on; non-zero stops the transfer.
 */

static int on_progress(void *arg, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal,
		       curl_off_t ulnow)
{
	struct xfer *x = static_cast<xfer*>(arg);
	double now = now_s();
	curl_off_t pretransfer = 0;

	if (sp_sigint_pending()) {
		x->abort = ABORT_SIGINT;

		return 1;
	}

	if (x->req->cancel && x->req->cancel(x->req->cancel_ctx)) {
		x->abort = ABORT_CANCEL;

		return 1;
	}

	if (x->req->read_timeout <= 0)
		return 0;

	/* The read timeout starts once connected, as the connect timeout ends. */

	curl_easy_getinfo(x->curl, CURLINFO_PRETRANSFER_TIME_T, &pretransfer);
	if (!pretransfer || dlnow != x->last_dl || ulnow != x->last_ul) {
		x->last_dl = dlnow;
		x->last_ul = ulnow;
		x->last_activity = now;

		return 0;
	}

	if (now - x->last_activity > x->req->read_timeout) {
		x->abort = ABORT_IDLE;

		return 1;
	}

	return 0;
}

/**
 * @brief Raises the error of a failed curl_easy_perform().
 *
 * @param x       The transfer.
 * @param rc      libcurl's code.
 * @param errbuf  libcurl's message, maybe empty.
 * @param url     URL of the hop.
 */

static void raise_curl(struct xfer *x, CURLcode rc, const char *errbuf, const char *url)
{
	const char *msg = *errbuf ? errbuf : curl_easy_strerror(rc);
	const struct sp_exc_type *type = &HTTPError;
	sp_val *payload;

	switch (x->abort) {
	case ABORT_SIGINT:
		if (sp_check_interrupt() == 0)
			sp_raise(&KeyboardInterrupt, "%s", "");

		return;
	case ABORT_CALLBACK:
	case ABORT_CANCEL:
		if (!sp_err())
			sp_raise(&HTTPAborted, "transfer of %s aborted", url);

		return;
	case ABORT_TOO_LARGE:
		sp_raise(&HTTPTooLarge, "response body of %s exceeds %zu bytes", url,
			 x->req->max_bytes);

		return;
	case ABORT_IDLE:
		sp_raise(&HTTPTimeoutError, "Read timed out. (read timeout=%s)",
			 sp_float_repr(x->req->read_timeout));

		return;
	default:
		break;
	}

	switch (rc) {
	case CURLE_OPERATION_TIMEDOUT:
		type = &HTTPTimeoutError;
		break;
	case CURLE_COULDNT_RESOLVE_HOST:
	case CURLE_COULDNT_RESOLVE_PROXY:
	case CURLE_COULDNT_CONNECT:
		type = &HTTPConnectError;
		break;
	case CURLE_SSL_CONNECT_ERROR:
	case CURLE_PEER_FAILED_VERIFICATION:
	case CURLE_SSL_CERTPROBLEM:
	case CURLE_SSL_CIPHER:
	case CURLE_SSL_CACERT_BADFILE:
	case CURLE_SSL_ISSUER_ERROR:
	case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
	case CURLE_SSL_INVALIDCERTSTATUS:
	case CURLE_SSL_ENGINE_INITFAILED:
	case CURLE_SSL_CRL_BADFILE:
	case CURLE_USE_SSL_FAILED:
		type = &HTTPTLSError;
		break;
	case CURLE_FILESIZE_EXCEEDED:
		type = &HTTPTooLarge;
		break;
	default:
		break;
	}

	payload = spv_dict_of("url", spv_str(url), "curl_code", spv_int(rc), NULL);
	sp_raise_with(type, payload, "%s", msg);
}

/**
 * @brief Tells whether a URL is http or https.
 *
 * @param url  The URL.
 * @return true when its scheme is one of the two, any case.
 */

static bool http_scheme(const char *url)
{
	return strncasecmp(url, "http://", 7) == 0 || strncasecmp(url, "https://", 8) == 0;
}

/**
 * @brief The host and port a URL connects to.
 *
 * @param url   The URL.
 * @param port  Receives the port, the scheme's default when none is given.
 * @return The host name, lower case and without brackets; "" when none.
 */

static const char *url_host(const char *url, int *port)
{
	struct sp_url *u = sp_url_split(url);
	const char *host = sp_url_hostname(u);
	int p;

	sp_err_clear();
	p = sp_url_port(u);
	if (p <= 0 || sp_err()) {
		sp_err_clear();
		p = strncasecmp(url, "https:", 6) == 0 ? 443 : 80;
	}
	if (port)
		*port = p;

	return host ? host : "";
}

/**
 * @brief Does one hop: a single request and its answer, without following.
 *
 * @param x       The transfer, with req and resp set.
 * @param method  Method of this hop.
 * @param url     URL of this hop.
 * @param body    Whether the request body is sent.
 * @param headers Headers of this hop.
 * @param timeout Seconds left for the exchange; <= 0 for none.
 * @return 0; -1 with a pending error.
 */

static int perform(struct xfer *x, const char *method, const char *url, bool body,
		   const struct sp_strv *headers, double timeout)
{
	const struct sp_http_req *req = x->req;
	char errbuf[CURL_ERROR_SIZE] = "";
	struct curl_slist *hl = NULL, *resolve = NULL;
	CURL *curl;
	CURLcode rc;
	char *effective = NULL;

	curl = curl_easy_init();
	if (!curl)
		return SP_RAISE_INT(&HTTPError, "cannot create a transfer handle");

	x->curl = curl;
	x->abort = ABORT_NONE;
	x->received = 0;
	x->skip_body = false;
	x->redirect = NULL;
	x->last_dl = x->last_ul = 0;
	x->last_activity = now_s();
	x->body = sp_buf_new();
	x->resp->headers = sp_strv_new();
	x->resp->status = 0;
	x->resp->reason = "";
	x->resp->truncated = false;

	for (size_t i = 0; headers && i < headers->len; i++)
		hl = curl_slist_append(hl, headers->items[i]);
	hl = curl_slist_append(hl, "Expect:");
	if (body && header_index(headers, "Content-Type", 0) < 0)
		hl = curl_slist_append(hl, "Content-Type:");

	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hl);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, x);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_write);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, x);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, x);

	if (strcmp(method, "HEAD") == 0) {
		curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
	} else if (strcmp(method, "GET") == 0 && !body) {
		curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
	} else {
		if (strcmp(method, "POST") != 0 || !body)
			curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
		if (body || strcmp(method, "POST") == 0) {
			curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
					 (curl_off_t)(body ? req->body_len : 0));
			curl_easy_setopt(curl, CURLOPT_POSTFIELDS,
					 body && req->body ? (const char *)req->body : "");
		}
	}

	if (timeout > 0)
		curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)(timeout * 1000 + 0.5) ?: 1L);
	if (req->connect_timeout > 0)
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
				 (long)(req->connect_timeout * 1000 + 0.5) ?: 1L);
	if (req->decompress)
		curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	if (req->insecure) {
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
	}
	if (req->ca_file)
		curl_easy_setopt(curl, CURLOPT_CAINFO, req->ca_file);
	if (req->unix_socket)
		curl_easy_setopt(curl, CURLOPT_UNIX_SOCKET_PATH, req->unix_socket);
	if (req->resolve_ip) {
		int port;
		const char *host = url_host(url, &port);
		bool v6 = strchr(req->resolve_ip, ':') != NULL;

		resolve = curl_slist_append(NULL, sp_fmt("%s:%d:%s%s%s", host, port, v6 ? "[" : "",
							 req->resolve_ip, v6 ? "]" : ""));
		curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve);
	}
	if (req->resolve_ip || req->unix_socket)
		curl_easy_setopt(curl, CURLOPT_PROXY, "");
	else if (req->proxy)
		curl_easy_setopt(curl, CURLOPT_PROXY, req->proxy);

	rc = curl_easy_perform(curl);

	if (rc == CURLE_OK || (rc == CURLE_WRITE_ERROR && x->abort == ABORT_TRUNCATED)) {
		curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
		x->resp->url = sp_strdup(effective ? effective : url);
		if (x->follow && x->skip_body) {
			char *next = NULL;

			curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &next);
			x->redirect = next ? sp_strdup(next) : NULL;
		}
	} else {
		raise_curl(x, rc, errbuf, url);
	}

	curl_easy_cleanup(curl);
	curl_slist_free_all(hl);
	curl_slist_free_all(resolve);
	x->curl = NULL;

	return sp_err() ? -1 : 0;
}

/**
 * @brief Removes every header of a name from a list.
 *
 * @param headers  The list, changed in place.
 * @param name     Header name, any case.
 */

static void drop_header(struct sp_strv *headers, const char *name)
{
	ssize_t i;

	while ((i = header_index(headers, name, 0)) >= 0)
		sp_strv_pop(headers, i);
}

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

struct sp_http_resp *sp_http_request(const struct sp_http_req *req)
{
	struct sp_http_resp *resp = SP_NEW(struct sp_http_resp);
	struct xfer x = { .req = req, .resp = resp };
	struct sp_strv *headers = req->headers ? sp_strv_copy(req->headers) : sp_strv_new();
	double start = now_s();
	const char *method, *url = req->url;
	bool body = req->body != NULL;
	int max = req->max_redirects > 0 ? req->max_redirects : DEFAULT_MAX_REDIRECTS;

	pthread_once(&curl_once, curl_init_once);

	if (!url || !http_scheme(url))
		return static_cast<sp_http_resp*>(sp_raise(&ValueError, "unsupported URL: %s", url ? sp_repr(url) : "None"));

	method = req->method ? req->method : (body ? "POST" : "GET");
	if (!*method)
		return static_cast<sp_http_resp*>(sp_raise(&ValueError, "empty method"));

	resp->history = sp_strv_new();
	x.follow = req->follow_redirects;

	for (;;) {
		double left = 0;
		const char *next;

		if (req->timeout > 0) {
			left = req->timeout - (now_s() - start);
			if (left <= 0)
				return static_cast<sp_http_resp*>(sp_raise(&HTTPTimeoutError, "%s: timed out", url));
		}

		if (perform(&x, method, url, body, headers, left) < 0)
			return NULL;

		next = x.redirect;
		if (!x.skip_body || !next)
			break;

		if ((int)resp->history->len >= max)
			return static_cast<sp_http_resp*>(sp_raise(&HTTPRedirectError, "Exceeded %d redirects.", max));

		sp_strv_push(resp->history, url);

		if (!sp_streq(url_host(url, NULL), url_host(next, NULL))) {
			if (req->resolve_ip)
				return static_cast<sp_http_resp*>(sp_raise(&HTTPRedirectError, "%s redirects to another host "
						"than the pinned address: %s", url, next));
			drop_header(headers, "Authorization");
		}

		if ((resp->status == 303 || resp->status == 302) && strcmp(method, "HEAD") != 0)
			method = "GET";
		if (resp->status == 301 && strcmp(method, "POST") == 0)
			method = "GET";
		if (resp->status != 307 && resp->status != 308) {
			body = false;
			drop_header(headers, "Content-Type");
			drop_header(headers, "Content-Length");
		}

		if (!http_scheme(next))
			return static_cast<sp_http_resp*>(sp_raise(&HTTPRedirectError,
					"%s redirects to an unsupported URL: %s", url, next));
		url = next;
	}

	resp->body = sp_buf_str(x.body);
	resp->body_len = x.body->len;
	resp->elapsed = now_s() - start;

	return resp;
}

/**
 * @brief GET a URL, following redirects.
 *
 * @param url      URL.
 * @param headers  "Name: value" lines; may be NULL.
 * @param timeout  Seconds for the whole exchange; 0 for none.
 * @return The response; NULL with a pending error, as sp_http_request().
 */

struct sp_http_resp *sp_http_get(const char *url, struct sp_strv *headers, double timeout)
{
	struct sp_http_req *req = sp_http_req_new("GET", url);

	req->headers = headers;
	req->timeout = timeout;
	req->follow_redirects = true;

	return sp_http_request(req);
}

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
				       struct sp_strv *headers, double timeout)
{
	struct sp_http_req *req = sp_http_req_new("POST", url);
	char *text = sp_json_dumps_ex(body, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

	if (!text)
		return NULL;

	req->headers = headers ? sp_strv_copy(headers) : sp_strv_new();
	if (header_index(req->headers, "Content-Type", 0) < 0)
		sp_strv_push(req->headers, "Content-Type: application/json");
	req->body = text;
	req->body_len = strlen(text);
	req->timeout = timeout;

	return sp_http_request(req);
}

/**
 * @brief A new, empty parser.
 *
 * @return The parser.
 */

struct sp_sse *sp_sse_new(void)
{
	struct sp_sse *sse = SP_NEW(struct sp_sse);

	sse->line = sp_buf_new();
	sse->data = sp_strv_new();
	sse->retry = -1;
	sse->ready = sp_vec_new();

	return sse;
}

/**
 * @brief Interprets one complete line of an event stream.
 *
 * @param sse   The parser.
 * @param line  The line, without its end.
 */

static void sse_line(struct sp_sse *sse, const char *line)
{
	char *field, *value;
	int64_t retry;

	if (!*line) {
		struct sp_sse_event *ev;

		if (sp_empty(sse->event) && !sse->data->len && sp_empty(sse->id) &&
		    sse->retry < 0)
			return;

		ev = SP_NEW(struct sp_sse_event);
		ev->event = sse->event;
		ev->data = sp_join("\n", sse->data);
		ev->id = sse->id;
		ev->retry = sse->retry;
		sp_vec_push(sse->ready, ev);
		sse->event = NULL;
		sse->data = sp_strv_new();
		sse->retry = -1;

		return;
	}

	if (*line == ':')
		return;

	if (!sp_partition(line, ":", &field, &value)) {
		field = (char *)line;
		value = (char*)"";
	}
	if (*value == ' ')
		value++;

	if (strcmp(field, "event") == 0)
		sse->event = value;
	else if (strcmp(field, "data") == 0)
		sp_strv_push(sse->data, value);
	else if (strcmp(field, "id") == 0)
		sse->id = value;
	else if (strcmp(field, "retry") == 0 && sp_parse_int(value, &retry))
		sse->retry = retry;
}

/**
 * @brief Feeds bytes; complete events become available to sp_sse_next().
 *
 * @param sse   The parser.
 * @param data  Bytes of the stream.
 * @param len   Their number.
 */

void sp_sse_feed(struct sp_sse *sse, const char *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		char c = data[i];

		if (c == '\n' && sse->last_cr) {
			sse->last_cr = false;
			continue;
		}
		sse->last_cr = c == '\r';
		if (c == '\r' || c == '\n') {
			sse_line(sse, sp_buf_str(sse->line));
			sse->line = sp_buf_new();
		} else {
			sp_buf_addc(sse->line, c);
		}
	}
}

/**
 * @brief Ends the stream: a last unterminated line is read, and an event
 *        that no blank line closed is dropped.
 *
 * @param sse  The parser.
 */

void sp_sse_finish(struct sp_sse *sse)
{
	if (sse->line->len)
		sse_line(sse, sp_buf_str(sse->line));
	sse->line = sp_buf_new();
	sse->last_cr = false;
	sse->event = NULL;
	sse->data = sp_strv_new();
	sse->retry = -1;
}

/**
 * @brief Takes the next complete event.
 *
 * @param sse  The parser.
 * @return The event; NULL when none is ready.
 */

struct sp_sse_event *sp_sse_next(struct sp_sse *sse)
{
	if (sse->next >= sse->ready->len) {
		if (sse->next) {
			sp_vec_clear(sse->ready);
			sse->next = 0;
		}

		return NULL;
	}

	return static_cast<sp_sse_event*>(sse->ready->items[sse->next++]);
}

/**
 * @brief State of sp_http_stream_sse() shared with its callbacks.
 */

struct sse_stream {
	struct sp_sse *parser;
	sp_http_sse_fn on_event;
	void *ctx;
	bool parse;                /**< The status is 2xx: the body is the stream. */
	struct sp_buf *error_body; /**< Otherwise the body, for the caller. */
	size_t cap;
};

/**
 * @brief Chooses between parsing and collecting once the status is known.
 *
 * @param arg   The stream state.
 * @param resp  The response, headers set.
 * @return 0.
 */

static int sse_on_response(void *arg, const struct sp_http_resp *resp)
{
	struct sse_stream *s = static_cast<sse_stream*>(arg);

	s->parse = resp->status >= 200 && resp->status < 300;

	return 0;
}

/**
 * @brief Feeds the parser and hands out the events completed.
 *
 * @param arg   The stream state.
 * @param data  Body bytes.
 * @param len   Their number.
 * @return 0 to go on; non-zero when the caller stopped.
 */

static int sse_on_data(void *arg, const char *data, size_t len)
{
	struct sse_stream *s = static_cast<sse_stream*>(arg);
	struct sp_sse_event *ev;

	if (!s->parse) {
		size_t room = s->error_body->len < s->cap ? s->cap - s->error_body->len : 0;

		sp_buf_addn(s->error_body, data, len < room ? len : room);

		return 0;
	}

	sp_sse_feed(s->parser, data, len);
	while ((ev = sp_sse_next(s->parser)))
		if (s->on_event(s->ctx, ev))
			return 1;

	return 0;
}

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
					void *ctx)
{
	struct sp_http_req copy = *req;
	struct sse_stream s = {
		.parser = sp_sse_new(), .on_event = on_event, .ctx = ctx,
		.error_body = sp_buf_new(),
		.cap = req->max_bytes ? req->max_bytes : SSE_ERROR_BODY_CAP,
	};
	struct sp_http_resp *resp;

	copy.headers = req->headers ? sp_strv_copy(req->headers) : sp_strv_new();
	if (header_index(copy.headers, "Accept", 0) < 0)
		sp_strv_push(copy.headers, "Accept: text/event-stream");
	copy.on_data = sse_on_data;
	copy.data_ctx = &s;
	copy.on_response = sse_on_response;
	copy.response_ctx = &s;

	resp = sp_http_request(&copy);
	if (!resp)
		return NULL;

	if (s.parse) {
		sp_sse_finish(s.parser);
	} else {
		resp->body = sp_buf_str(s.error_body);
		resp->body_len = s.error_body->len;
	}

	return resp;
}
