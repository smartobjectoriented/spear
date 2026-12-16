/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Client of the Anthropic Messages API, and the discovery of its credentials.
 *
 * Covers what the harness asks of the provider: one message, whole or
 * streamed with the final message accumulated from the events, behind the
 * usual client behaviour: authentication, default headers, timeouts and the
 * retry policy described in models/openai_client.h (same statuses, same
 * backoff), plus one extra attempt with a fresh token after a 401 when the
 * credential is a minted token.
 *
 * A request is the dict of the call's parameters ("model", "max_tokens",
 * "messages", "system", "tools", "thinking", ...): every key is sent in the
 * JSON body except the request options "extra_headers", "extra_query",
 * "extra_body" and "timeout" (seconds), which are taken out first.
 *
 * Credentials resolve in this order, first match wins:
 *   1. what the caller passes: an API key, an auth token, a credentials
 *      object or a profile name; the environment is then not consulted;
 *   2. ANTHROPIC_API_KEY (sent as X-Api-Key), then ANTHROPIC_AUTH_TOKEN
 *      (sent as a bearer token);
 *   3. an explicitly selected profile: ANTHROPIC_PROFILE, ANTHROPIC_CONFIG_DIR
 *      or a non-empty <config dir>/active_config pointer; a broken one is an
 *      error;
 *   4. the active profile found on disk (configs/default.json unless the
 *      pointer names another); a broken one is skipped.
 * A profile is the pair <config dir>/configs/<name>.json (what kind of
 * authentication, organization, workspace, base URL) and
 * <config dir>/credentials/<name>.json (the tokens, mode 0600), as written
 * by `ant auth login`; the config dir is ~/.config/anthropic unless
 * ANTHROPIC_CONFIG_DIR says otherwise. Only signed-in ("user_oauth")
 * profiles mint tokens: workload identity federation, from the environment
 * or from a profile, is not supported, and such a deployment sets
 * ANTHROPIC_AUTH_TOKEN to a token it obtains itself.
 */

#ifndef MODELS_ANTHROPIC_CLIENT_H
#define MODELS_ANTHROPIC_CLIENT_H

#include <common/sp.h>

#include <client/models/openai_client.h>

class AnthropicClient;
class AnthropicClientTransport;
class AnthropicCredentials;

/**
 * @brief Receives one piece of the answer's text as it is generated.
 *
 * @param ctx   The caller's context.
 * @param text  The text of one "text_delta".
 * @return 0 to go on; a positive value to close the stream at once; a
 *         negative value, with an error pending, to close it and fail.
 */

typedef int (*anthropic_client_text_fn)(void *ctx, const char *text);

/**
 * @brief Receives one event of a stream.
 *
 * @param ctx    The caller's context.
 * @param event  The decoded event, a dict whose "type" is "message_start",
 *               "content_block_start", "content_block_delta",
 *               "content_block_stop", "message_delta" or "message_stop".
 * @return 0 to go on; a positive value to close the stream at once; a
 *         negative value, with an error pending, to close it and fail.
 */

typedef int (*anthropic_client_event_fn)(void *ctx, sp_val *event);

/** @brief Base URL used when the caller, ANTHROPIC_BASE_URL and the profile give none. */

#define ANTHROPIC_CLIENT_DEFAULT_BASE_URL "https://api.anthropic.com"

/** @brief Value of the "anthropic-version" header of every request. */

#define ANTHROPIC_CLIENT_API_VERSION "2023-06-01"

/** @brief Flag added to "anthropic-beta" when a request carries a minted bearer token. */

#define ANTHROPIC_CLIENT_OAUTH_BETA "oauth-2025-04-20"

/** @brief Default read timeout, in seconds. */

#define ANTHROPIC_CLIENT_DEFAULT_TIMEOUT 600.0

/** @brief Default connect timeout, in seconds. */

#define ANTHROPIC_CLIENT_DEFAULT_CONNECT_TIMEOUT 5.0

/** @brief How many times a failed request is sent again by default. */

#define ANTHROPIC_CLIENT_DEFAULT_MAX_RETRIES 2

/*
 * The error types below carry the anthropic_ prefix because the
 * OpenAI-compatible client declares types of the same names. The name each
 * one prints in an error line is the identifier without that prefix
 * ("APIStatusError", "RateLimitError").
 */

/**
 * @brief Root of every error this client raises itself. Derives from Exception.
 *
 * Raised as such by the credential discovery: an unreadable or malformed
 * profile, an unsafe profile name, a credentials file open to other users.
 */

SP_EXC_DECLARE(anthropic_AnthropicError);

/**
 * @brief An error reported by or about the API. Derives from anthropic_AnthropicError.
 *
 * Payload (a dict): "message" (str) and "body" (the decoded body, the raw
 * text when it is not JSON, or None).
 */

SP_EXC_DECLARE(anthropic_APIError);

/**
 * @brief The API answered 2xx with something that is not the expected JSON.
 *
 * Derives from anthropic_APIError. The payload adds "status_code".
 */

SP_EXC_DECLARE(anthropic_APIResponseValidationError);

/**
 * @brief The API answered with a 4xx or 5xx status, or a stream delivered an
 *        "error" event. Derives from anthropic_APIError.
 *
 * The message is "Error code: <status> - <body>" with the decoded JSON body
 * written as a dict literal, the stripped body text when it is not JSON, or
 * "Error code: <status>" when it is empty; for a stream's "error" event it is
 * the event's body alone. Payload: the anthropic_APIError keys plus
 * "status_code" (int), "request_id" (the "request-id" header or None),
 * "type" (the body's error.type or None) and "response", a dict of
 * "status_code", "headers" (lower-case names) and "text".
 */

SP_EXC_DECLARE(anthropic_APIStatusError);

/**
 * @brief The request could not be sent or no response came back.
 *
 * Derives from anthropic_APIError. The message is "Connection error.".
 */

SP_EXC_DECLARE(anthropic_APIConnectionError);

/**
 * @brief The request timed out before a response came back.
 *
 * Derives from anthropic_APIConnectionError. The message is "Request timed out
 * or interrupted. This could be due to a network timeout, dropped connection,
 * or request cancellation. See
 * https://docs.anthropic.com/en/api/errors#long-requests for more details.".
 */

SP_EXC_DECLARE(anthropic_APITimeoutError);

/** @brief Status 400. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_BadRequestError);

/** @brief Status 401. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_AuthenticationError);

/** @brief Status 403. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_PermissionDeniedError);

/** @brief Status 404. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_NotFoundError);

/** @brief Status 409. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_ConflictError);

/** @brief Status 413. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_RequestTooLargeError);

/** @brief Status 422. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_UnprocessableEntityError);

/** @brief Status 429. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_RateLimitError);

/** @brief Status 529. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_OverloadedError);

/** @brief Any other status of 500 and above. Derives from anthropic_APIStatusError. */

SP_EXC_DECLARE(anthropic_InternalServerError);

/**
 * @brief A token exchange with the provider failed (POST /v1/oauth/token).
 *
 * Derives from anthropic_AnthropicError. Raised by the refresh of a signed-in
 * session. Payload: "status_code" (int
 * or None), "body" and "request_id" (str or None); the message ends with
 * " [request_id=<id>]" when there is one.
 */

SP_EXC_DECLARE(anthropic_WorkloadIdentityError);

/**
 * @brief A bearer token and when it stops being valid.
 */

struct anthropic_access_token {
	const char *token;
	sp_val *expires_at; /**< Unix seconds (int); NULL when the token carries no expiry. */
};

/**
 * @brief A resolved way of obtaining bearer tokens, with what its profile
 *        says about the requests: extra headers and a base URL.
 *
 * Opaque. It is one of: a fixed token, or a profile on disk (a signed-in
 * session that is refreshed and written back).
 */

/** @brief Where a set of credentials gets its tokens. */

enum credentials_kind {
	CREDENTIALS_STATIC,  /**< A fixed token. */
	CREDENTIALS_PROFILE, /**< A profile on disk. */
};

/**
 * @brief A resolved way of obtaining bearer tokens, and the token cache
 *        of the client that uses it.
 */

class AnthropicCredentials {
public:
	enum credentials_kind kind;
	const char *token;            /**< CREDENTIALS_STATIC: the token. */
	const char *profile;          /**< CREDENTIALS_PROFILE: its name. */
	const char *config_path;      /**< configs/<profile>.json. */
	const char *bound_base_url;   /**< The owning client's URL, or NULL. */
	sp_val *config;               /**< Parsed config, once loaded. */
	const char *credentials_path; /**< Set when the config is loaded. */
	const char *base_url;         /**< Host of token exchanges. */
	struct anthropic_access_token *cached; /**< The client's cached token. */
	bool next_force;              /**< Force the next mint (after a 401). */

	/**
	 * @brief Returns a valid token, minting or refreshing one when needed.
	 *
	 * A fixed token is returned as it is. A signed-in session returns the stored
	 * token while it is fresh, else refreshes it at the provider and rewrites the
	 * credentials file atomically. A profile of another authentication type is
	 * refused.
	 *
	 * @param force_refresh  Ignore any stored token that still looks fresh.
	 * @return The token; NULL with a pending error when there is nothing to
	 *         mint from or the exchange fails.
	 * @exception anthropic_AnthropicError for a missing, unreadable, malformed or
	 *            world-readable credentials file, or an unsupported profile type.
	 * @exception anthropic_WorkloadIdentityError when the provider refuses the
	 *            exchange or cannot be reached.
	 */

	struct anthropic_access_token *get_token(bool force_refresh);

	/**
	 * @brief Headers the profile wants on every request.
	 *
	 * @return A dict of str, e.g. {"anthropic-workspace-id": ...}; empty for
	 *         credentials that come from no profile.
	 */

	sp_val *extra_headers() const;

	/**
	 * @brief The API host the profile is configured for.
	 *
	 * @return The URL without a trailing "/", or NULL when the profile names none.
	 */

	const char *get_base_url() const;
};

/**
 * @brief What performs the exchanges of a client.
 *
 * The functions of this header go through these two entries, so a client
 * built with AnthropicClient::with_transport() can answer from a script
 * instead of the network.
 */

class AnthropicClientTransport : public Object {
public:
	/**
	 * @brief Sends one request and returns the decoded JSON answer.
	 *
	 * @param method  HTTP method.
	 * @param path    Relative to the base URL ("/v1/messages").
	 * @param params  The request dict described at the top of this file.
	 * @return The answer; NULL with a pending error.
	 */

	virtual sp_val *request(const char *method, const char *path, const sp_val *params) = 0;

	/**
	 * @brief Sends one request and feeds on_event with each event of the streamed answer.
	 *
	 * "ping" events are dropped and an "error" event is raised.
	 *
	 * @param method    HTTP method.
	 * @param path      Relative to the base URL.
	 * @param params    The request dict.
	 * @param on_event  Receives each event.
	 * @param ctx       Passed to on_event.
	 * @return 0, or -1 with an error pending.
	 */

	virtual int stream(const char *method, const char *path, const sp_val *params,
			   anthropic_client_event_fn on_event, void *ctx) = 0;
};

/**
 * @brief Construction options of a client; zero or NULL selects each default.
 *
 * At most one of credentials and profile may be set.
 */

struct anthropic_client_opts {
	const char *api_key;    /**< Sent as X-Api-Key. */
	const char *auth_token; /**< Sent as "Authorization: Bearer". */
	AnthropicCredentials *credentials; /**< Mints the bearer token of each request. */
	const char *profile;    /**< Name of a profile on disk to take the credentials from. */
	const char *base_url;   /**< NULL: ANTHROPIC_BASE_URL, the profile's, else the default. */
	double timeout;         /**< Read timeout in seconds; 0: 600, negative: none. */
	double connect_timeout; /**< Seconds; 0: 5 (or timeout when it is set), negative: none. */
	const sp_val *max_retries;     /**< Int; NULL: 2. 0 disables the retries. */
	const sp_val *default_headers; /**< Dict of str, added to or replacing the standard ones. */
	openai_client_sleep_fn sleep_fn; /**< Wait between retries; NULL: a real sleep. */
	void *sleep_ctx;                 /**< Context of sleep_fn. */
};

/**
 * @brief A configured client. Read its fields freely; never modify them.
 */

class AnthropicClient {
public:
	const char *base_url;   /**< Always ends with "/". */
	const char *api_key;    /**< NULL when the client authenticates otherwise. */
	const char *auth_token; /**< NULL when the client authenticates otherwise. */
	AnthropicCredentials *credentials; /**< NULL with a static key or token. */
	double timeout;         /**< Read timeout in seconds; negative: none. */
	double connect_timeout; /**< Seconds; negative: none. */
	int64_t max_retries;
	sp_val *default_headers; /**< The caller's and the profile's additions. */
	openai_client_sleep_fn sleep_fn;
	void *sleep_ctx;
	AnthropicClientTransport *transport; /**< Sends the requests; over HTTP, the client's own. */

	/**
	 * @brief Runs steps 2 to 4 of the resolution described at the top of this file.
	 *
	 * Selecting a credential is not holding one: a profile left behind by a
	 * sign-out still resolves here. AnthropicCredentials::get_token() settles it.
	 *
	 * @param base_url  Where token exchanges go unless the profile names its own
	 *                  host; NULL for the default URL.
	 * @return The credentials. NULL without a pending error when nothing
	 *         matches, and also when ANTHROPIC_API_KEY is set, since an API key
	 *         is not a bearer token; NULL with a pending error when an
	 *         explicitly selected profile is broken.
	 * @exception anthropic_AnthropicError for a missing, unreadable or malformed
	 *            selected profile, an unsafe profile name, or a base URL that is
	 *            neither https nor a loopback http address.
	 */

	static AnthropicCredentials *default_credentials(const char *base_url);

	/**
	 * @brief Builds a client that talks HTTP, resolving its credential.
	 *
	 * With none of api_key, auth_token, credentials and profile set, the whole
	 * resolution of this file's first comment runs. Nothing is contacted here: a
	 * credential that resolves to nothing only fails at the first request.
	 * Every request carries "anthropic-version", "Accept" and "Content-Type:
	 * application/json", a User-Agent, the profile's headers, the default
	 * headers, and X-Api-Key or a bearer token; a minted token also adds the
	 * OAuth beta flag to "anthropic-beta".
	 *
	 * @param opts  Options; NULL for all defaults.
	 * @return The client; NULL with a pending error.
	 * @exception TypeError when both credentials and profile are given.
	 * @exception anthropic_AnthropicError when the named or explicitly selected
	 *            profile is broken.
	 */

	static AnthropicClient *create(const struct anthropic_client_opts *opts);

	/**
	 * @brief Builds a client whose exchanges are performed by the caller.
	 *
	 * @param ops       The two entry points; must outlive the client.
	 * @param self      Passed back as their first argument.
	 * @param base_url  Reported as the client's base URL; NULL for "".
	 * @return The client.
	 */

	static AnthropicClient *with_transport(AnthropicClientTransport *transport,
					     const char *base_url);

	/**
	 * @brief Creates a message and returns it whole.
	 *
	 * POST <base_url>v1/messages.
	 *
	 * @param params  The request.
	 * @return The message object: "id", "type", "role", "model", "content" (a
	 *         list of blocks), "stop_reason", "stop_sequence", "usage"; NULL with
	 *         a pending error.
	 * @exception ValueError when params asks for "stream", or when "max_tokens"
	 *            is so large that the answer may take longer than ten minutes
	 *            and no "timeout" is given: such a request must be streamed.
	 * @exception TypeError when no credential could be resolved.
	 * @exception anthropic_APIStatusError (or its subtype for the status) on a
	 *            4xx or 5xx answer left after the retries.
	 * @exception anthropic_APIConnectionError, anthropic_APITimeoutError when no
	 *            answer came back.
	 * @exception anthropic_APIResponseValidationError when the answer is not JSON.
	 * @exception anthropic_AnthropicError, anthropic_WorkloadIdentityError when
	 *            the bearer token cannot be minted.
	 * @exception KeyboardInterrupt when interrupted.
	 */

	sp_val *messages_create(const sp_val *params);

	/**
	 * @brief Creates a message, follows it as it streams and returns it whole.
	 *
	 * Sends params with "stream": true and reads the stream to its end, building
	 * the message from the events: "message_start" gives its envelope, each
	 * "content_block_start" appends a block, a "text_delta" extends a text
	 * block's "text", the "input_json_delta" fragments of a tool_use block are
	 * joined and decoded into its "input" (an empty dict when there are none),
	 * "thinking_delta" and "signature_delta" fill a thinking block, a
	 * "citations_delta" appends to a text block's "citations", and
	 * "message_delta" sets "stop_reason", "stop_sequence" and the usage counts
	 * it reports. on_event sees every event before it is applied, on_text every
	 * text delta after it.
	 *
	 * @param params     The request, as for the non-streaming call.
	 * @param on_text    Receives each text delta; may be NULL.
	 * @param text_ctx   Context of on_text.
	 * @param on_event   Receives each event; may be NULL.
	 * @param event_ctx  Context of on_event.
	 * @return The final message, shaped as the non-streaming answer; when a
	 *         callback closed the stream, the message as accumulated so far.
	 *         NULL with a pending error.
	 * @exception TypeError when no credential could be resolved.
	 * @exception anthropic_APIStatusError, anthropic_APIConnectionError,
	 *            anthropic_APITimeoutError before the stream opens, after the
	 *            retries.
	 * @exception anthropic_APIStatusError when the stream carries an "error" event.
	 * @exception anthropic_AnthropicError, anthropic_WorkloadIdentityError when
	 *            the bearer token cannot be minted.
	 * @exception openai_TransportError (one of its subtypes) when the connection
	 *            fails or times out while the stream is read.
	 * @exception RuntimeError when an event precedes "message_start".
	 * @exception ValueError when a tool's streamed input is not valid JSON.
	 * @exception JSONDecodeError when an event is not valid JSON.
	 * @exception KeyboardInterrupt when interrupted; whatever a callback left
	 *            pending.
	 */

	sp_val *messages_stream(const sp_val *params, anthropic_client_text_fn on_text,
				void *text_ctx, anthropic_client_event_fn on_event,
				void *event_ctx);

	/**
	 * @brief Applies one stream event to the message being accumulated.
	 *
	 * The rules are those listed with AnthropicClient::messages_stream().
	 *
	 * @param snapshot  The message so far; NULL before "message_start".
	 * @param event     The decoded event.
	 * @return The updated message (snapshot itself once it exists); NULL with a
	 *         pending error.
	 * @exception RuntimeError when snapshot is NULL and the event is not
	 *            "message_start".
	 * @exception ValueError when a tool's streamed input is not valid JSON.
	 */

	static sp_val *accumulate_event(sp_val *snapshot, const sp_val *event);

	/**
	 * @brief Raises the error of a 4xx or 5xx response.
	 *
	 * @param status   The HTTP status.
	 * @param headers  The response headers as a dict of str, or NULL.
	 * @param text     The response body, or NULL when it could not be read.
	 * @return Always NULL, with the error pending.
	 * @exception anthropic_APIStatusError or its subtype for the status.
	 */

	static void *raise_status_error(int64_t status, const sp_val *headers, const char *text);
};

#endif
