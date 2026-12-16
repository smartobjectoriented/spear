/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Client of an OpenAI-compatible HTTP API (llama.cpp, vLLM, OpenAI itself).
 *
 * Covers what the harness asks of such a server: chat completions, streamed
 * or not, the model list and embeddings, with the usual client behaviour
 * around them: bearer authentication, default headers, a connect and a read
 * timeout, and automatic retries with exponential backoff.
 *
 * Requests are given and answers returned as JSON trees. A request is the
 * dict of the call's parameters: every key is sent in the JSON body except
 * the request options "extra_headers", "extra_query", "extra_body" (a dict
 * merged over the body, key by key) and "timeout" (seconds, for this request
 * only), which are taken out first.
 *
 * Retry policy: a request is sent up to max_retries + 1 times. It is retried
 * on a connection failure, on a timeout, and on a response whose
 * "x-should-retry" header says "true" or whose status is 408, 409, 429 or
 * 500 and above (never when the header says "false"). The wait before retry
 * n (0-based) is the server's "retry-after-ms" or "retry-after" when it is
 * within (0, 60] seconds, else min(0.5 * 2^n, 8) seconds reduced by a random
 * jitter of up to 25%. Once a stream is open nothing is retried.
 */

#ifndef MODELS_OPENAI_CLIENT_H
#define MODELS_OPENAI_CLIENT_H

#include <common/sp.h>

class OpenaiClient;
class OpenaiClientTransport;

/**
 * @brief Receives one decoded object of a stream.
 *
 * @param ctx    The caller's context.
 * @param chunk  The JSON object of one "data:" event, e.g. a chat completion
 *               chunk with "choices", "usage" and any server extension such
 *               as "timings" at its top level.
 * @return 0 to go on; a positive value to close the stream at once, which
 *         ends the call successfully; a negative value, with an error
 *         pending, to close it and fail with that error.
 */

typedef int (*openai_client_chunk_fn)(void *ctx, sp_val *chunk);

/**
 * @brief Waits between two attempts.
 *
 * @param ctx      The caller's context.
 * @param seconds  How long to wait.
 */

typedef void (*openai_client_sleep_fn)(void *ctx, double seconds);

/** @brief Base URL used when neither the caller nor OPENAI_BASE_URL gives one. */

#define OPENAI_CLIENT_DEFAULT_BASE_URL "https://api.openai.com/v1"

/** @brief User-Agent of every request this client and the Anthropic one send. */

#define OPENAI_CLIENT_USER_AGENT "spear/1.0"

/** @brief Default read timeout, in seconds. */

#define OPENAI_CLIENT_DEFAULT_TIMEOUT 600.0

/** @brief Default connect timeout, in seconds. */

#define OPENAI_CLIENT_DEFAULT_CONNECT_TIMEOUT 5.0

/** @brief How many times a failed request is sent again by default. */

#define OPENAI_CLIENT_DEFAULT_MAX_RETRIES 2

/** @brief Backoff before the first retry, in seconds; doubles at each retry. */

#define OPENAI_CLIENT_INITIAL_RETRY_DELAY 0.5

/** @brief Upper bound of the backoff, in seconds. */

#define OPENAI_CLIENT_MAX_RETRY_DELAY 8.0

/**
 * @brief Root of every error this client raises itself. Derives from Exception.
 *
 * Raised as such when no API key can be found.
 */

SP_EXC_DECLARE(OpenAIError);

/**
 * @brief An error reported by or about the API. Derives from OpenAIError.
 *
 * Payload (a dict): "message" (str), "body" (the decoded error object, the
 * raw text when it is not JSON, or None), and "code", "param", "type" (str or
 * None) copied from the body when it is a dict. Raised as such when a stream
 * delivers an object with an "error" member; the message is then that
 * error's "message", or "An error occurred during streaming".
 */

SP_EXC_DECLARE(APIError);

/**
 * @brief The API answered 2xx with something that is not the expected JSON.
 *
 * Derives from APIError. The payload adds "status_code".
 */

SP_EXC_DECLARE(APIResponseValidationError);

/**
 * @brief The API answered with a 4xx or 5xx status. Derives from APIError.
 *
 * The message is "Error code: <status> - <body>" with the decoded JSON body
 * written as a dict literal (single-quoted strings, True/False/None), or the
 * stripped body text when it is not JSON, or "Error code: <status>" when it
 * is empty. Payload: the APIError keys, where "body" is the "error" member of
 * the decoded body when it has one, plus "status_code" (int), "request_id"
 * (the "x-request-id" header or None) and "response", a dict of
 * "status_code", "headers" (lower-case names) and "text".
 */

SP_EXC_DECLARE(APIStatusError);

/**
 * @brief The request could not be sent or no response came back.
 *
 * Derives from APIError. The message is "Connection error." and the body
 * None. Raised after the retries are exhausted.
 */

SP_EXC_DECLARE(APIConnectionError);

/**
 * @brief The request timed out before a response came back.
 *
 * Derives from APIConnectionError. The message is "Request timed out.".
 */

SP_EXC_DECLARE(APITimeoutError);

/** @brief Status 400. Derives from APIStatusError. */

SP_EXC_DECLARE(BadRequestError);

/** @brief Status 401. Derives from APIStatusError. */

SP_EXC_DECLARE(AuthenticationError);

/** @brief Status 403. Derives from APIStatusError. */

SP_EXC_DECLARE(PermissionDeniedError);

/** @brief Status 404. Derives from APIStatusError. */

SP_EXC_DECLARE(openai_NotFoundError);

/** @brief Status 409. Derives from APIStatusError. */

SP_EXC_DECLARE(ConflictError);

/** @brief Status 422. Derives from APIStatusError. */

SP_EXC_DECLARE(UnprocessableEntityError);

/** @brief Status 429. Derives from APIStatusError. */

SP_EXC_DECLARE(RateLimitError);

/** @brief Status 500 and above. Derives from APIStatusError. */

SP_EXC_DECLARE(InternalServerError);

/**
 * @brief The connection failed while an open stream was being read.
 *
 * Failures that happen before the response starts are wrapped in
 * APIConnectionError or APITimeoutError; one that cuts a stream short is
 * raised bare, as one of the types below. They are deliberately outside the
 * OpenAIError family. Each type's name, as printed in an error line, is the
 * identifier without its openai_ prefix ("TransportError", "ReadTimeout").
 * Derives from Exception.
 */

SP_EXC_DECLARE(openai_TransportError);

/** @brief A transport operation timed out. Derives from openai_TransportError. */

SP_EXC_DECLARE(openai_TimeoutException);

/** @brief No data arrived within the read timeout. Derives from openai_TimeoutException. */

SP_EXC_DECLARE(openai_ReadTimeout);

/** @brief The network failed under the connection. Derives from openai_TransportError. */

SP_EXC_DECLARE(openai_NetworkError);

/** @brief Receiving data failed. Derives from openai_NetworkError. */

SP_EXC_DECLARE(openai_ReadError);

/** @brief The HTTP exchange was malformed. Derives from openai_TransportError. */

SP_EXC_DECLARE(openai_ProtocolError);

/**
 * @brief The server broke the protocol, typically by closing the connection
 *        before the body was complete. Derives from openai_ProtocolError.
 */

SP_EXC_DECLARE(openai_RemoteProtocolError);

/**
 * @brief What performs the exchanges of a client.
 *
 * The functions of this header go through these two entries, so a client
 * built with OpenaiClient::with_transport() can answer from a recording or a
 * script instead of the network. Both follow the error convention of the
 * public functions they back.
 */

class OpenaiClientTransport : public Object {
public:
	/**
	 * @brief Sends one request and returns the decoded JSON answer.
	 *
	 * @param method  HTTP method.
	 * @param path    Relative to the base URL ("/chat/completions").
	 * @param params  The request dict described at the top of this file.
	 * @return The answer; NULL with a pending error.
	 */

	virtual sp_val *request(const char *method, const char *path, const sp_val *params) = 0;

	/**
	 * @brief Sends one request and feeds on_chunk with each object of the streamed answer.
	 *
	 * @param method    HTTP method.
	 * @param path      Relative to the base URL.
	 * @param params    The request dict.
	 * @param on_chunk  Receives each object.
	 * @param ctx       Passed to on_chunk.
	 * @param opened    Set, when not NULL, once the response has started with a
	 *                  success status.
	 * @return 0, or -1 with an error pending.
	 */

	virtual int stream(const char *method, const char *path, const sp_val *params,
			   openai_client_chunk_fn on_chunk, void *ctx, bool *opened) = 0;
};

/**
 * @brief Construction options of a client; zero or NULL selects each default.
 */

struct openai_client_opts {
	const char *api_key;      /**< NULL: OPENAI_API_KEY; one of them must be set. */
	const char *base_url;     /**< NULL: OPENAI_BASE_URL, else the default URL. */
	const char *organization; /**< NULL: OPENAI_ORG_ID; sent as OpenAI-Organization. */
	const char *project;      /**< NULL: OPENAI_PROJECT_ID; sent as OpenAI-Project. */
	double timeout;           /**< Read timeout in seconds; 0: 600, negative: none. */
	double connect_timeout;   /**< Seconds; 0: 5 (or timeout when it is set), negative: none. */
	const sp_val *max_retries;     /**< Int; NULL: 2. 0 disables the retries. */
	const sp_val *default_headers; /**< Dict of str, added to or replacing the standard ones. */
	const sp_val *default_query;   /**< Dict added to every request's query string. */
	openai_client_sleep_fn sleep_fn; /**< Wait between retries; NULL: a real sleep. */
	void *sleep_ctx;                 /**< Context of sleep_fn. */
};

/**
 * @brief A configured client. Read its fields freely; never modify them.
 */

class OpenaiClient {
public:
	const char *base_url; /**< Always ends with "/": "http://127.0.0.1:8080/v1/". */
	const char *api_key;
	const char *organization;
	const char *project;
	double timeout;         /**< Read timeout in seconds; negative: none. */
	double connect_timeout; /**< Seconds; negative: none. */
	int64_t max_retries;
	sp_val *default_headers; /**< The caller's additions only. */
	sp_val *default_query;
	openai_client_sleep_fn sleep_fn;
	void *sleep_ctx;
	OpenaiClientTransport *transport; /**< Sends the requests; over HTTP, the client's own. */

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

	static OpenaiClient *create(const struct openai_client_opts *opts);

	/**
	 * @brief Builds a client whose exchanges are performed by the caller.
	 *
	 * @param ops       The two entry points; must outlive the client.
	 * @param self      Passed back as their first argument.
	 * @param base_url  Reported as the client's base URL; NULL for "".
	 * @return The client.
	 */

	static OpenaiClient *with_transport(OpenaiClientTransport *transport, const char *base_url);

	/**
	 * @brief Creates a chat completion and returns it whole.
	 *
	 * POST <base_url>chat/completions.
	 *
	 * @param params  The request: "model", "messages", and any of "tools",
	 *                "max_tokens", "temperature", ... plus the request options.
	 * @return The chat completion object ("choices", "usage", ...); NULL with a
	 *         pending error.
	 * @exception ValueError when params asks for "stream": use
	 *            OpenaiClient::chat_completions_stream().
	 * @exception APIStatusError (or its subtype for the status) on a 4xx or 5xx
	 *            answer left after the retries.
	 * @exception APIConnectionError, APITimeoutError when no answer came back.
	 * @exception APIResponseValidationError when the answer is not JSON.
	 * @exception KeyboardInterrupt when interrupted.
	 */

	sp_val *chat_completions_create(const sp_val *params);

	/**
	 * @brief Creates a chat completion and delivers it chunk by chunk.
	 *
	 * Sends params with "stream": true and calls on_chunk for every object the
	 * server streams, in order, until the "[DONE]" marker, the end of the body
	 * or a non-zero return of on_chunk. Errors come in two phases, told apart by
	 * *opened: before the stream opens they are the ones of
	 * OpenaiClient::chat_completions_create(), after automatic retries; once it
	 * is open nothing is retried and a broken connection is raised bare.
	 *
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

	int chat_completions_stream(const sp_val *params, openai_client_chunk_fn on_chunk,
				    void *ctx, bool *opened);

	/**
	 * @brief Lists the models the server offers.
	 *
	 * GET <base_url>models.
	 *
	 * @return The list object: {"object": "list", "data": [{"id": ...}, ...]};
	 *         NULL with a pending error.
	 * @exception APIStatusError, APIConnectionError, APITimeoutError,
	 *            APIResponseValidationError as for a chat completion.
	 */

	sp_val *models_list();

	/**
	 * @brief Computes embeddings.
	 *
	 * POST <base_url>embeddings.
	 *
	 * @param params  The request: "model", "input" (a str or a list of str), ...
	 * @return The answer: {"data": [{"index": i, "embedding": [...]}, ...],
	 *         "usage": ...}; NULL with a pending error.
	 * @exception APIStatusError, APIConnectionError, APITimeoutError,
	 *            APIResponseValidationError as for a chat completion.
	 */

	sp_val *embeddings_create(const sp_val *params);

	/**
	 * @brief Sends any request of the API and returns the decoded answer.
	 *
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

	sp_val *request(const char *method, const char *path, const sp_val *params);

	/**
	 * @brief Sends any request of the API and delivers the streamed answer.
	 *
	 * @param method    "POST" in practice.
	 * @param path      Path under the base URL.
	 * @param params    The request dict; sent as given, so the caller sets "stream".
	 * @param on_chunk  Receives each object.
	 * @param ctx       Context of on_chunk.
	 * @param opened    As for OpenaiClient::chat_completions_stream().
	 * @return 0, or -1 with a pending error.
	 * @exception The ones of OpenaiClient::chat_completions_stream().
	 */

	int stream(const char *method, const char *path, const sp_val *params,
		   openai_client_chunk_fn on_chunk, void *ctx, bool *opened);

	/**
	 * @brief Status code of the pending error.
	 *
	 * @return The "status_code" of the pending error's payload; 0 when no error
	 *         is pending or it carries none (a connection error, a timeout).
	 */

	static int64_t err_status_code();

	/**
	 * @brief Whether a response must be retried, by the policy at the top of this file.
	 *
	 * @param status   The HTTP status.
	 * @param headers  The response headers as a dict of str; names are matched
	 *                 without regard to case. NULL for none.
	 * @return true when another attempt is due, attempts permitting.
	 */

	static bool should_retry(int64_t status, const sp_val *headers);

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

	static double retry_delay(int64_t retries_taken, const sp_val *headers, double random);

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

	static void *raise_status_error(int64_t status, const sp_val *headers, const char *text);
};

#endif
