/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Client of an OpenAI-compatible HTTP API (llama.cpp, vLLM, OpenAI itself).
 *
 * Chat completions, streamed or not, the model list and embeddings, behind
 * bearer authentication, default headers, connect and read timeouts and
 * automatic retries with exponential backoff.
 */

#include <client/models/openai_client.h>

#include <math.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_time.h>
#include <common/sp_url.h>

SP_EXC_DEFINE(OpenAIError, Exception);
SP_EXC_DEFINE(APIError, OpenAIError);
SP_EXC_DEFINE(APIResponseValidationError, APIError);
SP_EXC_DEFINE(APIStatusError, APIError);
SP_EXC_DEFINE(APIConnectionError, APIError);
SP_EXC_DEFINE(APITimeoutError, APIConnectionError);
SP_EXC_DEFINE(BadRequestError, APIStatusError);
SP_EXC_DEFINE(AuthenticationError, APIStatusError);
SP_EXC_DEFINE(PermissionDeniedError, APIStatusError);
SP_EXC_DEFINE(openai_NotFoundError, APIStatusError);
SP_EXC_DEFINE(ConflictError, APIStatusError);
SP_EXC_DEFINE(UnprocessableEntityError, APIStatusError);
SP_EXC_DEFINE(RateLimitError, APIStatusError);
SP_EXC_DEFINE(InternalServerError, APIStatusError);
SP_EXC_DEFINE(openai_TransportError, Exception);
SP_EXC_DEFINE(openai_TimeoutException, openai_TransportError);
SP_EXC_DEFINE(openai_ReadTimeout, openai_TimeoutException);
SP_EXC_DEFINE(openai_NetworkError, openai_TransportError);
SP_EXC_DEFINE(openai_ReadError, openai_NetworkError);
SP_EXC_DEFINE(openai_ProtocolError, openai_TransportError);
SP_EXC_DEFINE(openai_RemoteProtocolError, openai_ProtocolError);

/** @brief Names of the request options, which are never sent in the body. */

static const char *const request_options[] = { "extra_headers", "extra_query", "extra_body",
					       "timeout" };

/**
 * @brief Waits with the real clock.
 *
 * @param ctx      Unused.
 * @param seconds  How long.
 */

static void real_sleep(void *ctx, double seconds)
{
	sp_sleep(seconds);
}

/**
 * @brief A base URL with exactly one trailing slash added when missing.
 *
 * @param url  The URL.
 * @return The URL ending with "/".
 */

static char *with_trailing_slash(const char *url)
{
	return sp_endswith(url, "/") ? sp_strdup(url) : sp_cat(url, "/", NULL);
}

static sp_val *http_request(void *self, const char *method, const char *path,
			    const sp_val *params);
static int http_stream(void *self, const char *method, const char *path, const sp_val *params,
		       openai_client_chunk_fn on_chunk, void *ctx, bool *opened);

static const struct openai_client_ops http_ops = { http_request, http_stream };

/**
 * @brief Builds a client that talks HTTP.
 *
 * Every request carries "Authorization: Bearer <api_key>", "Accept:
 * application/json", "Content-Type: application/json", a User-Agent, the
 * organization and project headers when set, then the default headers.
 *
 * @param opts  Options; NULL for all defaults.
 * @return The client; NULL with a pending error.
 * @exception OpenAIError when no API key is given and OPENAI_API_KEY is unset.
 */

struct openai_client *openai_client_new(const struct openai_client_opts *opts)
{
	static const struct openai_client_opts defaults = {};
	struct openai_client *self = SP_NEW(struct openai_client);
	const char *base_url;

	if (!opts)
		opts = &defaults;

	self->api_key = opts->api_key ? opts->api_key : sp_env_get("OPENAI_API_KEY", NULL);

	if (!self->api_key)
		return static_cast<struct openai_client*>(sp_raise(&OpenAIError,
				"The api_key client option must be set either by passing api_key "
				"to the client or by setting the OPENAI_API_KEY environment "
				"variable"));

	self->organization = opts->organization ? opts->organization
						: sp_env_get("OPENAI_ORG_ID", NULL);
	self->project = opts->project ? opts->project : sp_env_get("OPENAI_PROJECT_ID", NULL);
	base_url = opts->base_url ? opts->base_url : sp_env_get("OPENAI_BASE_URL", NULL);

	if (!base_url)
		base_url = OPENAI_CLIENT_DEFAULT_BASE_URL;

	self->base_url = with_trailing_slash(base_url);

	/*
	 * A caller-given timeout bounds every phase, connection included; the
	 * default keeps a short connect bound under the long read one.
	 */

	if (opts->timeout == 0) {
		self->timeout = OPENAI_CLIENT_DEFAULT_TIMEOUT;
		self->connect_timeout = OPENAI_CLIENT_DEFAULT_CONNECT_TIMEOUT;
	} else {
		self->timeout = opts->timeout;
		self->connect_timeout = opts->timeout;
	}

	if (opts->connect_timeout != 0)
		self->connect_timeout = opts->connect_timeout;

	self->max_retries = opts->max_retries ? spv_as_int(opts->max_retries, 0)
					      : OPENAI_CLIENT_DEFAULT_MAX_RETRIES;
	self->default_headers = opts->default_headers ? spv_copy(opts->default_headers)
						      : spv_dict();
	self->default_query = opts->default_query ? spv_copy(opts->default_query) : spv_dict();
	self->sleep_fn = opts->sleep_fn ? opts->sleep_fn : real_sleep;
	self->sleep_ctx = opts->sleep_fn ? opts->sleep_ctx : NULL;
	self->ops = &http_ops;
	self->self = self;

	return self;
}

/**
 * @brief Builds a client whose exchanges are performed by the caller.
 *
 * @param ops       The two entry points; must outlive the client.
 * @param self      Passed back as their first argument.
 * @param base_url  Reported as the client's base URL; NULL for "".
 * @return The client.
 */

struct openai_client *openai_client_new_with_ops(const struct openai_client_ops *ops, void *self,
						 const char *base_url)
{
	struct openai_client *client = SP_NEW(struct openai_client);

	client->base_url = base_url ? base_url : "";
	client->timeout = OPENAI_CLIENT_DEFAULT_TIMEOUT;
	client->connect_timeout = OPENAI_CLIENT_DEFAULT_CONNECT_TIMEOUT;
	client->max_retries = OPENAI_CLIENT_DEFAULT_MAX_RETRIES;
	client->default_headers = spv_dict();
	client->default_query = spv_dict();
	client->sleep_fn = real_sleep;
	client->ops = ops;
	client->self = self;

	return client;
}

/**
 * @brief Creates a chat completion and returns it whole.
 *
 * POST <base_url>chat/completions.
 *
 * @param client  The client.
 * @param params  The request: "model", "messages", and any of "tools",
 *                "max_tokens", "temperature", ... plus the request options.
 * @return The chat completion object ("choices", "usage", ...); NULL with a
 *         pending error.
 * @exception ValueError when params asks for "stream": use
 *            openai_client_chat_completions_stream().
 * @exception APIStatusError (or its subtype for the status) on a 4xx or 5xx
 *            answer left after the retries.
 * @exception APIConnectionError, APITimeoutError when no answer came back.
 * @exception APIResponseValidationError when the answer is not JSON.
 * @exception KeyboardInterrupt when interrupted.
 */

sp_val *openai_client_chat_completions_create(struct openai_client *client, const sp_val *params)
{
	if (spv_truthy(spv_get(params, "stream")))
		return static_cast<sp_val*>(sp_raise(&ValueError, "stream=True needs "
				"openai_client_chat_completions_stream()"));

	return openai_client_request(client, "POST", "/chat/completions", params);
}

/**
 * @brief Creates a chat completion and delivers it chunk by chunk.
 *
 * Sends params with "stream": true and calls on_chunk for every object the
 * server streams, in order, until the "[DONE]" marker, the end of the body
 * or a non-zero return of on_chunk. Errors come in two phases, told apart by
 * *opened: before the stream opens they are the ones of
 * openai_client_chat_completions_create(), after automatic retries; once it
 * is open nothing is retried and a broken connection is raised bare.
 *
 * @param client    The client.
 * @param params    The request, as for the non-streaming call.
 * @param on_chunk  Receives each chunk.
 * @param ctx       Context of on_chunk.
 * @param opened    When not NULL, set to whether the response had started
 *                  with a success status, on success and on failure alike.
 * @return 0 when the stream ended or on_chunk closed it; -1 with a pending
 *         error.
 * @exception APIStatusError, APIConnectionError, APITimeoutError before the
 *            stream opens.
 * @exception APIError when the stream carries an "error" object.
 * @exception openai_TransportError (one of its subtypes) when the connection
 *            fails or times out while the stream is read.
 * @exception JSONDecodeError when an event is not valid JSON.
 * @exception KeyboardInterrupt when interrupted; whatever on_chunk left pending.
 */

int openai_client_chat_completions_stream(struct openai_client *client, const sp_val *params,
					  openai_client_chunk_fn on_chunk, void *ctx, bool *opened)
{
	sp_val *request = params ? spv_copy(params) : spv_dict();

	spv_set_bool(request, "stream", true);

	return openai_client_stream(client, "POST", "/chat/completions", request, on_chunk, ctx,
				    opened);
}

/**
 * @brief Lists the models the server offers.
 *
 * GET <base_url>models.
 *
 * @param client  The client.
 * @return The list object: {"object": "list", "data": [{"id": ...}, ...]};
 *         NULL with a pending error.
 * @exception APIStatusError, APIConnectionError, APITimeoutError,
 *            APIResponseValidationError as for a chat completion.
 */

sp_val *openai_client_models_list(struct openai_client *client)
{
	return openai_client_request(client, "GET", "/models", NULL);
}

/**
 * @brief Computes embeddings.
 *
 * POST <base_url>embeddings.
 *
 * @param client  The client.
 * @param params  The request: "model", "input" (a str or a list of str), ...
 * @return The answer: {"data": [{"index": i, "embedding": [...]}, ...],
 *         "usage": ...}; NULL with a pending error.
 * @exception APIStatusError, APIConnectionError, APITimeoutError,
 *            APIResponseValidationError as for a chat completion.
 */

sp_val *openai_client_embeddings_create(struct openai_client *client, const sp_val *params)
{
	return openai_client_request(client, "POST", "/embeddings", params);
}

/**
 * @brief Sends any request of the API and returns the decoded answer.
 *
 * @param client  The client.
 * @param method  "GET", "POST", "DELETE", ...
 * @param path    Path under the base URL, with or without a leading "/"; an
 *                absolute URL is used as it is.
 * @param params  The request dict, NULL for none. For a GET only the request
 *                options are meaningful.
 * @return The decoded JSON answer (NULL without a pending error for a JSON
 *         null or an empty body); NULL with a pending error on failure.
 * @exception APIStatusError, APIConnectionError, APITimeoutError,
 *            APIResponseValidationError as for a chat completion.
 */

sp_val *openai_client_request(struct openai_client *client, const char *method, const char *path,
			      const sp_val *params)
{
	return client->ops->request(client->self, method, path, params);
}

/**
 * @brief Sends any request of the API and delivers the streamed answer.
 *
 * @param client    The client.
 * @param method    "POST" in practice.
 * @param path      Path under the base URL.
 * @param params    The request dict; sent as given, so the caller sets "stream".
 * @param on_chunk  Receives each object.
 * @param ctx       Context of on_chunk.
 * @param opened    As for openai_client_chat_completions_stream().
 * @return 0, or -1 with a pending error.
 * @exception The ones of openai_client_chat_completions_stream().
 */

int openai_client_stream(struct openai_client *client, const char *method, const char *path,
			 const sp_val *params, openai_client_chunk_fn on_chunk, void *ctx,
			 bool *opened)
{
	if (opened)
		*opened = false;

	return client->ops->stream(client->self, method, path, params, on_chunk, ctx, opened);
}

/**
 * @brief Status code of the pending error.
 *
 * @return The "status_code" of the pending error's payload; 0 when no error
 *         is pending or it carries none (a connection error, a timeout).
 */

int64_t openai_client_err_status_code(void)
{
	sp_val *payload;

	if (!sp_err())
		return 0;

	payload = sp_err_payload();

	return spv_get_int(payload, "status_code", 0);
}

/**
 * @brief Looks a header up in a dict of headers, whatever its case.
 *
 * @param headers  Dict of name to str value, or NULL.
 * @param name     Lower-case name.
 * @return The value, or NULL.
 */

static const char *header_get(const sp_val *headers, const char *name)
{
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(headers, key, value) {
		if (sp_streq(sp_lower(key), name))
			return spv_to_str(value);
	}

	return NULL;
}

/**
 * @brief Whether a response must be retried, by the policy at the top of this file.
 *
 * @param status   The HTTP status.
 * @param headers  The response headers as a dict of str; names are matched
 *                 without regard to case. NULL for none.
 * @return true when another attempt is due, attempts permitting.
 */

bool openai_client_should_retry(int64_t status, const sp_val *headers)
{
	const char *should_retry = header_get(headers, "x-should-retry");

	/* The server may say explicitly whether to retry; that is obeyed. */

	if (sp_streq(should_retry, "true"))
		return true;

	if (sp_streq(should_retry, "false"))
		return false;

	return status == 408 || status == 409 || status == 429 || status >= 500;
}

/**
 * @brief Reads the server's requested wait from the response headers.
 *
 * @param headers  Response headers, or NULL.
 * @param out      Receives the wait in seconds.
 * @return false when no usable header is present.
 */

static bool retry_after(const sp_val *headers, double *out)
{
	const char *value = header_get(headers, "retry-after-ms");
	struct sp_datetime when, now;

	if (value && sp_parse_float(value, out)) {
		*out /= 1000;

		return true;
	}

	value = header_get(headers, "retry-after");

	if (!value)
		return false;

	if (sp_parse_float(value, out))
		return true;

	if (sp_datetime_strptime(value, "%a, %d %b %Y %H:%M:%S GMT", &when) < 0) {
		sp_err_clear();

		return false;
	}

	when.aware = true;
	when.offset = 0;
	now = sp_datetime_now(true);
	*out = sp_datetime_diff(&when, &now);

	return true;
}

/**
 * @brief How long to wait before retrying.
 *
 * @param retries_taken  Attempts already retried: 0 before the first retry.
 * @param headers        The response headers, NULL when there was no
 *                       response; "retry-after-ms" and "retry-after" (seconds
 *                       or an HTTP date) are honoured within (0, 60] seconds.
 * @param random         A number in [0, 1) that sets the jitter.
 * @return The delay in seconds, never negative.
 */

double openai_client_retry_delay(int64_t retries_taken, const sp_val *headers, double random)
{
	double wait, sleep_seconds, timeout;

	/* A reasonable wait asked for by the server is honoured as it is. */

	if (retry_after(headers, &wait) && wait > 0 && wait <= 60)
		return wait;

	if (retries_taken > 1000)
		retries_taken = 1000;

	sleep_seconds = OPENAI_CLIENT_INITIAL_RETRY_DELAY * pow(2.0, (double)retries_taken);

	if (sleep_seconds > OPENAI_CLIENT_MAX_RETRY_DELAY)
		sleep_seconds = OPENAI_CLIENT_MAX_RETRY_DELAY;

	timeout = sleep_seconds * (1 - 0.25 * random);

	return timeout >= 0 ? timeout : 0;
}

/**
 * @brief The error type of a status.
 *
 * @param status  The HTTP status.
 * @return The type.
 */

static const struct sp_exc_type *status_type(int64_t status)
{
	switch (status) {
	case 400:
		return &BadRequestError;
	case 401:
		return &AuthenticationError;
	case 403:
		return &PermissionDeniedError;
	case 404:
		return &openai_NotFoundError;
	case 409:
		return &ConflictError;
	case 422:
		return &UnprocessableEntityError;
	case 429:
		return &RateLimitError;
	}

	return status >= 500 ? &InternalServerError : &APIStatusError;
}

/**
 * @brief The response headers with lower-case names.
 *
 * @param headers  Dict of headers, or NULL.
 * @return A fresh dict.
 */

static sp_val *lower_headers(const sp_val *headers)
{
	sp_val *result = spv_dict();
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(headers, key, value)
		spv_set(result, sp_lower(key), value);

	return result;
}

/**
 * @brief Raises the error of a 4xx or 5xx response.
 *
 * Picks the type from the status, and builds the message and the payload
 * documented with APIStatusError.
 *
 * @param status   The HTTP status.
 * @param headers  The response headers as a dict of str, or NULL.
 * @param text     The response body, or NULL when it could not be read.
 * @return Always NULL, with the error pending.
 * @exception APIStatusError or its subtype for the status.
 */

void *openai_client_raise_status_error(int64_t status, const sp_val *headers, const char *text)
{
	sp_val *body = NULL, *payload, *error;
	char *message, *stripped;

	if (!text) {
		message = sp_fmt("Error code: %lld", (long long)status);
	} else {
		stripped = sp_strip(text);
		body = sp_json_loads(stripped);

		if (body || !sp_err()) {
			message = sp_fmt("Error code: %lld - %s", (long long)status,
					 spv_to_str(body));
		} else {
			sp_err_clear();
			body = spv_str(stripped);
			message = *stripped ? stripped : sp_fmt("Error code: %lld", (long long)status);
		}
	}

	if (spv_is_dict(body) && spv_has(body, "error"))
		body = spv_get(body, "error");

	payload = spv_dict_of("message", spv_str(message), "body", body, NULL);
	error = spv_is_dict(body) ? body : NULL;
	spv_set(payload, "code", spv_get(error, "code"));
	spv_set(payload, "param", spv_get(error, "param"));
	spv_set(payload, "type", spv_get(error, "type"));
	spv_set_int(payload, "status_code", status);
	spv_set(payload, "request_id", header_get(headers, "x-request-id")
					       ? spv_str(header_get(headers, "x-request-id"))
					       : NULL);
	spv_set(payload, "response", spv_dict_of("status_code", spv_int(status),
						 "headers", lower_headers(headers),
						 "text", text ? spv_str(text) : NULL, NULL));

	return sp_raise_with(status_type(status), payload, "%s", message);
}

/**
 * @brief Raises a connection or timeout error after the retries.
 *
 * @param timeout  Whether the failure was a timeout.
 * @return NULL, with the error pending.
 */

static void *raise_connection_error(bool timeout)
{
	const char *message = timeout ? "Request timed out." : "Connection error.";

	return sp_raise_with(timeout ? &APITimeoutError : &APIConnectionError,
			     spv_dict_of("message", spv_str(message), "body", NULL, NULL), "%s",
			     message);
}

/**
 * @brief Adds or replaces a header in a list, names compared without case.
 *
 * @param names   Header names, in order.
 * @param values  Their values.
 * @param name    The header.
 * @param value   Its value; NULL removes it.
 */

static void header_put(struct sp_strv *names, struct sp_strv *values, const char *name,
		       const char *value)
{
	size_t i;

	for (i = 0; i < names->len; i++) {
		if (sp_streq(sp_lower(names->items[i]), sp_lower(name))) {
			sp_strv_pop(names, (int64_t)i);
			sp_strv_pop(values, (int64_t)i);
			break;
		}
	}

	if (value) {
		sp_strv_push(names, name);
		sp_strv_push(values, value);
	}
}

/**
 * @brief Adds every entry of a dict of headers; a None value removes one.
 *
 * @param names    Header names.
 * @param values   Their values.
 * @param headers  Dict of headers, or NULL.
 */

static void header_put_all(struct sp_strv *names, struct sp_strv *values, const sp_val *headers)
{
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(headers, key, value)
		header_put(names, values, key, spv_is_none(value) ? NULL : spv_to_str(value));
}

/**
 * @brief Everything one HTTP request of the client needs, built once.
 */

struct prepared {
	struct sp_http_req *req;
	char *body;  /**< JSON body, or NULL. */
};

/**
 * @brief Builds the HTTP request of a call.
 *
 * @param client  The client.
 * @param method  The method.
 * @param path    Path under the base URL, or an absolute URL.
 * @param params  The request dict, or NULL.
 * @return The prepared request; NULL with a pending error.
 * @exception ValueError when the body cannot be written as JSON.
 */

static struct prepared *prepare(struct openai_client *client, const char *method,
				const char *path, const sp_val *params)
{
	struct prepared *p = SP_NEW(struct prepared);
	struct sp_strv *names = sp_strv_new(), *values = sp_strv_new();
	sp_val *body = spv_dict(), *query = spv_copy(client->default_query), *value, *timeout;
	const char *key, *url;
	bool option;
	size_t i;

	SPV_DICT_FOREACH(params, key, value) {
		option = false;

		for (i = 0; i < SP_ARRAY_LEN(request_options); i++)
			option = option || sp_streq(key, request_options[i]);

		if (!option)
			spv_set(body, key, value);
	}

	spv_update(body, spv_get(params, "extra_body"));
	spv_update(query, spv_get(params, "extra_query"));

	if (sp_startswith(path, "http://") || sp_startswith(path, "https://"))
		url = path;
	else
		url = sp_cat(client->base_url, path[0] == '/' ? path + 1 : path, NULL);

	if (spv_len(query))
		url = sp_cat(url, strchr(url, '?') ? "&" : "?", sp_url_encode(query, true), NULL);

	p->req = sp_http_req_new(method, url);

	header_put(names, values, "Accept", "application/json");
	header_put(names, values, "Content-Type", "application/json");
	header_put(names, values, "User-Agent", OPENAI_CLIENT_USER_AGENT);

	if (!sp_empty(client->api_key))
		header_put(names, values, "Authorization", sp_cat("Bearer ", client->api_key,
								  NULL));

	if (client->organization)
		header_put(names, values, "OpenAI-Organization", client->organization);

	if (client->project)
		header_put(names, values, "OpenAI-Project", client->project);

	header_put_all(names, values, client->default_headers);
	header_put_all(names, values, spv_get(params, "extra_headers"));

	for (i = 0; i < names->len; i++)
		sp_http_req_header(p->req, names->items[i], values->items[i]);

	if (!sp_streq(method, "GET") && !sp_streq(method, "HEAD")) {
		p->body = sp_json_dumps_ex(body, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

		if (!p->body)
			return NULL;

		p->req->body = p->body;
		p->req->body_len = strlen(p->body);
	}

	timeout = spv_get(params, "timeout");

	if (spv_is_number(timeout)) {
		p->req->read_timeout = spv_as_float(timeout, 0) > 0 ? spv_as_float(timeout, 0) : 0;
		p->req->connect_timeout = p->req->read_timeout;
	} else {
		p->req->read_timeout = client->timeout > 0 ? client->timeout : 0;
		p->req->connect_timeout = client->connect_timeout > 0 ? client->connect_timeout : 0;
	}

	return p;
}

/**
 * @brief The headers of a response as a dict, the first value of each name kept.
 *
 * @param resp  The response.
 * @return A fresh dict of str.
 */

static sp_val *resp_headers(const struct sp_http_resp *resp)
{
	sp_val *result = spv_dict();
	char *name, *value;
	size_t i;

	for (i = 0; resp && resp->headers && i < resp->headers->len; i++) {
		if (sp_partition(resp->headers->items[i], ":", &name, &value) &&
		    !spv_has(result, sp_strip(name)))
			spv_set_str(result, sp_strip(name), sp_strip(value));
	}

	return result;
}

/**
 * @brief State of one streamed exchange.
 */

struct stream_state {
	openai_client_chunk_fn on_chunk;
	void *ctx;
	bool opened;          /**< The response started with a success status. */
	bool closed;          /**< The stream was ended on purpose: [DONE] or the callback. */
	bool failed;          /**< The error pending came from processing an event. */
	struct sp_buf *error_body; /**< Body of a failed response. */
	struct sp_sse *sse;
};

/**
 * @brief Notes the status of the response before its body.
 *
 * @param ctx   The struct stream_state.
 * @param resp  The response head.
 * @return 0.
 */

static int stream_response(void *ctx, const struct sp_http_resp *resp)
{
	struct stream_state *state = static_cast<struct stream_state*>(ctx);

	state->opened = resp->status >= 200 && resp->status < 300;

	return 0;
}

/**
 * @brief Raises the error object a stream delivered.
 *
 * @param error  The "error" member.
 * @return -1, with an APIError pending.
 */

static int raise_stream_error(sp_val *error)
{
	const char *message = NULL;

	if (spv_is_dict(error) && spv_is_str(spv_get(error, "message")))
		message = spv_get_str(error, "message");

	if (sp_empty(message))
		message = "An error occurred during streaming";

	sp_raise_with(&APIError, spv_dict_of("message", spv_str(message), "body", error, NULL),
		      "%s", message);

	return -1;
}

/**
 * @brief Handles one complete event of the stream.
 *
 * @param state  The stream.
 * @param event  The event.
 * @return 0 to go on, 1 to stop, -1 with a pending error.
 */

static int stream_event(struct stream_state *state, const struct sp_sse_event *event)
{
	sp_val *data;
	int rc;

	if (sp_startswith(event->data, "[DONE]"))
		return 1;

	data = sp_json_loads(event->data);

	if (!data && sp_err())
		return -1;

	if (event->event && sp_startswith(event->event, "thread.")) {
		if (sp_streq(event->event, "error") && spv_is_dict(data) &&
		    spv_truthy(spv_get(data, "error")))
			return raise_stream_error(spv_get(data, "error"));

		data = spv_dict_of("data", data, "event", spv_str(event->event), NULL);
	} else if (spv_is_dict(data) && spv_truthy(spv_get(data, "error"))) {
		return raise_stream_error(spv_get(data, "error"));
	}

	rc = state->on_chunk(state->ctx, data);

	if (rc < 0 && !sp_err())
		sp_raise(&RuntimeError, "stream callback failed");

	return rc;
}

/**
 * @brief Receives body bytes: events once opened, else the error body.
 *
 * @param ctx   The struct stream_state.
 * @param data  The bytes.
 * @param len   Their number.
 * @return 0 to go on; non-zero to stop the transfer.
 */

static int stream_data(void *ctx, const char *data, size_t len)
{
	struct stream_state *state = static_cast<struct stream_state*>(ctx);
	struct sp_sse_event *event;
	int rc;

	if (!state->opened) {
		sp_buf_addn(state->error_body, data, len);

		return 0;
	}

	sp_sse_feed(state->sse, data, len);

	while ((event = sp_sse_next(state->sse))) {
		rc = stream_event(state, event);

		if (rc < 0) {
			state->failed = true;

			return 1;
		}

		if (rc > 0) {
			state->closed = true;

			return 1;
		}
	}

	return 0;
}

/**
 * @brief Raises the bare transport error of a stream cut short.
 *
 * @return -1, with an openai_TransportError subtype pending.
 */

static int raise_stream_transport_error(void)
{
	const struct sp_exc_type *type;
	char *message = sp_strdup(sp_or(sp_err_msg(), ""));

	if (sp_err_is(&HTTPTimeoutError))
		type = &openai_ReadTimeout;
	else if (sp_err_is(&HTTPConnectError))
		type = &openai_ReadError;
	else
		type = &openai_RemoteProtocolError;

	sp_err_clear();
	sp_raise(type, "%s", message);

	return -1;
}

/**
 * @brief Does one call with the retry policy, streamed or collected.
 *
 * @param client  The client.
 * @param method  The method.
 * @param path    The path.
 * @param params  The request dict.
 * @param state   Stream state, or NULL to collect the body.
 * @return The final response; NULL with a pending error, or NULL without
 *         one when a stream was ended on purpose.
 */

static struct sp_http_resp *exchange(struct openai_client *client, const char *method,
				     const char *path, const sp_val *params,
				     struct stream_state *state)
{
	struct prepared *p = prepare(client, method, path, params);
	struct sp_http_resp *resp;
	sp_val *headers;
	int64_t retries_taken;
	bool timeout;

	if (!p)
		return NULL;

	if (state) {
		p->req->on_response = stream_response;
		p->req->response_ctx = state;
		p->req->on_data = stream_data;
		p->req->data_ctx = state;
	}

	for (retries_taken = 0;; retries_taken++) {
		if (state) {
			state->opened = false;
			state->error_body = sp_buf_new();
			state->sse = sp_sse_new();
		}

		resp = sp_http_request(p->req);

		if (!resp) {
			if (state && state->closed && sp_err_is(&HTTPAborted)) {
				sp_err_clear();

				return NULL;
			}

			if (state && state->failed)
				return NULL;

			if (state && state->opened) {
				if (sp_err_is(&HTTPError))
					raise_stream_transport_error();

				return NULL;
			}

			if (!sp_err_is(&HTTPError))
				return NULL;

			timeout = sp_err_is(&HTTPTimeoutError);
			sp_err_clear();

			if (retries_taken < client->max_retries) {
				client->sleep_fn(client->sleep_ctx,
						 openai_client_retry_delay(retries_taken, NULL,
									   sp_random_random(NULL)));
				SP_PROPAGATE(NULL);
				continue;
			}

			return static_cast<struct sp_http_resp*>(raise_connection_error(timeout));
		}

		if (resp->status < 400) {
			if (state)
				sp_sse_finish(state->sse);

			return resp;
		}

		headers = resp_headers(resp);

		if (retries_taken < client->max_retries &&
		    openai_client_should_retry(resp->status, headers)) {
			client->sleep_fn(client->sleep_ctx,
					 openai_client_retry_delay(retries_taken, headers,
								   sp_random_random(NULL)));
			SP_PROPAGATE(NULL);
			continue;
		}

		return static_cast<struct sp_http_resp*>(openai_client_raise_status_error(resp->status, headers,
							state ? sp_buf_str(state->error_body)
							      : resp->body));
	}
}

/**
 * @brief The HTTP implementation of the request entry.
 *
 * @param self    The client.
 * @param method  The method.
 * @param path    The path.
 * @param params  The request dict.
 * @return The decoded answer; NULL with or without a pending error.
 */

static sp_val *http_request(void *self, const char *method, const char *path,
			    const sp_val *params)
{
	struct sp_http_resp *resp = exchange(static_cast<struct openai_client*>(self), method, path, params, NULL);
	sp_val *value;

	if (!resp)
		return NULL;

	if (sp_empty(sp_strip(resp->body)))
		return NULL;

	value = sp_json_loads(resp->body);

	if (!value && sp_err()) {
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise_with(&APIResponseValidationError,
				     spv_dict_of("message",
						 spv_str("Data returned by API invalid for expected "
							 "schema."),
						 "body", spv_str(resp->body),
						 "status_code", spv_int(resp->status), NULL),
				     "Data returned by API invalid for expected schema."));
	}

	return value;
}

/**
 * @brief The HTTP implementation of the stream entry.
 *
 * @param self      The client.
 * @param method    The method.
 * @param path      The path.
 * @param params    The request dict.
 * @param on_chunk  Receives each object.
 * @param ctx       Its context.
 * @param opened    Receives whether the response started with a success status.
 * @return 0, or -1 with a pending error.
 */

static int http_stream(void *self, const char *method, const char *path, const sp_val *params,
		       openai_client_chunk_fn on_chunk, void *ctx, bool *opened)
{
	struct stream_state state = { .on_chunk = on_chunk, .ctx = ctx };
	struct sp_http_resp *resp = exchange(static_cast<struct openai_client*>(self), method, path, params, &state);
	struct sp_sse_event *event;
	int rc;

	if (opened)
		*opened = state.opened;

	if (!resp)
		return sp_err() ? -1 : 0;

	/* A last event closed by the end of the body is still delivered. */

	while ((event = sp_sse_next(state.sse))) {
		rc = stream_event(&state, event);

		if (rc < 0)
			return -1;

		if (rc > 0)
			break;
	}

	return 0;
}
