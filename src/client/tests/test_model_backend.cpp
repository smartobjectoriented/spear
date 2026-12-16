/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the provider boundary and its two clients, over scripted exchanges. */

#include <client/models/anthropic_client.h>
#include <client/models/model_backend.h>
#include <client/models/openai_client.h>
#include <client/models/thinking.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief A scripted OpenAI-compatible server: the chunks of one stream, or
 *        a list of errors to raise first.
 */

struct script {
	sp_val *chunks;       /**< List of chunk dicts streamed on success. */
	int failures;         /**< Status errors to raise before succeeding. */
	int64_t status;       /**< Their status. */
	const char *body;     /**< Their body. */
	int calls;            /**< Streams requested. */
	sp_val *last_params;  /**< Request of the last call. */
};

/**
 * @brief The scripted server, as the client's transport.
 */

class ScriptedOpenaiClientTransport : public OpenaiClientTransport {
public:
	struct script *s; /**< The script. */

	sp_val *request(const char *method, const char *path, const sp_val *params) override;
	int stream(const char *method, const char *path, const sp_val *params,
		   openai_client_chunk_fn on_chunk, void *ctx, bool *opened) override;
};

/**
 * @brief Request entry of the scripted server: never used by these tests.
 *
 * @param method  Ignored.
 * @param path    Ignored.
 * @param params  Ignored.
 * @return A model list.
 */

sp_val *ScriptedOpenaiClientTransport::request(const char *method,
					       const char *path,
					       const sp_val *params)
{
	return sp_json_loads("{\"data\": [{\"id\": \"served-model\"}]}");
}

/**
 * @brief Stream entry of the scripted server.
 *
 * @param method    Ignored.
 * @param path      Ignored.
 * @param params    The request, remembered.
 * @param on_chunk  Receives the chunks.
 * @param ctx       Its context.
 * @param opened    Set once the scripted failures are over.
 * @return 0, or -1 with a pending error.
 */

int ScriptedOpenaiClientTransport::stream(const char *method,
					  const char *path,
					  const sp_val *params,
					  openai_client_chunk_fn on_chunk,
					  void *ctx,
					  bool *opened)
{
	struct script *s = this->s;
	sp_val *chunk;
	int rc;

	s->calls++;
	s->last_params = spv_deepcopy(params);

	if (s->failures > 0) {
		s->failures--;
		OpenaiClient::raise_status_error(s->status, NULL, s->body);

		return -1;
	}

	if (opened)
		*opened = true;

	SPV_LIST_FOREACH(s->chunks, chunk) {
		rc = on_chunk(ctx, chunk);

		if (rc < 0)
			return -1;

		if (rc > 0)
			break;
	}

	return 0;
}

/**
 * @brief A transport over a script.
 *
 * @param s  The script.
 * @return The transport.
 */

static OpenaiClientTransport *openai_transport(struct script *s)
{
	ScriptedOpenaiClientTransport *transport = new ScriptedOpenaiClientTransport();

	transport->s = s;

	return transport;
}


/**
 * @brief Sleep that records nothing and returns at once.
 *
 * @param ctx      Counter of calls.
 * @param seconds  Ignored.
 */

static void no_sleep(void *ctx, double seconds)
{
	(*(int *)ctx)++;
}

/**
 * @brief Written tool calls are recognised, plain text is not.
 */

static void test_textual_tool_call(void)
{
	SP_EXPECT(ModelBackend::textual_tool_call("<tool_call>{}"));
	SP_EXPECT(ModelBackend::textual_tool_call("<function=standard.search>"));
	SP_EXPECT(ModelBackend::textual_tool_call("{ \"name\" : \"a.b\", \"arguments\":{}}"));
	SP_EXPECT(ModelBackend::textual_tool_call("<function=\xC3\xA9>"));
	SP_EXPECT(!ModelBackend::textual_tool_call("{\"name\":\"x\"}"));
	SP_EXPECT(!ModelBackend::textual_tool_call(NULL));
}

/**
 * @brief Tool declarations adapt, and a function that is not an object is refused.
 */

static void test_canonical_tools(void)
{
	Vec *tools = ModelBackend::canonical_tools_from_openai(sp_json_loads(
		"[{\"type\":\"function\",\"function\":{\"name\":\"standard.search\","
		"\"parameters\":{\"type\":\"object\"}}}]"));

	SP_EXPECT_INT(tools->len, 1);
	SP_EXPECT_STR(SP_VEC_AT(ToolDefinition, tools, 0)->description, "");
	SP_EXPECT(!ModelBackend::canonical_tools_from_openai(sp_json_loads("[{\"function\":1}]")));
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
	SP_EXPECT(!ModelBackend::canonical_tools_from_openai(sp_json_loads("[{}]")));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief A user message holding a tool call is refused.
 */

static void test_message_roles(void)
{
	SP_EXPECT(!ConversationMessage::of("user", NULL,
					   ToolUseBlock::create("c1", "t", spv_dict()), NULL));
	SP_EXPECT_STR(sp_err_msg(), "user messages cannot contain tool calls");
	sp_err_clear();
	SP_EXPECT(ConversationMessage::of("assistant", NULL, TextBlock::create("hi"), NULL) != NULL);
}

/**
 * @brief The bounded profile's request fields, description and budget check.
 */

static void test_thinking(void)
{
	ThinkingPolicy *p = ThinkingPolicy::create("bounded", spv_int(100));

	SP_EXPECT_STR(p->describe(), "bounded, 100 reasoning tokens per model call");
	SP_EXPECT(spv_truthy(p->reached(spv_int(99))));
	SP_EXPECT(!spv_truthy(p->reached(spv_int(98))));
	SP_EXPECT_STR(sp_json_dumps(p->request_fields()),
		      "{\"thinking_budget_tokens\": 100}");
	SP_EXPECT(!ThinkingPolicy::create("bounded", NULL));
	SP_EXPECT(sp_err_is(&ThinkingConfigurationError));
	sp_err_clear();
}

/**
 * @brief Status errors read like the original client's, with the right type.
 */

static void test_status_error(void)
{
	OpenaiClient::raise_status_error(
		503, NULL, "{\"error\":{\"message\":\"Loading model\","
			   "\"type\":\"unavailable_error\",\"code\":503}}");
	SP_EXPECT(sp_err_is(&InternalServerError));
	SP_EXPECT_STR(sp_err_msg(), "Error code: 503 - {'error': {'message': 'Loading model', "
				    "'type': 'unavailable_error', 'code': 503}}");
	SP_EXPECT_INT(OpenaiClient::err_status_code(), 503);
	SP_EXPECT_STR(spv_get_str(sp_err_payload(), "type"), "unavailable_error");
	sp_err_clear();
	OpenaiClient::raise_status_error(500, NULL, "  boom \n");
	SP_EXPECT_STR(sp_err_msg(), "boom");
	sp_err_clear();
	SP_EXPECT(OpenaiClient::should_retry(409, NULL));
	SP_EXPECT(!OpenaiClient::should_retry(500, spv_dict_of("X-Should-Retry",
							       spv_str("false"), NULL)));
	SP_EXPECT(OpenaiClient::retry_delay(0, NULL, 0.0) == 0.5);
	SP_EXPECT(OpenaiClient::retry_delay(5, NULL, 0.0) == 8.0);
	SP_EXPECT(OpenaiClient::retry_delay(0, spv_dict_of("retry-after-ms", spv_str("1500"),
							   NULL), 0.5) == 1.5);
}

/**
 * @brief A canonical turn retries a loading server, then assembles text and calls.
 */

static void test_openai_complete(void)
{
	struct script s = { 0 };
	struct openai_compatible_backend_opts opts = { 0 };
	OpenaiCompatibleBackend *backend;
	Vec *conversation;
	ModelTurn *turn;
	int sleeps = 0;

	s.chunks = sp_json_loads(
		"[{\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]},"
		"{\"choices\":[{\"delta\":{\"content\":\"lo\",\"tool_calls\":[{\"index\":1,"
		"\"function\":{\"name\":\"read\",\"arguments\":\"{\\\"p\\\"\"}}]}}]},"
		"{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":1,\"function\":"
		"{\"arguments\":\":1}\"}}]}}]},"
		"{\"choices\":[{\"finish_reason\":\"tool_calls\",\"delta\":{}}]}]");
	s.failures = 2;
	s.status = 503;
	s.body = "{\"error\":{\"message\":\"Loading model\"}}";
	opts.model = "m";
	opts.temperature = spv_float(0.1);
	opts.max_tokens = spv_int(64);
	opts.sleep_fn = no_sleep;
	opts.sleep_ctx = &sleeps;
	opts.thinking = ThinkingPolicy::create(NULL, NULL);
	backend = OpenaiCompatibleBackend::create(OpenaiClient::with_transport(openai_transport(&s), NULL),
						&opts);
	conversation = Vec::create();
	conversation->push(ConversationMessage::of("user", NULL, TextBlock::create("hi"), NULL));
	turn = backend->complete("sys", conversation, NULL, false, NULL,
						  NULL);

	SP_EXPECT(turn != NULL);
	SP_EXPECT_INT(sleeps, 2);
	SP_EXPECT_STR(turn->text, "Hello");
	SP_EXPECT_INT(turn->stop_reason, STOP_REASON_TOOL_USE);
	SP_EXPECT_INT(turn->tool_calls->len, 1);
	SP_EXPECT_STR(SP_VEC_AT(ModelToolCall, turn->tool_calls, 0)->id, "call_1");
	SP_EXPECT_INT(spv_get_int(SP_VEC_AT(ModelToolCall, turn->tool_calls, 0)->arguments,
				  "p", 0), 1);
	SP_EXPECT_STR(spv_get_str(spv_at(spv_get(s.last_params, "messages"), 0), "role"),
		      "system");
}

/**
 * @brief Counts liveness ticks and asks to stop after the second one.
 *
 * @param ctx  Counter of ticks.
 */

static void count_tick(void *ctx)
{
	(*(int *)ctx)++;
}

/**
 * @brief Stops once two ticks were seen.
 *
 * @param ctx  Counter of ticks.
 * @return Whether to close the stream.
 */

static bool stop_after_two(void *ctx)
{
	return *(int *)ctx >= 2;
}

/**
 * @brief A raw call keeps reasoning apart, counts tokens per part, and can be cancelled.
 */

static void test_raw_messages(void)
{
	struct model_backend_complete_raw_messages_opts opts =
		MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT;
	struct script s = { 0 };
	OpenaiClient *client = OpenaiClient::with_transport(openai_transport(&s), NULL);
	RawTurn *turn;
	int ticks = 0;

	s.chunks = sp_json_loads(
		"[{\"choices\":[{\"delta\":{\"reasoning_content\":\"think\"}}],"
		"\"timings\":{\"predicted_n\":3}},"
		"{\"choices\":[{\"delta\":{\"content\":\"ok\"}}],\"timings\":{\"predicted_n\":5}},"
		"{\"choices\":[{\"finish_reason\":\"stop\",\"delta\":{}}]},"
		"{\"choices\":[],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,"
		"\"prompt_tokens_details\":{\"cached_tokens\":4}}}]");
	opts.on_token = count_tick;
	opts.on_token_ctx = &ticks;
	turn = model_backend_complete_raw_messages(client, "m", spv_list(), NULL, 32, &opts);

	SP_EXPECT_STR(turn->text, "ok");
	SP_EXPECT_STR(turn->reasoning, "think");
	SP_EXPECT_STR(turn->finish_reason, "stop");
	SP_EXPECT_INT(spv_get_int(turn->usage, "prompt_tokens", 0), 10);
	SP_EXPECT_INT(spv_get_int(turn->metrics, "reasoning_tokens", -1), 3);
	SP_EXPECT_INT(spv_get_int(turn->metrics, "answer_tokens", -1), 2);
	SP_EXPECT_INT(spv_get_int(turn->metrics, "cached_prompt_tokens", -1), 4);
	SP_EXPECT(spv_get_bool(spv_get(s.last_params, "extra_body"), "timings_per_token"));

	ticks = 0;
	opts.stop = stop_after_two;
	opts.stop_ctx = &ticks;
	turn = model_backend_complete_raw_messages(client, "m", spv_list(), NULL, 32, &opts);
	SP_EXPECT_STR(turn->error, MODEL_BACKEND_CANCELLED_WHILE_STREAMING);
	SP_EXPECT(spv_get_bool(turn->metrics, "cancelled"));
}

/**
 * @brief A client error status ends a raw call at once, reported in the turn.
 */

static void test_raw_client_error(void)
{
	struct model_backend_complete_raw_messages_opts opts =
		MODEL_BACKEND_COMPLETE_RAW_MESSAGES_OPTS_INIT;
	struct script s = { .failures = 5, .status = 400, .body = "bad" };
	RawTurn *turn;

	turn = model_backend_complete_raw_messages(OpenaiClient::with_transport(openai_transport(&s), NULL),
						   "m", spv_list(), NULL, 32, &opts);
	SP_EXPECT_STR(turn->error, "HTTP 400: bad");
	SP_EXPECT_INT(s.calls, 1);
}

/**
 * @brief A scripted Anthropic stream: the events of one message.
 */

struct anthropic_script {
	sp_val *events;
	sp_val *last_params;
};

/**
 * @brief The scripted server, as the client's transport.
 */

class ScriptedAnthropicClientTransport : public AnthropicClientTransport {
public:
	struct anthropic_script *s; /**< The script. */

	sp_val *request(const char *method, const char *path, const sp_val *params) override;
	int stream(const char *method, const char *path, const sp_val *params,
		   anthropic_client_event_fn on_event, void *ctx) override;
};

/**
 * @brief Request entry: unused.
 *
 * @param method  Ignored.
 * @param path    Ignored.
 * @param params  Ignored.
 * @return An empty dict.
 */

sp_val *ScriptedAnthropicClientTransport::request(const char *method,
						  const char *path,
						  const sp_val *params)
{
	return spv_dict();
}

/**
 * @brief Stream entry: feeds the scripted events.
 *
 * @param method    Ignored.
 * @param path      Ignored.
 * @param params    The request, remembered.
 * @param on_event  Receives the events.
 * @param ctx       Its context.
 * @return 0, or -1 with a pending error.
 */

int ScriptedAnthropicClientTransport::stream(const char *method,
					     const char *path,
					     const sp_val *params,
					     anthropic_client_event_fn on_event,
					     void *ctx)
{
	struct anthropic_script *s = this->s;
	sp_val *event;

	s->last_params = spv_deepcopy(params);

	SPV_LIST_FOREACH(s->events, event) {
		if (on_event(ctx, event) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief A transport over a script.
 *
 * @param s  The script.
 * @return The transport.
 */

static AnthropicClientTransport *anthropic_transport(struct anthropic_script *s)
{
	ScriptedAnthropicClientTransport *transport = new ScriptedAnthropicClientTransport();

	transport->s = s;

	return transport;
}


/**
 * @brief The OpenAI-format history converts, tools are renamed and named back.
 */

static void test_anthropic_messages(void)
{
	struct anthropic_script s = { 0 };
	AnthropicBackend *backend;
	RawTurn *turn;
	sp_val *sent;
	int ticks = 0;

	sp_env_unset("SPEAR_THINKING");
	sp_env_unset("SPEAR_THINKING_BUDGET");
	s.events = sp_json_loads(
		"[{\"type\":\"message_start\",\"message\":{\"content\":[],\"usage\":"
		"{\"input_tokens\":7,\"output_tokens\":0,\"cache_read_input_tokens\":3}}},"
		"{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\","
		"\"text\":\"\"}},"
		"{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\","
		"\"text\":\"Hi\"}},"
		"{\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":"
		"\"tool_use\",\"id\":\"tu1\",\"name\":\"standard_search\",\"input\":{}}},"
		"{\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":"
		"\"input_json_delta\",\"partial_json\":\"{\\\"q\\\": \"}},"
		"{\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":"
		"\"input_json_delta\",\"partial_json\":\"\\\"x\\\"}\"}},"
		"{\"type\":\"content_block_stop\",\"index\":1},"
		"{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},"
		"\"usage\":{\"output_tokens\":5}}]");
	backend = AnthropicBackend::create(AnthropicClient::with_transport(anthropic_transport(&s), NULL),
					NULL);
	SP_EXPECT(backend != NULL);
	turn = backend->complete_messages(
		sp_json_loads("[{\"role\":\"system\",\"content\":\"rules\"},"
			      "{\"role\":\"user\",\"content\":\"q\"},"
			      "{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[{\"id\":\"a\","
			      "\"function\":{\"name\":\"standard.search\",\"arguments\":\"oops\"}}]},"
			      "{\"role\":\"tool\",\"tool_call_id\":\"a\",\"content\":\"\"},"
			      "{\"role\":\"tool\",\"tool_call_id\":\"b\",\"content\":\"r\"}]"),
		sp_json_loads("[{\"type\":\"function\",\"function\":{\"name\":\"standard.search\"}}]"),
		100, count_tick, &ticks);

	sent = spv_get(s.last_params, "messages");
	SP_EXPECT_STR(spv_get_str(s.last_params, "system"), "rules");
	SP_EXPECT_INT(spv_len(sent), 3);
	SP_EXPECT_INT(spv_len(spv_get(spv_at(sent, 2), "content")), 2);
	SP_EXPECT_STR(spv_get_str(spv_at(spv_get(spv_at(sent, 2), "content"), 0), "content"),
		      "(no output)");
	SP_EXPECT_STR(spv_get_str(spv_at(spv_get(s.last_params, "tools"), 0), "name"),
		      "standard_search");
	SP_EXPECT_STR(turn->text, "Hi");
	SP_EXPECT_STR(turn->finish_reason, "tool_calls");
	SP_EXPECT_STR(spv_get_str(spv_at(turn->calls, 0), "name"), "standard.search");
	SP_EXPECT_STR(spv_get_str(spv_at(turn->calls, 0), "arguments"), "{\"q\": \"x\"}");
	SP_EXPECT_INT(spv_get_int(turn->usage, "prompt_tokens", 0), 10);
	SP_EXPECT_INT(ticks, 1);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_textual_tool_call);
	SP_RUN(test_canonical_tools);
	SP_RUN(test_message_roles);
	SP_RUN(test_thinking);
	SP_RUN(test_status_error);
	SP_RUN(test_openai_complete);
	SP_RUN(test_raw_messages);
	SP_RUN(test_raw_client_error);
	SP_RUN(test_anthropic_messages);

	return sp_test_report();
}
