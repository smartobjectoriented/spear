/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider boundary for SPEAR model turns.
 *
 * This module knows nothing about tool execution, workspace policy, RAG,
 * persistence or UI. It translates a small canonical conversation to and
 * from a model provider only: an OpenAI-compatible server (llama.cpp, vLLM)
 * or the Anthropic Messages API.
 */

#ifndef MODELS_MODEL_BACKEND_H
#define MODELS_MODEL_BACKEND_H

#include <common/sp.h>

struct thinking_policy;
struct openai_client;
struct anthropic_client;

/**
 * @brief A provider cannot be used before a local configuration prerequisite.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(ModelBackendConfigurationError);

/**
 * @brief Why a model turn ended, in provider-neutral terms.
 */

enum stop_reason {
	STOP_REASON_END_TURN,   /**< "end_turn" */
	STOP_REASON_TOOL_USE,   /**< "tool_use" */
	STOP_REASON_MAX_TOKENS, /**< "max_tokens" */
	STOP_REASON_REFUSAL,    /**< "refusal" */
	STOP_REASON_ERROR,      /**< "error" */
	STOP_REASON_OTHER,      /**< "other" */
};

/**
 * @brief The text value of a stop reason, as stored in transcripts.
 *
 * @param reason  The stop reason.
 * @return The value, e.g. "end_turn".
 */

const char *stop_reason_str(enum stop_reason reason);

/**
 * @brief Reads a stop reason from its text value.
 *
 * @param value  The text value; NULL matches nothing.
 * @param out    Receives the stop reason on success.
 * @return false when value names no stop reason.
 */

bool stop_reason_parse(const char *value, enum stop_reason *out);

/**
 * @brief One tool call of a model turn, with its arguments decoded.
 */

struct model_tool_call {
	const char *id;
	const char *name;
	sp_val *arguments; /**< Dict of the call's arguments. */
};

/**
 * @brief Builds a tool call.
 *
 * @param id         Identifier of the call in the model's message.
 * @param name       Canonical tool name.
 * @param arguments  Dict of arguments; kept, not copied.
 * @return The tool call.
 */

struct model_tool_call *model_tool_call_new(const char *id, const char *name, sp_val *arguments);

/**
 * @brief One completed model turn in canonical form.
 */

struct model_turn {
	const char *text;
	struct sp_vec *tool_calls; /**< Of struct model_tool_call *; never NULL. */
	enum stop_reason stop_reason;
	sp_val *usage;     /**< Dict of token counts (int), or NULL. */
	const char *error; /**< What went wrong, or NULL. */
};

/**
 * @brief Builds a model turn.
 *
 * @param text         The model's text; NULL is stored as "".
 * @param tool_calls   Vector of struct model_tool_call *; NULL for none.
 * @param stop_reason  Why the turn ended.
 * @param usage        Dict of token counts, or NULL.
 * @param error        Error text, or NULL.
 * @return The turn.
 */

struct model_turn *model_turn_new(const char *text, struct sp_vec *tool_calls,
				  enum stop_reason stop_reason, sp_val *usage, const char *error);

/**
 * @brief A tool as offered to a model: its name, what it does, what it takes.
 */

struct tool_definition {
	const char *name;
	const char *description;
	sp_val *input_schema; /**< JSON Schema of the arguments (a dict). */
};

/**
 * @brief Builds a tool definition.
 *
 * @param name          Canonical tool name.
 * @param description   What the tool does, for the model.
 * @param input_schema  JSON Schema dict; kept, not copied.
 * @return The definition.
 */

struct tool_definition *tool_definition_new(const char *name, const char *description,
					    sp_val *input_schema);

/**
 * @brief Which of the three content blocks a block is.
 */

enum content_block_kind {
	CONTENT_BLOCK_TEXT,        /**< struct text_block */
	CONTENT_BLOCK_TOOL_USE,    /**< struct tool_use_block */
	CONTENT_BLOCK_TOOL_RESULT, /**< struct tool_result_block */
};

/**
 * @brief The common head of the three content blocks.
 *
 * A message's content is a vector of blocks of mixed kinds: read an item
 * through this struct, test its kind, then cast it to the matching struct.
 */

struct content_block {
	enum content_block_kind kind;
};

/**
 * @brief A piece of text said by the user or the model.
 */

struct text_block {
	enum content_block_kind kind; /**< CONTENT_BLOCK_TEXT */
	const char *text;
};

/**
 * @brief A tool call made by the model.
 */

struct tool_use_block {
	enum content_block_kind kind; /**< CONTENT_BLOCK_TOOL_USE */
	const char *id;
	const char *name;
	sp_val *arguments; /**< Dict of the call's arguments. */
};

/**
 * @brief The answer to a tool call, returned to the model.
 */

struct tool_result_block {
	enum content_block_kind kind; /**< CONTENT_BLOCK_TOOL_RESULT */
	const char *tool_call_id;
	const char *content;
	bool is_error;
};

/**
 * @brief Builds a text block.
 *
 * @param text  The text; NULL is stored as "".
 * @return The block.
 */

struct text_block *text_block_new(const char *text);

/**
 * @brief Builds a tool-use block.
 *
 * @param id         Identifier of the call.
 * @param name       Canonical tool name.
 * @param arguments  Dict of arguments; kept, not copied.
 * @return The block.
 */

struct tool_use_block *tool_use_block_new(const char *id, const char *name, sp_val *arguments);

/**
 * @brief Builds a tool-result block.
 *
 * @param tool_call_id  Identifier of the call this answers.
 * @param content       The result as the model reads it.
 * @param is_error      Whether the tool failed.
 * @return The block.
 */

struct tool_result_block *tool_result_block_new(const char *tool_call_id, const char *content,
						bool is_error);

/**
 * @brief Provider-neutral message made from typed text and tool blocks.
 *
 * authored_by says who wrote it. The API has one user role and the harness
 * speaks in it: every nudge, demand and redirect is a user message, the only
 * way to say something to the model mid-turn. The provider never sees this
 * field; it exists so the harness can recognise its own voice and never
 * mistake a nudge for the operator's request.
 */

struct conversation_message {
	const char *role;        /**< "user" or "assistant". */
	struct sp_vec *content;  /**< Of struct content_block *; never NULL. */
	const char *authored_by; /**< "operator" or "harness". */
};

/**
 * @brief Builds a message from a vector of blocks.
 *
 * @param role         "user" or "assistant".
 * @param content      Vector of content blocks; kept, not copied. NULL for none.
 * @param authored_by  "operator" or "harness"; NULL stands for "operator".
 * @return The message; NULL with a pending error.
 * @exception ValueError when an assistant message contains a tool result or
 *            a user message a tool call.
 */

struct conversation_message *conversation_message_new(const char *role, struct sp_vec *content,
						      const char *authored_by);

/**
 * @brief Builds a message from the blocks given as arguments.
 *
 * @param role         "user" or "assistant".
 * @param authored_by  "operator" or "harness"; NULL stands for "operator".
 * @param ...          The content blocks, in order, ended by NULL.
 * @return The message; NULL with a pending error.
 * @exception ValueError as conversation_message_new().
 */

struct conversation_message *conversation_message_of(const char *role, const char *authored_by,
						     ...) __attribute__((sentinel));

/**
 * @brief Called each time the provider delivers a piece of output.
 *
 * Carries no data: it is a liveness tick for spinners and watchdogs. It may
 * leave an error pending, which aborts the call and propagates.
 *
 * @param ctx  The caller's context.
 */

typedef void (*model_backend_token_fn)(void *ctx);

/**
 * @brief Polled while a reply streams: should the call be abandoned?
 *
 * @param ctx  The caller's context.
 * @return true to close the stream and return what was received.
 */

typedef bool (*model_backend_stop_fn)(void *ctx);

/**
 * @brief Waits between two attempts of a call.
 *
 * @param ctx      The caller's context.
 * @param seconds  How long to wait.
 */

typedef void (*model_backend_sleep_fn)(void *ctx, double seconds);

/**
 * @brief One completion as the wire returned it, for a caller that keeps its
 *        own OpenAI-format history (the agent core).
 */

struct raw_turn {
	const char *text;
	sp_val *calls;             /**< List of {"id", "name", "arguments": JSON text}. */
	const char *finish_reason; /**< The wire's finish reason, or NULL. */
	const char *reasoning;     /**< The model's reasoning text; "" when none. */
	sp_val *usage;             /**< Dict of token counts (int), or NULL. */
	const char *error;         /**< What went wrong, or NULL. */
	sp_val *metrics;           /**< Dict of the call's measurements, or NULL. */
};

/**
 * @brief Builds a raw turn.
 *
 * @param text           The answer's text; NULL is stored as "".
 * @param calls          List of call dicts; NULL is stored as an empty list.
 * @param finish_reason  The wire's finish reason, or NULL.
 * @param reasoning      Reasoning text; NULL is stored as "".
 * @param usage          Dict of token counts, or NULL.
 * @param error          Error text, or NULL.
 * @param metrics        Dict of measurements, or NULL.
 * @return The turn.
 */

struct raw_turn *raw_turn_new(const char *text, sp_val *calls, const char *finish_reason,
			      const char *reasoning, sp_val *usage, const char *error,
			      sp_val *metrics);

/**
 * @brief A model provider, as the rest of the harness holds it.
 *
 * Whatever completes canonical turns fills one of these: the two backends
 * of this module, a recorder or a replay wrapped around one, a scripted
 * double. Call it through the model_backend_ functions below.
 */

struct model_backend {
	void *self;       /**< The object behind; first argument of every entry. */
	const char *kind; /**< Names the struct behind self, e.g. "openai_compatible_backend". */

	/** Completes one canonical turn; see model_backend_complete(). */

	struct model_turn *(*complete)(void *self, const char *system,
				       const struct sp_vec *conversation,
				       const struct sp_vec *tools, bool use_tools,
				       model_backend_token_fn on_token, void *on_token_ctx);

	/**
	 * Completes one call on OpenAI-format messages; NULL when the backend
	 * has no such entry. See model_backend_complete_messages().
	 */

	struct raw_turn *(*complete_messages)(void *self, const sp_val *messages,
					      const sp_val *tools, int64_t max_tokens,
					      model_backend_token_fn on_token, void *on_token_ctx,
					      model_backend_stop_fn stop, void *stop_ctx);

	/** The label of the model served; see model_backend_discover_model_name(). */

	const char *(*discover_model_name)(void *self);

	/** A named attribute of the backend; see model_backend_attr(). May be NULL. */

	sp_val *(*attr)(void *self, const char *name);
};

/**
 * @brief Completes one turn of a canonical conversation.
 *
 * @param self          The backend.
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @param tools         Vector of struct tool_definition *; may be NULL.
 * @param use_tools     Whether the tools are offered on this turn.
 * @param on_token      Liveness tick; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @return The turn, whose stop_reason is STOP_REASON_ERROR and whose error
 *         is set when the provider failed in a way the backend reports;
 *         NULL with a pending error otherwise.
 * @exception Whatever the backend lets through, e.g. APIStatusError for an
 *            HTTP status it does not handle.
 */

struct model_turn *model_backend_complete(struct model_backend *self, const char *system,
					  const struct sp_vec *conversation,
					  const struct sp_vec *tools, bool use_tools,
					  model_backend_token_fn on_token, void *on_token_ctx);

/**
 * @brief Completes one call on the caller's own OpenAI-format history.
 *
 * @param self          The backend.
 * @param messages      List of message dicts ("role", "content", "tool_calls",
 *                      "tool_call_id").
 * @param tools         List of OpenAI tool declarations; NULL or empty for none.
 * @param max_tokens    Reply cap of this call.
 * @param on_token      Liveness tick; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @param stop          Polled at each chunk; may be NULL. Pass it only to a
 *                      backend whose "streams_cancellably" attribute is true.
 * @param stop_ctx      Context of stop.
 * @return The raw turn, with its error set when the call failed; NULL with
 *         a pending error.
 * @exception AttributeError when the backend has no complete_messages entry.
 */

struct raw_turn *model_backend_complete_messages(struct model_backend *self,
						 const sp_val *messages, const sp_val *tools,
						 int64_t max_tokens,
						 model_backend_token_fn on_token,
						 void *on_token_ctx, model_backend_stop_fn stop,
						 void *stop_ctx);

/**
 * @brief The name of the model the backend serves.
 *
 * @param self  The backend.
 * @return The name, or NULL when the provider could not be asked.
 */

const char *model_backend_discover_model_name(struct model_backend *self);

/**
 * @brief Reads an attribute of the backend by name, absent ones as None.
 *
 * The two backends of this module answer "model" (str), "max_tokens" (int),
 * "thinking_label" (str) and "client" (a pointer value tagged "openai_client"
 * or "anthropic_client"); the OpenAI-compatible one also "temperature"
 * (float), "streams_cancellably" (true) and "thinking" (a pointer value
 * tagged "thinking_policy"). Other backends document their own.
 *
 * @param self  The backend; NULL reads as a backend without attributes.
 * @param name  The attribute name.
 * @return The value, or NULL when the backend has no such attribute.
 */

sp_val *model_backend_attr(const struct model_backend *self, const char *name);

/**
 * @brief Adapts the existing SPEAR tool declarations without duplicating schemas.
 *
 * @param tools  List of OpenAI tool declarations: {"type": "function",
 *               "function": {"name", "description", "parameters"}}.
 * @return Vector of struct tool_definition *, sharing the schemas; NULL with
 *         a pending error.
 * @exception KeyError when an item has no "function", or the function no
 *            "name" or "parameters".
 * @exception ValueError when "function" is not an object.
 */

struct sp_vec *model_backend_canonical_tools_from_openai(const sp_val *tools);

/**
 * @brief Does this model text imitate a tool call?
 *
 * Recognises a call the model wrote instead of making: Qwen's XML form, with
 * or without its tool_call wrapper, or a bare {"name": ..., "arguments": ...}.
 * Such text stays text: only a call the API returns as structured can run.
 *
 * @param text  The model's text; NULL reads as "".
 * @return true when the text contains a written call.
 */

bool model_backend_textual_tool_call(const char *text);

/**
 * @brief Optional settings of an OpenAI-compatible backend.
 */

struct openai_compatible_backend_opts {
	const char *model;         /**< NULL or "": SPEAR_MODEL_NAME, else "qwen4". */
	const sp_val *temperature; /**< Float; NULL: SPEAR_TEMP, else 0.25. */
	const sp_val *max_tokens;  /**< Int; NULL: SPEAR_MAX_TOKENS, else 8192. */
	model_backend_sleep_fn sleep_fn; /**< NULL: a real sleep. */
	void *sleep_ctx;                 /**< Context of sleep_fn. */
	struct thinking_policy *thinking; /**< NULL: read from the environment. */
};

/**
 * @brief The current llama.cpp/vLLM/Qwen contract behind the provider-neutral API.
 */

struct openai_compatible_backend {
	struct openai_client *client;
	const char *model;
	double temperature;
	int64_t max_tokens;
	model_backend_sleep_fn sleep; /**< Never NULL. */
	void *sleep_ctx;
	struct thinking_policy *thinking;
	const char *thinking_label;
	bool streams_cancellably; /**< Always true: the core's calls take a stop function. */
};

/**
 * @brief Builds an OpenAI-compatible backend over a client.
 *
 * @param client  The client to send requests through.
 * @param opts    Optional settings; NULL for all defaults.
 * @return The backend; NULL with a pending error.
 * @exception ModelBackendConfigurationError when the thinking profile of the
 *            environment cannot be applied.
 * @exception ValueError when SPEAR_TEMP or SPEAR_MAX_TOKENS is not a number.
 */

struct openai_compatible_backend *
openai_compatible_backend_new(struct openai_client *client,
			      const struct openai_compatible_backend_opts *opts);

/**
 * @brief The agent core's call: its own history, sent in Hermes' request shape.
 *
 * Runs model_backend_complete_raw_messages() with this backend's client,
 * model, sleep function and thinking policy.
 *
 * @param self          The backend.
 * @param messages      List of OpenAI-format message dicts.
 * @param tools         List of OpenAI tool declarations; NULL or empty for none.
 * @param max_tokens    Reply cap of this call.
 * @param on_token      Liveness tick; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @param stop          Polled at each chunk; may be NULL.
 * @param stop_ctx      Context of stop.
 * @return The raw turn; NULL with a pending error.
 * @exception The ones of model_backend_complete_raw_messages().
 */

struct raw_turn *
openai_compatible_backend_complete_messages(struct openai_compatible_backend *self,
					    const sp_val *messages, const sp_val *tools,
					    int64_t max_tokens, model_backend_token_fn on_token,
					    void *on_token_ctx, model_backend_stop_fn stop,
					    void *stop_ctx);

/**
 * @brief Asks the server which model it serves.
 *
 * @param self  The backend.
 * @return The id of the first model the server lists; NULL, with no error
 *         pending, when the server cannot be asked or lists none.
 */

const char *openai_compatible_backend_discover_model_name(struct openai_compatible_backend *self);

/**
 * @brief Completes one canonical turn with a streamed chat completion.
 *
 * A server still loading its model (503 "loading") or not reachable yet is
 * waited for, 5 s at a time, up to 120 attempts; a 500 about an unparseable
 * tool call is retried three times, 1 s apart. Unless SPEAR_SAMPLING=server,
 * the request carries the backend's temperature and the fixed sampling
 * fields, with thinking disabled.
 *
 * @param self          The backend.
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @param tools         Vector of struct tool_definition *; may be NULL.
 * @param use_tools     Whether the tools are offered on this turn.
 * @param on_token      Liveness tick, called for each text or tool-call
 *                      delta; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @return The turn; an error turn (STOP_REASON_ERROR, error set) when the
 *         model never became ready, kept emitting an unparseable tool call,
 *         lost its connection mid-answer, or returned tool arguments that
 *         are not a JSON object. NULL with a pending error otherwise.
 * @exception APIStatusError for any other HTTP error status.
 * @exception APIError when the stream carries an error object.
 * @exception KeyboardInterrupt when interrupted.
 */

struct model_turn *openai_compatible_backend_complete(struct openai_compatible_backend *self,
						      const char *system,
						      const struct sp_vec *conversation,
						      const struct sp_vec *tools, bool use_tools,
						      model_backend_token_fn on_token,
						      void *on_token_ctx);

/**
 * @brief The backend as the provider-neutral handle the harness passes around.
 *
 * @param self  The backend.
 * @return A handle of kind "openai_compatible_backend" whose entries call
 *         the functions above.
 */

struct model_backend *openai_compatible_backend_as_model_backend(
	struct openai_compatible_backend *self);

/** @brief The error of a raw turn whose stream was closed by its stop function. */

#define MODEL_BACKEND_CANCELLED_WHILE_STREAMING "cancelled while the model was answering"

/**
 * @brief The names one call is measured by, in order.
 *
 * A value the server did not report stays None in the metrics and is named
 * in their "unavailable" list: nothing is estimated.
 *
 * @return A shared vector the caller must not modify: ttft_ms, prompt_tokens,
 *         cached_prompt_tokens, prefill_tokens, prefill_ms, generation_ms,
 *         prompt_tokens_per_s, generation_tokens_per_s, generated_tokens,
 *         reasoning_tokens, answer_tokens, tool_call_tokens.
 */

const struct sp_strv *model_backend_call_metrics(void);

/**
 * @brief Optional settings of model_backend_complete_raw_messages().
 *
 * Start from MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT: timeout and
 * attempts are taken as given, zero included.
 */

struct model_backend_complete_raw_messages_opts {
	model_backend_token_fn on_token; /**< Liveness tick; may be NULL. */
	void *on_token_ctx;
	model_backend_sleep_fn sleep;    /**< NULL: a real sleep. */
	void *sleep_ctx;
	double timeout;   /**< Read timeout of the request, in seconds. */
	int64_t attempts; /**< How many times a transient failure is tried in all. */
	const struct thinking_policy *thinking; /**< NULL: the unrestricted policy. */
	model_backend_stop_fn stop;      /**< Polled at each chunk; may be NULL. */
	void *stop_ctx;
};

/** @brief The default settings: a 1800 s read timeout and three attempts. */

#define MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT { .timeout = 1800.0, .attempts = 3 }

/**
 * @brief One streamed chat completion with exactly the given messages.
 *
 * The request is the one Hermes Agent sends a custom OpenAI-compatible
 * endpoint: model, messages, tools, max_tokens, stream with usage, and no
 * temperature, top_p, tool_choice or stop, so the server's own sampling
 * applies. Transient failures are retried up to attempts times with a
 * jittered backoff (2 s base, doubling, 60 s cap, up to 50% jitter); a
 * server still loading its model is waited for without counting.
 *
 * Two additions change no token: the thinking profile's fields, and
 * llama.cpp's timings_per_token for the measurements (SPEAR_TOKEN_TIMINGS=0
 * leaves it out, for a server that refuses it). stop, polled at each chunk,
 * closes the stream, which frees the server's slot at once.
 *
 * @param client      The client to send the request through.
 * @param model       The model name.
 * @param messages    List of OpenAI-format message dicts, sent unchanged.
 * @param tools       List of OpenAI tool declarations; NULL or empty for none.
 * @param max_tokens  Reply cap of this call.
 * @param opts        Optional settings; NULL for the defaults of
 *                    MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT.
 * @return The raw turn with its metrics. Its error is set, and its calls
 *         empty, when the call was cancelled
 *         (MODEL_BACKEND_CANCELLED_WHILE_STREAMING), refused with a client
 *         error status, or still failing after the last attempt. NULL with
 *         a pending error otherwise.
 * @exception APIError when the stream carries an error object.
 * @exception KeyboardInterrupt when interrupted.
 */

struct raw_turn *
model_backend_complete_raw_messages(struct openai_client *client, const char *model,
				    const sp_val *messages, const sp_val *tools,
				    int64_t max_tokens,
				    const struct model_backend_complete_raw_messages_opts *opts);

/**
 * @brief True when an Anthropic credential resolves and can be used.
 *
 * ANTHROPIC_API_KEY settles it. Otherwise the client's own resolution chain
 * is asked (auth token, then a signed-in profile under ~/.config/anthropic)
 * and a token is minted: selecting a profile
 * is not holding a credential, since a sign-out leaves the profile behind.
 * An unreadable profile is a negative answer, never an error, and nothing is
 * ever prompted for.
 *
 * @return Whether a request could be authenticated.
 */

bool model_backend_anthropic_credentials_available(void);

/**
 * @brief Optional settings of an Anthropic backend.
 */

struct anthropic_backend_opts {
	const char *model;        /**< NULL: "claude-sonnet-5". */
	const sp_val *max_tokens; /**< Int; NULL: SPEAR_MAX_TOKENS, else 8192. */
	const char *api_key;      /**< NULL: ANTHROPIC_API_KEY, else the resolved credential. */
};

/**
 * @brief Native Anthropic Messages API adapter for the canonical SPEAR turn.
 *
 * One instance spans a whole session, which is what lets it compare a call
 * with the one before it and mark for caching the part that did not move:
 * the tools when they repeat, and the longest common prefix of two
 * consecutive system texts. Tool names the provider would refuse are
 * translated at this boundary and nowhere else.
 */

struct anthropic_backend {
	struct anthropic_client *client;
	const char *model;
	int64_t max_tokens;
	const char *thinking_label;
	const char *previous_system;     /**< System text of the previous call, or NULL. */
	sp_val *previous_tools;          /**< Tool payload of the previous call, or NULL. */
	struct sp_map *canonical_names;  /**< Wire name -> canonical name (const char *). */
};

/**
 * @brief Builds an Anthropic backend.
 *
 * @param client  The client to use; NULL builds one from opts->api_key,
 *                ANTHROPIC_API_KEY or the resolved credential, in that order.
 * @param opts    Optional settings; NULL for all defaults.
 * @return The backend; NULL with a pending error.
 * @exception ModelBackendConfigurationError when the thinking profile of the
 *            environment is invalid or is "bounded", which this backend
 *            cannot apply, or when no client is given and no credential
 *            resolves.
 * @exception ValueError when SPEAR_MAX_TOKENS is not a number.
 */

struct anthropic_backend *anthropic_backend_new(struct anthropic_client *client,
						const struct anthropic_backend_opts *opts);

/**
 * @brief The selected model: this provider has no discovery to ask.
 *
 * @param self  The backend.
 * @return The model name.
 */

const char *anthropic_backend_discover_model_name(struct anthropic_backend *self);

/**
 * @brief The agent core's call: its OpenAI-format history, sent natively.
 *
 * Leading system messages become the system prompt, consecutive tool
 * results travel in one user message, and same-role neighbours are merged.
 * Never fails for a provider error: it is reported in the turn.
 *
 * @param self          The backend.
 * @param messages      List of OpenAI-format message dicts.
 * @param tools         List of OpenAI tool declarations; NULL or empty for none.
 * @param max_tokens    Reply cap of this call.
 * @param on_token      Liveness tick, called for each text delta; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @return The raw turn; its error is set when the provider failed or
 *         stopped with a refusal, an exceeded context window or a paused
 *         turn. NULL with a pending error only when interrupted.
 * @exception KeyboardInterrupt when interrupted.
 */

struct raw_turn *anthropic_backend_complete_messages(struct anthropic_backend *self,
						     const sp_val *messages, const sp_val *tools,
						     int64_t max_tokens,
						     model_backend_token_fn on_token,
						     void *on_token_ctx);

/**
 * @brief Completes one canonical turn with a streamed message.
 *
 * @param self          The backend.
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @param tools         Vector of struct tool_definition *; may be NULL.
 * @param use_tools     Whether the tools are offered on this turn.
 * @param on_token      Liveness tick, called for each text delta; may be NULL.
 * @param on_token_ctx  Context of on_token.
 * @return The turn, with usage when the provider reported it; an error turn
 *         when the provider failed, returned a malformed block, or stopped
 *         inconsistently with its tool calls. NULL with a pending error.
 * @exception ValueError when the conversation holds a block of an unknown kind.
 * @exception KeyboardInterrupt when interrupted.
 */

struct model_turn *anthropic_backend_complete(struct anthropic_backend *self, const char *system,
					      const struct sp_vec *conversation,
					      const struct sp_vec *tools, bool use_tools,
					      model_backend_token_fn on_token, void *on_token_ctx);

/**
 * @brief The backend as the provider-neutral handle the harness passes around.
 *
 * @param self  The backend.
 * @return A handle of kind "anthropic_backend" whose entries call the
 *         functions above; its complete_messages entry ignores stop.
 */

struct model_backend *anthropic_backend_as_model_backend(struct anthropic_backend *self);

#endif
