/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider boundary for SPEAR model turns.
 *
 * This module knows nothing about tool execution, workspace policy, RAG,
 * persistence or UI. It translates a small canonical conversation to and
 * from a model provider only.
 */

#include <client/models/model_backend.h>

#include <math.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/models/anthropic_client.h>
#include <client/models/openai_client.h>
#include <client/models/thinking.h>

SP_EXC_DEFINE(ModelBackendConfigurationError, RuntimeError);

static const char *const stop_reason_values[] = {
	"end_turn", /* STOP_REASON_END_TURN */
	"tool_use", /* STOP_REASON_TOOL_USE */
	"max_tokens", /* STOP_REASON_MAX_TOKENS */
	"refusal", /* STOP_REASON_REFUSAL */
	"error", /* STOP_REASON_ERROR */
	"other", /* STOP_REASON_OTHER */
};
static_assert(STOP_REASON_END_TURN == 0 && STOP_REASON_TOOL_USE == 1 &&
	      STOP_REASON_MAX_TOKENS == 2 && STOP_REASON_REFUSAL == 3 && STOP_REASON_ERROR == 4 &&
	      STOP_REASON_OTHER == 5,
	      "the table follows the order of its enum");

/**
 * @brief The text value of a stop reason, as stored in transcripts.
 *
 * @param reason  The stop reason.
 * @return The value, e.g. "end_turn".
 */

const char *stop_reason_str(enum stop_reason reason)
{
	if ((size_t)reason >= SP_ARRAY_LEN(stop_reason_values))
		return "other";

	return stop_reason_values[reason];
}

/**
 * @brief Reads a stop reason from its text value.
 *
 * @param value  The text value; NULL matches nothing.
 * @param out    Receives the stop reason on success.
 * @return false when value names no stop reason.
 */

bool stop_reason_parse(const char *value, enum stop_reason *out)
{
	size_t i;

	if (!value)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(stop_reason_values); i++) {
		if (sp_streq(value, stop_reason_values[i])) {
			if (out)
				*out = (enum stop_reason)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Builds a tool call.
 *
 * @param id         Identifier of the call in the model's message.
 * @param name       Canonical tool name.
 * @param arguments  Dict of arguments; kept, not copied.
 * @return The tool call.
 */

struct model_tool_call *model_tool_call_new(const char *id, const char *name, sp_val *arguments)
{
	struct model_tool_call *self = SP_NEW(struct model_tool_call);

	self->id = id;
	self->name = name;
	self->arguments = arguments;

	return self;
}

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
				  enum stop_reason stop_reason, sp_val *usage, const char *error)
{
	struct model_turn *self = SP_NEW(struct model_turn);

	self->text = text ? text : "";
	self->tool_calls = tool_calls ? tool_calls : sp_vec_new();
	self->stop_reason = stop_reason;
	self->usage = usage;
	self->error = error;

	return self;
}

/**
 * @brief Builds a tool definition.
 *
 * @param name          Canonical tool name.
 * @param description   What the tool does, for the model.
 * @param input_schema  JSON Schema dict; kept, not copied.
 * @return The definition.
 */

struct tool_definition *tool_definition_new(const char *name, const char *description,
					    sp_val *input_schema)
{
	struct tool_definition *self = SP_NEW(struct tool_definition);

	self->name = name;
	self->description = description;
	self->input_schema = input_schema;

	return self;
}

/**
 * @brief Builds a text block.
 *
 * @param text  The text; NULL is stored as "".
 * @return The block.
 */

struct text_block *text_block_new(const char *text)
{
	struct text_block *self = SP_NEW(struct text_block);

	self->kind = CONTENT_BLOCK_TEXT;
	self->text = text ? text : "";

	return self;
}

/**
 * @brief Builds a tool-use block.
 *
 * @param id         Identifier of the call.
 * @param name       Canonical tool name.
 * @param arguments  Dict of arguments; kept, not copied.
 * @return The block.
 */

struct tool_use_block *tool_use_block_new(const char *id, const char *name, sp_val *arguments)
{
	struct tool_use_block *self = SP_NEW(struct tool_use_block);

	self->kind = CONTENT_BLOCK_TOOL_USE;
	self->id = id;
	self->name = name;
	self->arguments = arguments;

	return self;
}

/**
 * @brief Builds a tool-result block.
 *
 * @param tool_call_id  Identifier of the call this answers.
 * @param content       The result as the model reads it.
 * @param is_error      Whether the tool failed.
 * @return The block.
 */

struct tool_result_block *tool_result_block_new(const char *tool_call_id, const char *content,
						bool is_error)
{
	struct tool_result_block *self = SP_NEW(struct tool_result_block);

	self->kind = CONTENT_BLOCK_TOOL_RESULT;
	self->tool_call_id = tool_call_id;
	self->content = content;
	self->is_error = is_error;

	return self;
}

/**
 * @brief Whether a message's content holds a block of the given kind.
 *
 * @param content  Vector of struct content_block *.
 * @param kind     The kind looked for.
 * @return true when one block has that kind.
 */

static bool has_block(const struct sp_vec *content, enum content_block_kind kind)
{
	size_t i;

	for (i = 0; i < content->len; i++) {
		if (SP_VEC_AT(struct content_block, content, i)->kind == kind)
			return true;
	}

	return false;
}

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
						      const char *authored_by)
{
	struct conversation_message *self = SP_NEW(struct conversation_message);

	self->role = role;
	self->content = content ? content : sp_vec_new();
	self->authored_by = authored_by ? authored_by : "operator";

	if (sp_streq(role, "assistant") && has_block(self->content, CONTENT_BLOCK_TOOL_RESULT))
		return static_cast<struct conversation_message*>(sp_raise(&ValueError, "assistant messages cannot contain tool results"));

	if (sp_streq(role, "user") && has_block(self->content, CONTENT_BLOCK_TOOL_USE))
		return static_cast<struct conversation_message*>(sp_raise(&ValueError, "user messages cannot contain tool calls"));

	return self;
}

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
						     ...)
{
	struct sp_vec *content = sp_vec_new();
	void *block;
	va_list ap;

	va_start(ap, authored_by);

	while ((block = va_arg(ap, void *)))
		sp_vec_push(content, block);

	va_end(ap);

	return conversation_message_new(role, content, authored_by);
}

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
					  model_backend_token_fn on_token, void *on_token_ctx)
{
	return self->complete(self->self, system, conversation, tools, use_tools, on_token,
			      on_token_ctx);
}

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
						 void *stop_ctx)
{
	if (!self->complete_messages)
		return static_cast<struct raw_turn*>(sp_raise(&AttributeError, "'%s' object has no attribute 'complete_messages'",
				sp_or(self->kind, "model_backend")));

	return self->complete_messages(self->self, messages, tools, max_tokens, on_token,
				       on_token_ctx, stop, stop_ctx);
}

/**
 * @brief The name of the model the backend serves.
 *
 * @param self  The backend.
 * @return The name, or NULL when the provider could not be asked.
 */

const char *model_backend_discover_model_name(struct model_backend *self)
{
	return self->discover_model_name(self->self);
}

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

sp_val *model_backend_attr(const struct model_backend *self, const char *name)
{
	if (!self || !self->attr)
		return NULL;

	return self->attr(self->self, name);
}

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

struct sp_vec *model_backend_canonical_tools_from_openai(const sp_val *tools)
{
	struct sp_vec *result = sp_vec_new();
	sp_val *item, *function, *name, *parameters, *description;

	SPV_LIST_FOREACH(tools, item) {
		if (!spv_has(item, "function"))
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "'function'"));

		function = spv_get(item, "function");

		if (!spv_is_dict(function))
			return static_cast<struct sp_vec*>(sp_raise(&ValueError, "OpenAI tool definition has no function object"));

		if (!spv_has(function, "name"))
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "'name'"));

		name = spv_get(function, "name");
		description = spv_has(function, "description") ? spv_get(function, "description")
							       : spv_str("");

		if (!spv_has(function, "parameters"))
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "'parameters'"));

		parameters = spv_get(function, "parameters");
		sp_vec_push(result, tool_definition_new(spv_to_str(name), spv_to_str(description),
							parameters));
	}

	return result;
}

/*
 * A tool call the model WROTE instead of making: Qwen's XML form, with or
 * without its <tool_call> wrapper, or a bare {"name": ..., "arguments": ...}.
 * It is text and stays text. Only a call the API returns as a structured
 * tool call can run; recovering these into calls executed searches on a turn
 * that had been offered no tools at all, round after round.
 */

static const char written_call_re[] =
	"<tool_call>|<function=[\\w.]+>|\\{\\s*\"name\"\\s*:\\s*\"[\\w.]+\"\\s*,\\s*\"arguments\"\\s*:";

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

bool model_backend_textual_tool_call(const char *text)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile(written_call_re, 0);

	return sp_re_search(re, text ? text : "") != NULL;
}

/**
 * @brief The name an error type prints in an error line.
 *
 * The client libraries prefix some type names to keep them apart; the
 * prefix is not part of the name a reader sees.
 *
 * @param type  The error type.
 * @return Its printed name.
 */

static const char *exc_name(const struct sp_exc_type *type)
{
	const char *name = type ? type->name : "Exception";

	if (sp_startswith(name, "openai_"))
		return name + strlen("openai_");

	if (sp_startswith(name, "anthropic_"))
		return name + strlen("anthropic_");

	return name;
}

/**
 * @brief "<type>: <message>" for the pending error, then clears it.
 *
 * @return The text.
 */

static char *take_error_line(void)
{
	char *line = sp_fmt("%s: %s", exc_name(sp_err_type()), sp_or(sp_err_msg(), ""));

	sp_err_clear();

	return line;
}

/**
 * @brief The sleep used when the caller supplies none.
 *
 * @param ctx      Unused.
 * @param seconds  How long to wait.
 */

static void real_sleep(void *ctx, double seconds)
{
	sp_sleep(seconds);
}

/**
 * @brief Reads an environment variable as a float, as float() does.
 *
 * @param name  Variable name.
 * @param dflt  Text used when the variable is unset.
 * @param out   Receives the value.
 * @return 0, or -1 with a pending ValueError.
 */

static int env_float(const char *name, const char *dflt, double *out)
{
	const char *text = sp_env_get(name, dflt);

	if (!sp_parse_float(text, out))
		return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Reads an environment variable as an int, as int() does.
 *
 * @param name  Variable name.
 * @param dflt  Text used when the variable is unset.
 * @param out   Receives the value.
 * @return 0, or -1 with a pending ValueError.
 */

static int env_int(const char *name, const char *dflt, int64_t *out)
{
	const char *text = sp_env_get(name, dflt);

	if (!sp_parse_int(text, out))
		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Reads the thinking policy of the environment for a backend.
 *
 * @return The policy; NULL with a pending ModelBackendConfigurationError.
 */

static struct thinking_policy *thinking_from_env(void)
{
	struct thinking_policy *policy = thinking_policy_from_env(NULL);
	char *message;

	if (!policy && sp_err_is(&ThinkingConfigurationError)) {
		message = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<struct thinking_policy*>(sp_raise(&ModelBackendConfigurationError, "%s", message));
	}

	return policy;
}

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
			      const struct openai_compatible_backend_opts *opts)
{
	static const struct openai_compatible_backend_opts defaults = {};
	struct openai_compatible_backend *self = SP_NEW(struct openai_compatible_backend);

	if (!opts)
		opts = &defaults;

	self->client = client;
	self->model = !sp_empty(opts->model) ? opts->model
					      : sp_env_get("SPEAR_MODEL_NAME", "qwen4");

	if (opts->temperature)
		self->temperature = spv_as_float(opts->temperature, 0.0);
	else if (env_float("SPEAR_TEMP", "0.25", &self->temperature) < 0)
		return NULL;

	if (opts->max_tokens)
		self->max_tokens = spv_as_int(opts->max_tokens, 0);
	else if (env_int("SPEAR_MAX_TOKENS", "8192", &self->max_tokens) < 0)
		return NULL;

	self->sleep = opts->sleep_fn ? opts->sleep_fn : real_sleep;
	self->sleep_ctx = opts->sleep_fn ? opts->sleep_ctx : NULL;
	self->thinking = opts->thinking ? opts->thinking : thinking_from_env();

	if (!self->thinking)
		return NULL;

	self->thinking_label = thinking_policy_describe(self->thinking);
	self->streams_cancellably = true;

	return self;
}

/**
 * @brief The sampling fields sent with each request.
 *
 * Empty when the server's own configuration should apply, what a client that
 * states no sampling gets (SPEAR_SAMPLING=server). The agent core never comes
 * here: its requests carry no sampling at all.
 *
 * @param self  The backend.
 * @return A fresh dict of request fields.
 */

static sp_val *sampling(const struct openai_compatible_backend *self)
{
	if (sp_streq(sp_lower(sp_strip(sp_env_get("SPEAR_SAMPLING", ""))), "server"))
		return spv_dict();

	return spv_dict_of(
		"temperature", spv_float(self->temperature),
		"top_p", spv_float(0.8),
		"extra_body", spv_dict_of(
			"chat_template_kwargs", spv_dict_of("enable_thinking", spv_bool(false), NULL),
			"top_k", spv_int(20),
			"repeat_penalty", spv_float(1.05),
			"repetition_penalty", spv_float(1.05),
			NULL),
		NULL);
}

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
					    void *stop_ctx)
{
	struct model_backend_complete_raw_messages_opts opts =
		MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT;

	opts.on_token = on_token;
	opts.on_token_ctx = on_token_ctx;
	opts.sleep = self->sleep;
	opts.sleep_ctx = self->sleep_ctx;
	opts.thinking = self->thinking;
	opts.stop = stop;
	opts.stop_ctx = stop_ctx;

	return model_backend_complete_raw_messages(self->client, self->model, messages, tools,
						   max_tokens, &opts);
}

/**
 * @brief Asks the server which model it serves.
 *
 * @param self  The backend.
 * @return The id of the first model the server lists; NULL, with no error
 *         pending, when the server cannot be asked or lists none.
 */

const char *openai_compatible_backend_discover_model_name(struct openai_compatible_backend *self)
{
	sp_val *listing = openai_client_models_list(self->client);
	sp_val *data, *first;

	if (!listing) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return NULL;
	}

	data = spv_get(listing, "data");
	first = spv_is_list(data) && spv_len(data) ? spv_at(data, 0) : NULL;

	if (!spv_is_dict(first) || !spv_has(first, "id"))
		return NULL;

	return spv_to_str(spv_get(first, "id"));
}

/**
 * @brief Maps an OpenAI finish reason to a canonical stop reason.
 *
 * @param value      The finish reason, or NULL.
 * @param has_calls  Whether the turn returned tool calls.
 * @return The stop reason.
 */

static enum stop_reason openai_stop_reason(const char *value, bool has_calls)
{
	if (has_calls || sp_streq(value, "tool_calls"))
		return STOP_REASON_TOOL_USE;

	if (!value || sp_streq(value, "stop"))
		return STOP_REASON_END_TURN;

	if (sp_streq(value, "length"))
		return STOP_REASON_MAX_TOKENS;

	if (sp_streq(value, "content_filter"))
		return STOP_REASON_REFUSAL;

	return STOP_REASON_OTHER;
}

/**
 * @brief The OpenAI tool declarations of canonical tool definitions.
 *
 * @param tools  Vector of struct tool_definition *; may be NULL.
 * @return A fresh list.
 */

static sp_val *openai_tools(const struct sp_vec *tools)
{
	sp_val *result = spv_list();
	size_t i;

	for (i = 0; tools && i < tools->len; i++) {
		const struct tool_definition *tool = static_cast<const struct tool_definition*>(tools->items[i]);

		spv_append(result, spv_dict_of(
			"type", spv_str("function"),
			"function", spv_dict_of("name", spv_str(tool->name),
						"description", spv_str(tool->description),
						"parameters", spv_copy(tool->input_schema), NULL),
			NULL));
	}

	return result;
}

/**
 * @brief The OpenAI message list of a canonical conversation.
 *
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @return A fresh list.
 */

static sp_val *openai_messages(const char *system, const struct sp_vec *conversation)
{
	sp_val *messages = spv_list();
	size_t i, j;

	spv_append(messages, spv_dict_of("role", spv_str("system"), "content", spv_str(system),
					 NULL));

	for (i = 0; conversation && i < conversation->len; i++) {
		const struct conversation_message *message = static_cast<const struct conversation_message*>(conversation->items[i]);
		struct sp_buf *text = sp_buf_new();
		sp_val *calls = spv_list();
		sp_val *results = spv_list();

		for (j = 0; j < message->content->len; j++) {
			const struct content_block *block = static_cast<const struct content_block*>(message->content->items[j]);

			if (block->kind == CONTENT_BLOCK_TEXT) {
				sp_buf_add(text, ((const struct text_block *)block)->text);
			} else if (block->kind == CONTENT_BLOCK_TOOL_USE) {
				const struct tool_use_block *call = static_cast<const struct tool_use_block*>((const void *)block);

				spv_append(calls, spv_dict_of(
					"id", spv_str(call->id),
					"type", spv_str("function"),
					"function", spv_dict_of(
						"name", spv_str(call->name),
						"arguments", spv_str(sp_json_dumps(call->arguments)),
						NULL),
					NULL));
			} else {
				const struct tool_result_block *result = static_cast<const struct tool_result_block*>((const void *)block);

				spv_append(results, spv_dict_of(
					"role", spv_str("tool"),
					"tool_call_id", spv_str(result->tool_call_id),
					"content", spv_str(result->content), NULL));
			}
		}

		if (sp_streq(message->role, "assistant")) {
			sp_val *item = spv_dict_of("role", spv_str("assistant"),
						   "content", spv_str(sp_buf_str(text)), NULL);

			if (spv_len(calls))
				spv_set(item, "tool_calls", calls);

			spv_append(messages, item);
		} else if (spv_len(results)) {
			spv_extend(messages, results);
		} else {
			spv_append(messages, spv_dict_of("role", spv_str("user"),
							 "content", spv_str(sp_buf_str(text)),
							 NULL));
		}
	}

	return messages;
}

/**
 * @brief A tool call being assembled from streamed deltas.
 */

struct call_slot {
	int64_t index;       /**< Position the server gave the call. */
	const char *id;      /**< NULL until a delta carries one. */
	struct sp_buf *name; /**< Name fragments, joined. */
	struct sp_buf *arguments; /**< Argument fragments, joined. */
};

/**
 * @brief Returns the slot of a streamed call, creating it on first sight.
 *
 * @param calls  Map of str(index) to struct call_slot *.
 * @param index  The call's index.
 * @return The slot.
 */

static struct call_slot *call_slot_get(struct sp_map *calls, int64_t index)
{
	char *key = sp_int_str(index);
	struct call_slot *slot = static_cast<struct call_slot*>(sp_map_get(calls, key));

	if (!slot) {
		slot = SP_NEW(struct call_slot);
		slot->index = index;
		slot->name = sp_buf_new();
		slot->arguments = sp_buf_new();
		sp_map_set(calls, key, slot);
	}

	return slot;
}

/**
 * @brief Orders call slots by their index.
 *
 * @param a    A struct call_slot *.
 * @param b    A struct call_slot *.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int call_slot_cmp(const void *a, const void *b, void *ctx)
{
	const struct call_slot *x = static_cast<const struct call_slot*>(a), *y = static_cast<const struct call_slot*>(b);

	return (x->index > y->index) - (x->index < y->index);
}

/**
 * @brief The call slots in index order.
 *
 * @param calls  Map of str(index) to struct call_slot *.
 * @return Vector of struct call_slot *.
 */

static struct sp_vec *sorted_slots(const struct sp_map *calls)
{
	struct sp_vec *slots = sp_map_values(calls);

	sp_vec_sort(slots, call_slot_cmp, NULL);

	return slots;
}

/**
 * @brief Adds one streamed tool-call delta to its slot.
 *
 * @param calls  Map of str(index) to struct call_slot *.
 * @param item   The delta: {"index", "id", "function": {"name", "arguments"}}.
 */

static void add_tool_delta(struct sp_map *calls, const sp_val *item)
{
	struct call_slot *slot = call_slot_get(calls, spv_get_int(item, "index", 0));
	sp_val *function = spv_get(item, "function");

	if (spv_truthy(spv_get(item, "id")))
		slot->id = spv_to_str(spv_get(item, "id"));

	if (function && !spv_is_none(function)) {
		if (spv_truthy(spv_get(function, "name")))
			sp_buf_add(slot->name, spv_to_str(spv_get(function, "name")));

		if (spv_truthy(spv_get(function, "arguments")))
			sp_buf_add(slot->arguments, spv_to_str(spv_get(function, "arguments")));
	}
}

/**
 * @brief State of one streamed canonical turn.
 */

struct complete_state {
	struct sp_buf *text;
	struct sp_map *calls;      /**< str(index) -> struct call_slot *. */
	const char *finish_reason; /**< Last non-empty finish reason seen. */
	model_backend_token_fn on_token;
	void *on_token_ctx;
};

/**
 * @brief Ticks the caller's liveness callback.
 *
 * @param fn   The callback, or NULL.
 * @param ctx  Its context.
 * @return 0, or -1 when the callback left an error pending.
 */

static int tick(model_backend_token_fn fn, void *ctx)
{
	if (!fn)
		return 0;

	fn(ctx);

	return sp_err() ? -1 : 0;
}

/**
 * @brief Applies one chunk of a canonical turn's stream.
 *
 * @param ctx    The struct complete_state.
 * @param chunk  The chat completion chunk.
 * @return 0, or -1 when the liveness callback failed.
 */

static int complete_chunk(void *ctx, sp_val *chunk)
{
	struct complete_state *state = static_cast<struct complete_state*>(ctx);
	sp_val *choices = spv_get(chunk, "choices");
	sp_val *choice, *delta, *item;

	if (!spv_truthy(choices))
		return 0;

	choice = spv_at(choices, 0);

	if (spv_truthy(spv_get(choice, "finish_reason")))
		state->finish_reason = spv_to_str(spv_get(choice, "finish_reason"));

	delta = spv_get(choice, "delta");

	if (!delta || spv_is_none(delta))
		return 0;

	if (spv_truthy(spv_get(delta, "content"))) {
		sp_buf_add(state->text, spv_to_str(spv_get(delta, "content")));

		if (tick(state->on_token, state->on_token_ctx) < 0)
			return -1;
	}

	SPV_LIST_FOREACH(spv_get(delta, "tool_calls"), item) {
		add_tool_delta(state->calls, item);

		if (tick(state->on_token, state->on_token_ctx) < 0)
			return -1;
	}

	return 0;
}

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
						      void *on_token_ctx)
{
	struct complete_state state = { .text = sp_buf_new(), .calls = sp_map_new(),
					.on_token = on_token, .on_token_ctx = on_token_ctx };
	struct sp_vec *canonical_calls = sp_vec_new();
	struct sp_vec *slots;
	sp_val *kwargs, *arguments;
	bool streamed = false, opened;
	int malformed_retries = 0;
	int64_t status;
	int attempt;
	size_t i;

	kwargs = spv_dict_of("model", spv_str(self->model),
			     "messages", openai_messages(system, conversation),
			     "max_tokens", spv_int(self->max_tokens),
			     "stream", spv_bool(true), NULL);
	spv_update(kwargs, sampling(self));

	if (use_tools)
		spv_set(kwargs, "tools", openai_tools(tools));

	/*
	 * One call both opens and reads the stream: an error before the stream
	 * opened is one of the request's, retried here; one after is the
	 * reading's, reported in the turn.
	 */

	for (attempt = 0; attempt < 120; attempt++) {
		opened = false;

		if (openai_client_chat_completions_stream(self->client, kwargs, complete_chunk,
							  &state, &opened) == 0) {
			streamed = true;
			break;
		}

		if (opened) {
			if (sp_err_is(&APIConnectionError) || sp_err_is(&APITimeoutError) ||
			    sp_err_is(&openai_TransportError))
				return model_turn_new(sp_buf_str(state.text), NULL,
						      STOP_REASON_ERROR, NULL, take_error_line());

			return NULL;
		}

		if (sp_err_is(&APIStatusError)) {
			status = openai_client_err_status_code();

			if (status == 503 && sp_contains(sp_lower(sp_err_msg()), "loading")) {
				sp_err_clear();
				self->sleep(self->sleep_ctx, 5);
				SP_PROPAGATE(NULL);
				continue;
			}

			if (status == 500 && sp_contains(sp_lower(sp_err_msg()), "tool call")) {
				malformed_retries++;

				if (malformed_retries <= 3) {
					sp_err_clear();
					self->sleep(self->sleep_ctx, 1);
					SP_PROPAGATE(NULL);
					continue;
				}

				sp_err_clear();

				return model_turn_new(
					"", NULL, STOP_REASON_ERROR, NULL,
					"model kept emitting an unparseable tool call");
			}

			return NULL;
		}

		if (sp_err_is(&APIConnectionError)) {
			sp_err_clear();
			self->sleep(self->sleep_ctx, 5);
			SP_PROPAGATE(NULL);
			continue;
		}

		return NULL;
	}

	if (!streamed)
		return model_turn_new("", NULL, STOP_REASON_ERROR, NULL,
				      "model never became ready");

	slots = sorted_slots(state.calls);

	for (i = 0; i < slots->len; i++) {
		struct call_slot *slot = static_cast<struct call_slot*>(slots->items[i]);
		const char *raw = sp_buf_str(slot->arguments);
		const char *label = !sp_empty(sp_buf_str(slot->name)) ? sp_buf_str(slot->name)
								      : sp_int_str(slot->index);

		arguments = sp_json_loads(sp_empty(raw) ? "{}" : raw);

		if (!arguments && sp_err_is(&JSONDecodeError)) {
			sp_err_clear();

			return model_turn_new(sp_buf_str(state.text), NULL, STOP_REASON_ERROR, NULL,
					      sp_fmt("invalid JSON arguments for tool %s", label));
		}

		SP_PROPAGATE(NULL);

		if (!spv_is_dict(arguments))
			return model_turn_new(sp_buf_str(state.text), NULL, STOP_REASON_ERROR, NULL,
					      sp_fmt("non-object arguments for tool %s", label));

		sp_vec_push(canonical_calls,
			    model_tool_call_new(slot->id ? slot->id
							 : sp_fmt("call_%lld", (long long)slot->index),
						sp_buf_str(slot->name), arguments));
	}

	return model_turn_new(sp_buf_str(state.text), canonical_calls,
			      openai_stop_reason(state.finish_reason, canonical_calls->len > 0),
			      NULL, NULL);
}

/**
 * @brief Handle entry: complete of the OpenAI-compatible backend.
 *
 * @param self          The struct openai_compatible_backend.
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @param tools         Vector of struct tool_definition *.
 * @param use_tools     Whether the tools are offered.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @return The turn; NULL with a pending error.
 */

static struct model_turn *openai_entry_complete(void *self, const char *system,
						const struct sp_vec *conversation,
						const struct sp_vec *tools, bool use_tools,
						model_backend_token_fn on_token, void *on_token_ctx)
{
	return openai_compatible_backend_complete(static_cast<struct openai_compatible_backend*>(self), system, conversation, tools, use_tools,
						  on_token, on_token_ctx);
}

/**
 * @brief Handle entry: complete_messages of the OpenAI-compatible backend.
 *
 * @param self          The struct openai_compatible_backend.
 * @param messages      OpenAI-format messages.
 * @param tools         OpenAI tool declarations.
 * @param max_tokens    Reply cap.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @param stop          Cancellation poll.
 * @param stop_ctx      Its context.
 * @return The raw turn; NULL with a pending error.
 */

static struct raw_turn *openai_entry_complete_messages(void *self, const sp_val *messages,
						       const sp_val *tools, int64_t max_tokens,
						       model_backend_token_fn on_token,
						       void *on_token_ctx,
						       model_backend_stop_fn stop, void *stop_ctx)
{
	return openai_compatible_backend_complete_messages(static_cast<struct openai_compatible_backend*>(self), messages, tools, max_tokens,
							   on_token, on_token_ctx, stop, stop_ctx);
}

/**
 * @brief Handle entry: discover_model_name of the OpenAI-compatible backend.
 *
 * @param self  The struct openai_compatible_backend.
 * @return The model name, or NULL.
 */

static const char *openai_entry_discover(void *self)
{
	return openai_compatible_backend_discover_model_name(static_cast<struct openai_compatible_backend*>(self));
}

/**
 * @brief Handle entry: the attributes of the OpenAI-compatible backend.
 *
 * @param self  The struct openai_compatible_backend.
 * @param name  Attribute name.
 * @return The value, or NULL when there is no such attribute.
 */

static sp_val *openai_entry_attr(void *self, const char *name)
{
	struct openai_compatible_backend *backend = static_cast<struct openai_compatible_backend*>(self);

	if (sp_streq(name, "model"))
		return spv_str(backend->model);

	if (sp_streq(name, "max_tokens"))
		return spv_int(backend->max_tokens);

	if (sp_streq(name, "temperature"))
		return spv_float(backend->temperature);

	if (sp_streq(name, "thinking_label"))
		return spv_str(backend->thinking_label);

	if (sp_streq(name, "streams_cancellably"))
		return spv_bool(backend->streams_cancellably);

	if (sp_streq(name, "client"))
		return spv_ptr(backend->client, "openai_client");

	if (sp_streq(name, "thinking"))
		return spv_ptr(backend->thinking, "thinking_policy");

	return NULL;
}

/**
 * @brief The backend as the provider-neutral handle the harness passes around.
 *
 * @param self  The backend.
 * @return A handle of kind "openai_compatible_backend" whose entries call
 *         the functions above.
 */

struct model_backend *openai_compatible_backend_as_model_backend(
	struct openai_compatible_backend *self)
{
	struct model_backend *handle = SP_NEW(struct model_backend);

	handle->self = self;
	handle->kind = "openai_compatible_backend";
	handle->complete = openai_entry_complete;
	handle->complete_messages = openai_entry_complete_messages;
	handle->discover_model_name = openai_entry_discover;
	handle->attr = openai_entry_attr;

	return handle;
}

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
			      sp_val *metrics)
{
	struct raw_turn *self = SP_NEW(struct raw_turn);

	self->text = text ? text : "";
	self->calls = calls ? calls : spv_list();
	self->finish_reason = finish_reason;
	self->reasoning = reasoning ? reasoning : "";
	self->usage = usage;
	self->error = error;
	self->metrics = metrics;

	return self;
}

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

const struct sp_strv *model_backend_call_metrics(void)
{
	static struct sp_strv *names;

	if (!names)
		names = sp_strv_of("ttft_ms", "prompt_tokens", "cached_prompt_tokens",
				   "prefill_tokens", "prefill_ms", "generation_ms",
				   "prompt_tokens_per_s", "generation_tokens_per_s",
				   "generated_tokens", "reasoning_tokens", "answer_tokens",
				   "tool_call_tokens", NULL);

	return names;
}

/**
 * @brief The measurements of one streamed call, from what llama.cpp reports.
 *
 * With timings_per_token every chunk carries predicted_n, the tokens
 * generated so far, so each token is counted with the part of the reply
 * (reasoning, answer, tool call) whose chunk released it. Tags the server
 * holds back (the end of thinking, tool-call markup) count with the part
 * that follows them.
 */

struct call_meter {
	const struct thinking_policy *thinking;
	double started;  /**< Wall-clock start, Unix seconds. */
	double t0;       /**< Monotonic start. */
	double first;    /**< Monotonic time of the first output; valid when has_first. */
	bool has_first;
	int64_t reasoning; /**< Tokens counted with the reasoning. */
	int64_t answer;    /**< Tokens counted with the answer. */
	int64_t tool_call; /**< Tokens counted with tool calls. */
	int64_t seen_n;
	bool per_token;
	sp_val *timings; /**< Last "timings" object seen, or NULL. */
	sp_val *usage;   /**< Usage counts with cached_tokens, or NULL. */
};

/**
 * @brief Starts measuring a call.
 *
 * @param thinking  The policy the call runs under.
 * @return The meter.
 */

static struct call_meter *call_meter_new(const struct thinking_policy *thinking)
{
	struct call_meter *self = SP_NEW(struct call_meter);

	self->thinking = thinking;
	self->started = sp_time_now();
	self->t0 = sp_time_monotonic();

	return self;
}

/**
 * @brief Records one chunk, released by the given part of the reply.
 *
 * @param self   The meter.
 * @param chunk  The chunk.
 * @param part   "reasoning", "answer", "tool_call", or NULL for a chunk that
 *               released no output.
 */

static void call_meter_chunk(struct call_meter *self, const sp_val *chunk, const char *part)
{
	sp_val *timings = spv_get(chunk, "timings");
	sp_val *count;
	int64_t n, added;

	if (spv_truthy(timings))
		self->timings = timings;

	if (!part)
		return;

	if (!self->has_first) {
		self->first = sp_time_monotonic();
		self->has_first = true;
	}

	count = spv_get(timings, "predicted_n");

	if (spv_is_int(count) || spv_is_bool(count)) {
		n = spv_is_bool(count) ? count->u.b : count->u.i;
		self->per_token = true;
		added = n - self->seen_n > 0 ? n - self->seen_n : 0;

		if (sp_streq(part, "reasoning"))
			self->reasoning += added;
		else if (sp_streq(part, "answer"))
			self->answer += added;
		else
			self->tool_call += added;

		if (n > self->seen_n)
			self->seen_n = n;
	}
}

/**
 * @brief Rounds to one decimal, as a measurement in milliseconds is kept.
 *
 * @param value  The value.
 * @return The rounded value.
 */

static double round1(double value)
{
	return nearbyint(value * 10.0) / 10.0;
}

/**
 * @brief An instant as an ISO 8601 UTC time with milliseconds.
 *
 * @param seconds  Unix seconds.
 * @return E.g. "2026-01-02T03:04:05.678+00:00".
 */

static char *iso_utc_ms(double seconds)
{
	struct sp_datetime dt;

	sp_datetime_fromtimestamp(seconds, true, &dt);

	return sp_datetime_isoformat(&dt, 'T', "milliseconds");
}

/**
 * @brief Looks a key up in a dict, falling back to a default when absent.
 *
 * @param d     The dict, or NULL.
 * @param key   The key.
 * @param dflt  Returned when the key is absent.
 * @return The value, which may be None.
 */

static sp_val *get_or(const sp_val *d, const char *key, sp_val *dflt)
{
	return spv_has(d, key) ? spv_get(d, key) : dflt;
}

/**
 * @brief The measurements of the call.
 *
 * @param self       The meter.
 * @param finish     The finish reason, or NULL.
 * @param attempts   Attempts made.
 * @param cancelled  Whether the stop function closed the stream.
 * @param timed_out  Whether the last failure was a timeout.
 * @param error      The call's error, or NULL.
 * @return A fresh dict.
 */

static sp_val *call_meter_result(struct call_meter *self, const char *finish, int64_t attempts,
				 bool cancelled, bool timed_out, const char *error)
{
	sp_val *timings = self->timings ? self->timings : spv_dict();
	sp_val *usage = self->usage ? self->usage : spv_dict();
	sp_val *generated = get_or(usage, "completion_tokens", spv_get(timings, "predicted_n"));
	const struct sp_strv *names = model_backend_call_metrics();
	sp_val *found, *metrics, *unavailable;
	double ended;
	size_t i;

	found = spv_dict_of(
		"ttft_ms", self->has_first ? spv_float(round1((self->first - self->t0) * 1000))
					   : NULL,
		"prompt_tokens", spv_get(usage, "prompt_tokens"),
		"cached_prompt_tokens", get_or(timings, "cache_n", spv_get(usage, "cached_tokens")),
		"prefill_tokens", spv_get(timings, "prompt_n"),
		"prefill_ms", spv_get(timings, "prompt_ms"),
		"generation_ms", spv_get(timings, "predicted_ms"),
		"prompt_tokens_per_s", spv_get(timings, "prompt_per_second"),
		"generation_tokens_per_s", spv_get(timings, "predicted_per_second"),
		"generated_tokens", generated,
		NULL);

	if (self->per_token && !cancelled) {
		spv_set_int(found, "reasoning_tokens", self->reasoning);
		spv_set_int(found, "answer_tokens", self->answer);
		spv_set_int(found, "tool_call_tokens", self->tool_call);
	}

	metrics = spv_dict();

	for (i = 0; i < names->len; i++)
		spv_set(metrics, names->items[i], spv_get(found, names->items[i]));

	ended = sp_time_now();
	unavailable = spv_list();

	for (i = 0; i < names->len; i++) {
		if (spv_is_none(spv_get(metrics, names->items[i])))
			spv_append(unavailable, spv_str(names->items[i]));
	}

	spv_set_str(metrics, "started", iso_utc_ms(self->started));
	spv_set_str(metrics, "ended", iso_utc_ms(ended));
	spv_set_float(metrics, "wall_ms", round1((sp_time_monotonic() - self->t0) * 1000));
	spv_set(metrics, "finish_reason", finish ? spv_str(finish) : NULL);
	spv_set_int(metrics, "attempts", attempts);
	spv_set_bool(metrics, "cancelled", cancelled);
	spv_set_bool(metrics, "timed_out", timed_out);
	spv_set(metrics, "error", error ? spv_str(error) : NULL);
	spv_set(metrics, "thinking", thinking_policy_as_metadata(self->thinking));
	spv_set(metrics, "reasoning_budget_reached",
		thinking_policy_reached(self->thinking, spv_get(metrics, "reasoning_tokens")));
	spv_set(metrics, "unavailable", unavailable);

	return metrics;
}

/**
 * @brief Whether llama.cpp's per-token timings are asked for.
 *
 * @return false when SPEAR_TOKEN_TIMINGS is 0, off or no.
 */

static bool token_timings_requested(void)
{
	const char *value = sp_lower(sp_strip(sp_env_get("SPEAR_TOKEN_TIMINGS", "1")));

	return !sp_streq(value, "0") && !sp_streq(value, "off") && !sp_streq(value, "no");
}

/**
 * @brief State of one streamed raw call.
 */

struct raw_state {
	struct sp_buf *text;
	struct sp_buf *reasoning;
	struct sp_map *calls;  /**< str(index) -> struct call_slot *. */
	const char *finish;
	sp_val *usage;
	struct call_meter *meter;
	bool cancelled;        /**< The stop function closed the stream. */
	const struct model_backend_complete_raw_messages_opts *opts;
};

/**
 * @brief Applies one chunk of a raw call's stream.
 *
 * @param ctx    The struct raw_state.
 * @param chunk  The chat completion chunk.
 * @return 0 to go on, 1 when the stop function asks to close the stream, -1
 *         when the liveness callback failed.
 */

static int raw_chunk(void *ctx, sp_val *chunk)
{
	struct raw_state *state = static_cast<struct raw_state*>(ctx);
	const struct model_backend_complete_raw_messages_opts *opts = state->opts;
	sp_val *usage, *details, *choices, *choice, *delta, *extra, *item;
	const char *part = NULL;

	if (opts->stop && opts->stop(opts->stop_ctx)) {
		state->cancelled = true;

		return 1;
	}

	usage = spv_get(chunk, "usage");

	if (spv_truthy(usage)) {
		details = spv_get(usage, "prompt_tokens_details");
		state->usage = spv_dict_of(
			"prompt_tokens", get_or(usage, "prompt_tokens", spv_int(0)),
			"completion_tokens", get_or(usage, "completion_tokens", spv_int(0)), NULL);
		state->meter->usage = spv_copy(state->usage);
		spv_set(state->meter->usage, "cached_tokens", spv_get(details, "cached_tokens"));
	}

	choices = spv_get(chunk, "choices");

	if (!spv_truthy(choices)) {
		call_meter_chunk(state->meter, chunk, NULL);

		return 0;
	}

	choice = spv_at(choices, 0);

	if (spv_truthy(spv_get(choice, "finish_reason")))
		state->finish = spv_to_str(spv_get(choice, "finish_reason"));

	delta = spv_get(choice, "delta");

	if (!delta || spv_is_none(delta)) {
		call_meter_chunk(state->meter, chunk, NULL);

		return 0;
	}

	if (spv_truthy(spv_get(delta, "content"))) {
		sp_buf_add(state->text, spv_to_str(spv_get(delta, "content")));
		part = "answer";

		if (tick(opts->on_token, opts->on_token_ctx) < 0)
			return -1;
	}

	extra = spv_get(delta, "reasoning_content");

	/*
	 * Thinking is output too: without the tick, the liveness watchdog
	 * cancels a turn whose model reasons past its limit while the server is
	 * streaming.
	 */

	if (spv_truthy(extra)) {
		sp_buf_add(state->reasoning, spv_to_str(extra));
		part = part ? part : "reasoning";

		if (tick(opts->on_token, opts->on_token_ctx) < 0)
			return -1;
	}

	SPV_LIST_FOREACH(spv_get(delta, "tool_calls"), item) {
		add_tool_delta(state->calls, item);
		part = "tool_call";

		if (tick(opts->on_token, opts->on_token_ctx) < 0)
			return -1;
	}

	call_meter_chunk(state->meter, chunk, part);

	return 0;
}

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
				    const struct model_backend_complete_raw_messages_opts *opts)
{
	static const struct model_backend_complete_raw_messages_opts defaults =
		MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT;
	const struct thinking_policy *thinking;
	model_backend_sleep_fn sleep;
	void *sleep_ctx;
	sp_val *kwargs, *fields, *calls;
	const char *failure = "model call failed";
	struct call_meter *meter;
	struct raw_state state;
	struct sp_vec *slots;
	bool timed_out = false, opened;
	int64_t attempt = 0, status;
	double delay;
	char *error;
	size_t i;

	if (!opts)
		opts = &defaults;

	thinking = opts->thinking ? opts->thinking : thinking_policy_new(NULL, NULL);
	sleep = opts->sleep ? opts->sleep : real_sleep;
	sleep_ctx = opts->sleep ? opts->sleep_ctx : NULL;

	kwargs = spv_dict_of("model", spv_str(model),
			     "messages", spv_copy(messages ? messages : spv_list()),
			     "max_tokens", spv_int(max_tokens),
			     "stream", spv_bool(true),
			     "stream_options", spv_dict_of("include_usage", spv_bool(true), NULL),
			     "timeout", spv_float(opts->timeout), NULL);
	fields = thinking_policy_request_fields(thinking);

	if (token_timings_requested())
		spv_set_bool(fields, "timings_per_token", true);

	if (spv_len(fields))
		spv_set(kwargs, "extra_body", fields);

	if (spv_truthy(tools))
		spv_set(kwargs, "tools", spv_copy(tools));

	meter = call_meter_new(thinking);

	while (attempt < opts->attempts) {
		meter = call_meter_new(thinking);
		memset(&state, 0, sizeof(state));
		state.text = sp_buf_new();
		state.reasoning = sp_buf_new();
		state.calls = sp_map_new();
		state.meter = meter;
		state.opts = opts;
		opened = false;

		if (openai_client_chat_completions_stream(client, kwargs, raw_chunk, &state,
							  &opened) == 0) {
			if (state.cancelled)
				return raw_turn_new(
					sp_buf_str(state.text), NULL, NULL,
					sp_buf_str(state.reasoning), state.usage,
					MODEL_BACKEND_CANCELLED_WHILE_STREAMING,
					call_meter_result(meter, NULL, attempt + 1, true, false,
							  NULL));

			calls = spv_list();
			slots = sorted_slots(state.calls);

			for (i = 0; i < slots->len; i++) {
				struct call_slot *slot = static_cast<struct call_slot*>(slots->items[i]);

				spv_append(calls, spv_dict_of(
					"id", spv_str(slot->id ? slot->id
							       : sp_fmt("call_%lld",
									(long long)slot->index)),
					"name", spv_str(sp_buf_str(slot->name)),
					"arguments", spv_str(sp_buf_str(slot->arguments)), NULL));
			}

			return raw_turn_new(sp_buf_str(state.text), calls, state.finish,
					    sp_buf_str(state.reasoning), state.usage, NULL,
					    call_meter_result(meter, state.finish, attempt + 1,
							      false, false, NULL));
		}

		if (sp_err_is(&APIStatusError)) {
			status = openai_client_err_status_code();

			if (status == 503 && sp_contains(sp_lower(sp_err_msg()), "loading")) {
				sp_err_clear();
				sleep(sleep_ctx, 5);
				SP_PROPAGATE(NULL);
				continue;
			}

			if (status < 500 && status != 408 && status != 429) {
				error = sp_fmt("HTTP %lld: %s", (long long)status, sp_err_msg());
				sp_err_clear();

				return raw_turn_new("", NULL, NULL, NULL, NULL, error,
						    call_meter_result(meter, NULL, attempt + 1,
								      false, false, error));
			}

			failure = sp_fmt("HTTP %lld: %s", (long long)status, sp_err_msg());
			sp_err_clear();
		} else if (sp_err_is(&APIConnectionError) || sp_err_is(&openai_TransportError)) {
			/*
			 * Errors raised when the request is sent come wrapped;
			 * a connection cut mid-answer surfaces as a bare
			 * transport error.
			 */

			timed_out = sp_err_is(&APITimeoutError) ||
				    sp_err_is(&openai_TimeoutException);
			failure = take_error_line();
		} else {
			return NULL;
		}

		attempt++;

		if (attempt < opts->attempts) {
			delay = 2.0 * pow(2.0, (double)(attempt - 1));

			if (delay > 60)
				delay = 60;

			sleep(sleep_ctx, delay + sp_random_uniform(NULL, 0, delay * 0.5));
			SP_PROPAGATE(NULL);
		}
	}

	return raw_turn_new("", NULL, NULL, NULL, NULL, failure,
			    call_meter_result(meter, NULL, attempt, false, timed_out, failure));
}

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

bool model_backend_anthropic_credentials_available(void)
{
	struct anthropic_credentials *resolved;

	if (!sp_empty(sp_env_get("ANTHROPIC_API_KEY", NULL)))
		return true;

	resolved = anthropic_client_default_credentials(NULL);

	if (!resolved) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return false;
	}

	/*
	 * Selecting a profile is NOT holding a credential: a sign-out leaves
	 * the config behind and the chain still resolves it. Minting settles
	 * it: cached while the token is valid, a refresh when it is not, an
	 * error when there is nothing to mint from.
	 */

	if (!anthropic_credentials_token(resolved, false)) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return false;
	}

	return true;
}

/*
 * Prompt caching is a prefix contract: a marked block caches everything up
 * to and including itself. The adapter therefore marks what it has observed
 * to be stable (tools sent unchanged since the previous call, and the
 * longest common prefix of the two system strings) rather than what a
 * caller promises.
 *
 * A breakpoint below the model's minimum cacheable prefix is silently
 * ignored, so a short prefix is not marked at all; the threshold keeps a
 * marked block above the floor at four characters per token.
 */

#define MIN_CACHE_CHARS 6000

/**
 * @brief A fresh {"type": "ephemeral"} cache marker.
 *
 * @return The dict.
 */

static sp_val *cache_control(void)
{
	return spv_dict_of("type", spv_str("ephemeral"), NULL);
}

/**
 * @brief The opening of current that also opened the previous call.
 *
 * The system text is composed with its stable layers first, so what two
 * consecutive calls share really is a prefix. The cut is moved back to the
 * last line break: a breakpoint inside a sentence buys nothing.
 *
 * @param previous  The previous system text, or NULL.
 * @param current   This call's system text.
 * @return The shared prefix, ending with a line break, or "".
 */

static char *stable_system_prefix(const char *previous, const char *current)
{
	size_t index = 0;
	ssize_t cut;

	if (sp_empty(previous))
		return sp_strdup("");

	while (previous[index] && current[index] && previous[index] == current[index])
		index++;

	for (cut = (ssize_t)index - 1; cut >= 0 && current[cut] != '\n'; cut--)
		;

	return sp_strndup(current, (size_t)(cut + 1));
}

/**
 * @brief The name Anthropic will accept for a tool.
 *
 * The provider constrains a tool name to [a-zA-Z0-9_-]; the canonical
 * registry uses dots. The name is translated at this boundary only.
 *
 * @param name  The canonical name.
 * @return The wire name.
 */

static char *wire_name(const char *name)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile("[^a-zA-Z0-9_-]", 0);

	return sp_re_sub(re, "_", name ? name : "", 0);
}

/**
 * @brief The tool payload of canonical definitions, recording renamed tools.
 *
 * @param self   The backend.
 * @param tools  Vector of struct tool_definition *; may be NULL.
 * @return A fresh list.
 */

static sp_val *anthropic_tools(struct anthropic_backend *self, const struct sp_vec *tools)
{
	sp_val *payload = spv_list();
	size_t i;

	for (i = 0; tools && i < tools->len; i++) {
		const struct tool_definition *tool = static_cast<const struct tool_definition*>(tools->items[i]);
		char *wire = wire_name(tool->name);

		if (!sp_streq(wire, tool->name))
			sp_map_set(self->canonical_names, wire, (void *)tool->name);

		spv_append(payload, spv_dict_of("name", spv_str(wire),
						"description", spv_str(tool->description),
						"input_schema", spv_copy(tool->input_schema),
						NULL));
	}

	return payload;
}

/**
 * @brief The tool schemas, with the last one marked when it is a repeat.
 *
 * The whole tool block is one prefix, so marking the final entry caches
 * every schema before it. The unmarked payload is what gets remembered.
 *
 * @param self     The backend.
 * @param payload  List of tool dicts.
 * @return payload, or a copy whose last entry carries a cache marker.
 */

static sp_val *cached_tools(struct anthropic_backend *self, sp_val *payload)
{
	bool repeated = self->previous_tools && spv_eq(payload, self->previous_tools);
	sp_val *marked, *last;

	self->previous_tools = payload;

	if (!repeated || sp_cplen(sp_json_dumps(payload)) < MIN_CACHE_CHARS)
		return payload;

	marked = spv_copy(payload);
	last = spv_copy(spv_at(marked, -1));
	spv_set(last, "cache_control", cache_control());
	spv_pop(marked, -1);
	spv_append(marked, last);

	return marked;
}

/**
 * @brief The system text, split at the cache boundary when there is one.
 *
 * Below the threshold the plain string is returned unchanged.
 *
 * @param self    The backend.
 * @param system  This call's system text.
 * @return A str value, or a list of text blocks whose first is marked.
 */

static sp_val *cached_system(struct anthropic_backend *self, const char *system)
{
	char *stable = stable_system_prefix(self->previous_system, system);
	const char *volatile_part;
	sp_val *blocks;

	self->previous_system = system;

	if (sp_cplen(stable) < MIN_CACHE_CHARS)
		return spv_str(system);

	blocks = spv_list_of(1, spv_dict_of("type", spv_str("text"), "text", spv_str(stable),
					    "cache_control", cache_control(), NULL));
	volatile_part = system + strlen(stable);

	/*
	 * The tail is the working-state projection, the retrieved chunks and
	 * the summaries: rebuilt every turn by design, and never cached.
	 */

	if (*volatile_part)
		spv_append(blocks, spv_dict_of("type", spv_str("text"),
					       "text", spv_str(volatile_part), NULL));

	return blocks;
}

/**
 * @brief The Messages API list of a canonical conversation.
 *
 * Empty text blocks are dropped and so are messages left without content:
 * the provider refuses both.
 *
 * @param conversation  Vector of struct conversation_message *.
 * @return A fresh list; NULL with a pending error.
 * @exception ValueError for a block of an unknown kind.
 */

static sp_val *anthropic_messages(const struct sp_vec *conversation)
{
	sp_val *messages = spv_list();
	size_t i, j;

	for (i = 0; conversation && i < conversation->len; i++) {
		const struct conversation_message *message = static_cast<const struct conversation_message*>(conversation->items[i]);
		sp_val *content = spv_list();

		for (j = 0; j < message->content->len; j++) {
			const struct content_block *block = static_cast<const struct content_block*>(message->content->items[j]);

			if (block->kind == CONTENT_BLOCK_TEXT) {
				const struct text_block *text = static_cast<const struct text_block*>((const void *)block);

				if (!sp_empty(text->text))
					spv_append(content, spv_dict_of("type", spv_str("text"),
									"text", spv_str(text->text),
									NULL));
			} else if (block->kind == CONTENT_BLOCK_TOOL_USE) {
				const struct tool_use_block *call = static_cast<const struct tool_use_block*>((const void *)block);

				spv_append(content, spv_dict_of(
					"type", spv_str("tool_use"), "id", spv_str(call->id),
					"name", spv_str(wire_name(call->name)),
					"input", spv_copy(call->arguments), NULL));
			} else if (block->kind == CONTENT_BLOCK_TOOL_RESULT) {
				const struct tool_result_block *result = static_cast<const struct tool_result_block*>((const void *)block);
				sp_val *item = spv_dict_of(
					"type", spv_str("tool_result"),
					"tool_use_id", spv_str(result->tool_call_id),
					"content", spv_str(result->content), NULL);

				if (result->is_error)
					spv_set_bool(item, "is_error", true);

				spv_append(content, item);
			} else {
				return static_cast<sp_val*>(sp_raise(&ValueError,
						"unsupported canonical content block: %d",
						(int)block->kind));
			}
		}

		if (spv_len(content))
			spv_append(messages, spv_dict_of("role", spv_str(message->role),
							 "content", content, NULL));
	}

	return messages;
}

/**
 * @brief Maps an Anthropic stop reason to a canonical one.
 *
 * @param value      The provider's stop reason, or NULL.
 * @param has_calls  Whether the message held tool calls.
 * @return The stop reason.
 */

static enum stop_reason anthropic_stop_reason(const char *value, bool has_calls)
{
	if (has_calls && sp_streq(value, "tool_use"))
		return STOP_REASON_TOOL_USE;

	if (sp_streq(value, "end_turn"))
		return STOP_REASON_END_TURN;

	if (sp_streq(value, "max_tokens"))
		return STOP_REASON_MAX_TOKENS;

	if (sp_streq(value, "refusal"))
		return STOP_REASON_REFUSAL;

	if (sp_streq(value, "model_context_window_exceeded"))
		return STOP_REASON_ERROR;

	return STOP_REASON_OTHER;
}

/**
 * @brief Whether a value counts as an integer.
 *
 * @param v  The value.
 * @return true for an int or a bool.
 */

static bool is_int(const sp_val *v)
{
	return spv_is_int(v) || spv_is_bool(v);
}

/**
 * @brief The token counts of a final message.
 *
 * The cache counts are reported only when the provider sends them, so a
 * turn that was not cached carries the same two keys it always did.
 *
 * @param message  The final message.
 * @return A dict of ints, or NULL when the counts are missing.
 */

static sp_val *anthropic_usage(const sp_val *message)
{
	static const char *const cache_names[] = { "cache_creation_input_tokens",
						   "cache_read_input_tokens" };
	sp_val *usage = spv_get(message, "usage");
	sp_val *input_tokens, *output_tokens, *counts, *value;
	size_t i;

	if (!usage || spv_is_none(usage))
		return NULL;

	input_tokens = spv_get(usage, "input_tokens");
	output_tokens = spv_get(usage, "output_tokens");

	if (!is_int(input_tokens) || !is_int(output_tokens))
		return NULL;

	counts = spv_dict_of("input_tokens", spv_int(spv_as_int(input_tokens, 0)),
			     "output_tokens", spv_int(spv_as_int(output_tokens, 0)), NULL);

	for (i = 0; i < SP_ARRAY_LEN(cache_names); i++) {
		value = spv_get(usage, cache_names[i]);

		if (is_int(value))
			spv_set_int(counts, cache_names[i], spv_as_int(value, 0));
	}

	return counts;
}

/**
 * @brief Appends blocks to the converted history, merging same-role neighbours.
 *
 * @param out     The converted message list.
 * @param role    Role of the blocks.
 * @param blocks  List of content blocks.
 */

static void from_wire_add(sp_val *out, const char *role, sp_val *blocks)
{
	sp_val *last;

	if (!spv_len(blocks))
		return;

	last = spv_len(out) ? spv_at(out, -1) : NULL;

	if (last && sp_streq(spv_get_str(last, "role"), role))
		spv_extend(spv_get(last, "content"), blocks);
	else
		spv_append(out, spv_dict_of("role", spv_str(role), "content", spv_copy(blocks),
					    NULL));
}

/**
 * @brief The system text and the Messages API list of an OpenAI-format history.
 *
 * The leading system messages are the system prompt. One that comes later
 * stays in place, as user text. Tool results that follow one another answer
 * the same assistant turn and travel in one message, and two messages of the
 * same role are merged, since the roles alternate.
 *
 * @param self      The backend.
 * @param messages  List of OpenAI-format message dicts.
 * @param system    Receives the system text.
 * @return The converted list; NULL with a pending error.
 * @exception TypeError when tool-call arguments are neither text nor empty.
 */

static sp_val *from_wire(struct anthropic_backend *self, const sp_val *messages, char **system)
{
	struct sp_strv *parts = sp_strv_new();
	sp_val *out = spv_list();
	sp_val *message, *call, *raw_content, *function, *raw, *arguments, *blocks;
	const char *role, *content;

	SPV_LIST_FOREACH(messages, message) {
		role = spv_get_str(message, "role");
		raw_content = spv_get(message, "content");

		if (!spv_truthy(raw_content))
			content = "";
		else if (spv_is_str(raw_content))
			content = raw_content->u.s;
		else
			content = sp_json_dumps_ex(raw_content, SP_JSON_UNICODE, -1);

		if (sp_streq(role, "system") && !spv_len(out)) {
			if (*content)
				sp_strv_push(parts, content);
		} else if (sp_streq(role, "assistant")) {
			blocks = spv_list();

			if (*content)
				spv_append(blocks, spv_dict_of("type", spv_str("text"),
							       "text", spv_str(content), NULL));

			SPV_LIST_FOREACH(spv_get(message, "tool_calls"), call) {
				function = spv_get(call, "function");

				if (!spv_truthy(function))
					function = spv_dict();

				raw = spv_get(function, "arguments");

				if (spv_truthy(raw) && !spv_is_str(raw))
					return static_cast<sp_val*>(sp_raise(&TypeError,
							"the JSON object must be str, bytes or "
							"bytearray, not %s",
							spv_is_dict(raw) ? "dict" :
							spv_is_list(raw) ? "list" :
							spv_is_float(raw) ? "float" :
							spv_is_bool(raw) ? "bool" : "int"));

				arguments = sp_json_loads(spv_truthy(raw) ? raw->u.s : "{}");

				if (!arguments && sp_err()) {
					if (!sp_err_is(&ValueError))
						return NULL;

					sp_err_clear();
					arguments = spv_dict();
				}

				spv_append(blocks, spv_dict_of(
					"type", spv_str("tool_use"),
					"id", spv_copy(spv_get(call, "id")),
					"name", spv_str(wire_name(spv_str_or(
						spv_get(function, "name"), ""))),
					"input", spv_is_dict(arguments) ? arguments : spv_dict(),
					NULL));
			}

			from_wire_add(out, "assistant", blocks);
		} else if (sp_streq(role, "tool")) {
			from_wire_add(out, "user", spv_list_of(1, spv_dict_of(
				"type", spv_str("tool_result"),
				"tool_use_id", spv_copy(spv_get(message, "tool_call_id")),
				"content", spv_str(*content ? content : "(no output)"), NULL)));
		} else if (*content) {
			from_wire_add(out, "user", spv_list_of(1, spv_dict_of(
				"type", spv_str("text"), "text", spv_str(content), NULL)));
		}
	}

	*system = sp_join("\n\n", parts);

	return out;
}

/**
 * @brief Relays the client's text deltas to a liveness callback.
 */

struct text_relay {
	model_backend_token_fn on_token;
	void *on_token_ctx;
};

/**
 * @brief Text callback of a stream: one liveness tick per delta.
 *
 * @param ctx   The struct text_relay.
 * @param text  The delta.
 * @return 0, or -1 when the callback failed.
 */

static int relay_text(void *ctx, const char *text)
{
	struct text_relay *relay = static_cast<struct text_relay*>(ctx);

	return tick(relay->on_token, relay->on_token_ctx);
}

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
						const struct anthropic_backend_opts *opts)
{
	static const struct anthropic_backend_opts defaults = {};
	struct anthropic_backend *self = SP_NEW(struct anthropic_backend);
	struct anthropic_client_opts client_opts = { 0 };
	struct thinking_policy *thinking;
	const char *key;

	if (!opts)
		opts = &defaults;

	self->model = opts->model ? opts->model : "claude-sonnet-5";

	if (opts->max_tokens)
		self->max_tokens = spv_as_int(opts->max_tokens, 0);
	else if (env_int("SPEAR_MAX_TOKENS", "8192", &self->max_tokens) < 0)
		return NULL;

	/*
	 * Every request here disables thinking; a budget it cannot apply is
	 * refused rather than dropped.
	 */

	thinking = thinking_from_env();

	if (!thinking)
		return NULL;

	if (sp_streq(thinking->profile, "bounded"))
		return static_cast<struct anthropic_backend*>(sp_raise(&ModelBackendConfigurationError,
				"SPEAR_THINKING=bounded is not supported by the Anthropic backend, "
				"whose requests disable thinking: use off or unrestricted"));

	self->thinking_label = "off (this backend disables thinking)";

	/*
	 * What the previous call sent is kept only to recognise what repeats;
	 * a first call marks nothing. Renamed tools are remembered for the
	 * session: a turn offered no tools still replays a history naming them.
	 */

	self->previous_system = NULL;
	self->previous_tools = NULL;
	self->canonical_names = sp_map_new();

	if (client) {
		self->client = client;

		return self;
	}

	key = opts->api_key ? opts->api_key : sp_env_get("ANTHROPIC_API_KEY", NULL);

	if (!sp_empty(key)) {
		client_opts.api_key = key;
		self->client = anthropic_client_new(&client_opts);
	} else if (model_backend_anthropic_credentials_available()) {
		/*
		 * A signed-in profile is active: construct bare and let the
		 * client resolve and refresh it.
		 */

		self->client = anthropic_client_new(NULL);
	} else {
		return static_cast<struct anthropic_backend*>(sp_raise(&ModelBackendConfigurationError,
				"no Anthropic credential: export ANTHROPIC_API_KEY, or open a "
				"session with `ant auth login`"));
	}

	if (!self->client)
		return NULL;

	return self;
}

/**
 * @brief The selected model: this provider has no discovery to ask.
 *
 * @param self  The backend.
 * @return The model name.
 */

const char *anthropic_backend_discover_model_name(struct anthropic_backend *self)
{
	/*
	 * The provider exposes no OpenAI-compatible /models discovery; the
	 * selected model is the authoritative label.
	 */

	return self->model;
}

/**
 * @brief Streams one message and returns the final one.
 *
 * @param self          The backend.
 * @param kwargs        The request.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @param error         Receives "Anthropic backend error: <type>: <message>"
 *                      when the call failed with an ordinary error.
 * @return The final message; NULL with *error set, or NULL with a pending
 *         error when interrupted.
 */

static sp_val *stream_final(struct anthropic_backend *self, const sp_val *kwargs,
			    model_backend_token_fn on_token, void *on_token_ctx, char **error)
{
	struct text_relay relay = { on_token, on_token_ctx };
	sp_val *final;

	*error = NULL;
	final = anthropic_client_messages_stream(self->client, kwargs, relay_text, &relay, NULL,
						 NULL);

	if (!final && sp_err_is(&Exception))
		*error = sp_fmt("Anthropic backend error: %s", take_error_line());

	return final;
}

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
						     void *on_token_ctx)
{
	sp_val *converted, *payload = spv_list(), *tool, *function, *parameters, *kwargs;
	sp_val *final, *block, *text_value, *id, *input, *counts, *usage = NULL;
	struct sp_buf *text = sp_buf_new();
	sp_val *calls = spv_list();
	const char *name, *wire, *kind, *stop, *finish;
	char *system = NULL, *error;

	converted = from_wire(self, messages, &system);

	if (!converted)
		return NULL;

	SPV_LIST_FOREACH(tools, tool) {
		function = spv_get(tool, "function");

		if (!spv_truthy(function))
			function = spv_dict();

		name = spv_str_or(spv_get(function, "name"), "");
		wire = wire_name(name);

		if (!sp_streq(wire, name))
			sp_map_set(self->canonical_names, wire, (void *)name);

		parameters = spv_get(function, "parameters");

		if (!spv_truthy(parameters))
			parameters = spv_dict_of("type", spv_str("object"),
						 "properties", spv_dict(), NULL);

		spv_append(payload, spv_dict_of(
			"name", spv_str(wire),
			"description", spv_str(spv_str_or(spv_get(function, "description"), "")),
			"input_schema", spv_copy(parameters), NULL));
	}

	kwargs = spv_dict_of("model", spv_str(self->model), "max_tokens", spv_int(max_tokens),
			     "messages", converted,
			     "thinking", spv_dict_of("type", spv_str("disabled"), NULL), NULL);

	if (!sp_empty(system))
		spv_set(kwargs, "system", cached_system(self, system));

	if (spv_len(payload))
		spv_set(kwargs, "tools", cached_tools(self, payload));

	final = stream_final(self, kwargs, on_token, on_token_ctx, &error);

	if (!final)
		return error ? raw_turn_new("", NULL, NULL, NULL, NULL, error, NULL) : NULL;

	SPV_LIST_FOREACH(spv_get(final, "content"), block) {
		kind = spv_get_str(block, "type");

		if (sp_streq(kind, "text")) {
			text_value = spv_get(block, "text");
			sp_buf_add(text, spv_truthy(text_value) ? spv_to_str(text_value) : "");
		} else if (sp_streq(kind, "tool_use")) {
			name = spv_truthy(spv_get(block, "name")) ?
				       spv_to_str(spv_get(block, "name")) : "";
			id = spv_get(block, "id");
			input = spv_get(block, "input");

			if (sp_map_has(self->canonical_names, name))
				name = static_cast<const char*>(sp_map_get(self->canonical_names, name));

			spv_append(calls, spv_dict_of(
				"id", spv_truthy(id) ? spv_copy(id)
						     : spv_str(sp_fmt("call_%zu", spv_len(calls))),
				"name", spv_str(name),
				"arguments", spv_str(sp_json_dumps_ex(
					spv_truthy(input) ? input : spv_dict(), SP_JSON_UNICODE,
					-1)),
				NULL));
		}
	}

	stop = spv_is_str(spv_get(final, "stop_reason")) ? spv_get_str(final, "stop_reason")
							  : NULL;
	counts = anthropic_usage(final);

	/*
	 * The core compares prompt_tokens with the context it may fill, so the
	 * part read from the cache counts as prompt too.
	 */

	if (counts)
		usage = spv_dict_of(
			"prompt_tokens",
			spv_int(spv_get_int(counts, "input_tokens", 0) +
				spv_get_int(counts, "cache_read_input_tokens", 0) +
				spv_get_int(counts, "cache_creation_input_tokens", 0)),
			"completion_tokens", spv_int(spv_get_int(counts, "output_tokens", 0)),
			NULL);

	if (sp_streq(stop, "refusal") || sp_streq(stop, "model_context_window_exceeded") ||
	    sp_streq(stop, "pause_turn"))
		return raw_turn_new(sp_buf_str(text), NULL, NULL, NULL, usage,
				    sp_fmt("Anthropic stopped with %s", stop), NULL);

	if (sp_streq(stop, "tool_use"))
		finish = "tool_calls";
	else if (sp_streq(stop, "max_tokens"))
		finish = "length";
	else
		finish = "stop";

	return raw_turn_new(sp_buf_str(text), calls, finish, NULL, usage, NULL, NULL);
}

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
					      model_backend_token_fn on_token, void *on_token_ctx)
{
	sp_val *tool_payload = NULL, *messages, *kwargs, *final, *block, *value, *call_id, *name;
	sp_val *arguments, *provider_stop_val;
	struct sp_buf *text = sp_buf_new();
	struct sp_vec *calls = sp_vec_new();
	const char *block_type, *provider_stop, *canonical;
	char *error;

	/*
	 * Both cache helpers record what they saw for the next call, so each
	 * runs exactly once per turn.
	 */

	if (use_tools)
		tool_payload = cached_tools(self, anthropic_tools(self, tools));

	kwargs = spv_dict_of("model", spv_str(self->model), "max_tokens",
			     spv_int(self->max_tokens), "system", cached_system(self, system),
			     NULL);
	messages = anthropic_messages(conversation);

	if (!messages)
		return NULL;

	spv_set(kwargs, "messages", messages);
	spv_set(kwargs, "thinking", spv_dict_of("type", spv_str("disabled"), NULL));

	if (tool_payload)
		spv_set(kwargs, "tools", tool_payload);

	final = stream_final(self, kwargs, on_token, on_token_ctx, &error);

	if (!final)
		return error ? model_turn_new("", NULL, STOP_REASON_ERROR, NULL, error) : NULL;

	SPV_LIST_FOREACH(spv_get(final, "content"), block) {
		block_type = spv_is_str(spv_get(block, "type")) ? spv_get_str(block, "type") : NULL;

		if (sp_streq(block_type, "text")) {
			value = spv_get(block, "text");

			if (!spv_is_str(value))
				return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
						      anthropic_usage(final),
						      "text block has no string text");

			sp_buf_add(text, value->u.s);
		} else if (sp_streq(block_type, "tool_use")) {
			call_id = spv_get(block, "id");
			name = spv_get(block, "name");
			arguments = spv_get(block, "input");

			if (!spv_is_str(call_id) || !spv_is_str(name) || !spv_is_dict(arguments))
				return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
						      anthropic_usage(final),
						      "tool_use block is malformed");

			canonical = static_cast<const char*>(sp_map_has(self->canonical_names, name->u.s)
					    ? sp_map_get(self->canonical_names, name->u.s)
					    : name->u.s);
			sp_vec_push(calls, model_tool_call_new(call_id->u.s, canonical, arguments));
		} else {
			return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
					      anthropic_usage(final),
					      sp_fmt("unexpected Anthropic content block: %s",
						     spv_repr(spv_get(block, "type"))));
		}
	}

	provider_stop_val = spv_get(final, "stop_reason");
	provider_stop = spv_is_str(provider_stop_val) ? provider_stop_val->u.s : NULL;

	if (sp_streq(provider_stop, "pause_turn"))
		return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
				      anthropic_usage(final),
				      "unexpected Anthropic pause_turn with client-tools-only backend");

	if (sp_streq(provider_stop, "tool_use") && !calls->len)
		return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
				      anthropic_usage(final),
				      "Anthropic ended with tool_use but returned no tool calls");

	if (calls->len && !sp_streq(provider_stop, "tool_use"))
		return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
				      anthropic_usage(final),
				      sp_fmt("Anthropic returned tool calls with stop_reason %s",
					     spv_repr(provider_stop_val)));

	if (sp_streq(provider_stop, "model_context_window_exceeded"))
		return model_turn_new(sp_buf_str(text), NULL, STOP_REASON_ERROR,
				      anthropic_usage(final),
				      "Anthropic model context window exceeded");

	return model_turn_new(sp_buf_str(text), calls,
			      anthropic_stop_reason(provider_stop, calls->len > 0),
			      anthropic_usage(final), NULL);
}

/**
 * @brief Handle entry: complete of the Anthropic backend.
 *
 * @param self          The struct anthropic_backend.
 * @param system        The system text.
 * @param conversation  Vector of struct conversation_message *.
 * @param tools         Vector of struct tool_definition *.
 * @param use_tools     Whether the tools are offered.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @return The turn; NULL with a pending error.
 */

static struct model_turn *anthropic_entry_complete(void *self, const char *system,
						   const struct sp_vec *conversation,
						   const struct sp_vec *tools, bool use_tools,
						   model_backend_token_fn on_token,
						   void *on_token_ctx)
{
	return anthropic_backend_complete(static_cast<struct anthropic_backend*>(self), system, conversation, tools, use_tools, on_token,
					  on_token_ctx);
}

/**
 * @brief Handle entry: complete_messages of the Anthropic backend; stop is ignored.
 *
 * @param self          The struct anthropic_backend.
 * @param messages      OpenAI-format messages.
 * @param tools         OpenAI tool declarations.
 * @param max_tokens    Reply cap.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @param stop          Ignored.
 * @param stop_ctx      Ignored.
 * @return The raw turn; NULL with a pending error.
 */

static struct raw_turn *anthropic_entry_complete_messages(void *self, const sp_val *messages,
							  const sp_val *tools, int64_t max_tokens,
							  model_backend_token_fn on_token,
							  void *on_token_ctx,
							  model_backend_stop_fn stop,
							  void *stop_ctx)
{
	return anthropic_backend_complete_messages(static_cast<struct anthropic_backend*>(self), messages, tools, max_tokens, on_token,
						   on_token_ctx);
}

/**
 * @brief Handle entry: discover_model_name of the Anthropic backend.
 *
 * @param self  The struct anthropic_backend.
 * @return The model name.
 */

static const char *anthropic_entry_discover(void *self)
{
	return anthropic_backend_discover_model_name(static_cast<struct anthropic_backend*>(self));
}

/**
 * @brief Handle entry: the attributes of the Anthropic backend.
 *
 * @param self  The struct anthropic_backend.
 * @param name  Attribute name.
 * @return The value, or NULL when there is no such attribute.
 */

static sp_val *anthropic_entry_attr(void *self, const char *name)
{
	struct anthropic_backend *backend = static_cast<struct anthropic_backend*>(self);

	if (sp_streq(name, "model"))
		return spv_str(backend->model);

	if (sp_streq(name, "max_tokens"))
		return spv_int(backend->max_tokens);

	if (sp_streq(name, "thinking_label"))
		return spv_str(backend->thinking_label);

	if (sp_streq(name, "client"))
		return spv_ptr(backend->client, "anthropic_client");

	return NULL;
}

/**
 * @brief The backend as the provider-neutral handle the harness passes around.
 *
 * @param self  The backend.
 * @return A handle of kind "anthropic_backend" whose entries call the
 *         functions above; its complete_messages entry ignores stop.
 */

struct model_backend *anthropic_backend_as_model_backend(struct anthropic_backend *self)
{
	struct model_backend *handle = SP_NEW(struct model_backend);

	handle->self = self;
	handle->kind = "anthropic_backend";
	handle->complete = anthropic_entry_complete;
	handle->complete_messages = anthropic_entry_complete_messages;
	handle->discover_model_name = anthropic_entry_discover;
	handle->attr = anthropic_entry_attr;

	return handle;
}
