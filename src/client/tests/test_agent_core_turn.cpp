/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the agent core turn's adapters and of the model turn's context
 * helpers. The expected values are the reference output on the same inputs.
 */

#include <common/sp_test.h>

#include <client/agent/host.h>
#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_core_turn.h>
#include <client/agent/integration/agent_model_turn.h>
#include <client/completion/verdict.h>
#include <client/harness/tool_router.h>
#include <client/models/model_backend.h>

/**
 * @brief The repair request: exit status, origin and the bounded output.
 */

static void test_repair_request(void)
{
	ProjectValidationEvidence *failed = ProjectValidationEvidence::create();
	char *request;

	failed->status = VERDICT_FAILED;
	failed->validation_kind = "build";
	failed->command = "make";
	failed->evidence = "  err line\nmake: *** (exit status 2))  ";
	failed->origin = "configured";
	SP_EXPECT_STR(agent_core_turn_repair_request(failed, 4),
		      "The project's own validation failed on the current state of the tree, "
		      "after your changes.\n\nvalidation: build (configured in projects.json)\n"
		      "command: make\nexit status: 2\nsource epoch: 4\n\nOutput, bounded:\n"
		      "err line\nmake: *** (exit status 2))\n\nThis is your one repair pass: "
		      "fix what this output shows, then answer. The validation will be run "
		      "again on the state you leave.");

	failed->validation_kind = "test";
	failed->command = "ctest";
	failed->evidence = "";
	failed->origin = "";
	SP_EXPECT_STR(agent_core_turn_repair_request(failed, 0),
		      "The project's own validation failed on the current state of the tree, "
		      "after your changes.\n\nvalidation: test (unknown)\ncommand: ctest\n"
		      "exit status: non-zero\nsource epoch: 0\n\nOutput, bounded:\n(none)\n\n"
		      "This is your one repair pass: fix what this output shows, then answer. "
		      "The validation will be run again on the state you leave.");

	failed->evidence = sp_repeat("x", 2500);
	failed->origin = "weird";
	request = agent_core_turn_repair_request(failed, 1);
	SP_EXPECT_INT((int64_t)strlen(request), 2316);
}

/**
 * @brief The envelope reports the observed effect, not the tool's claim.
 */

static void test_core_envelope(void)
{
	ToolRecord *record = ToolRecord::create("c1", "write_file", spv_dict(), "done", true);
	ToolResultEnvelope *envelope;

	record->changed_paths->push("/a");
	spv_set_str(record->metadata, "mutation_effect", "noop");
	envelope = agent_core_turn_core_envelope(record);
	SP_EXPECT_STR(tool_result_status_str(envelope->status), "ok");
	SP_EXPECT(envelope->success && !envelope->mutation);
	SP_EXPECT_INT((int64_t)envelope->affected_paths->len, 0);
	SP_EXPECT_STR(envelope->category, "file");
	SP_EXPECT(envelope->error_category == NULL);

	record = ToolRecord::create("c2", "terminal", spv_dict(), "boom", true);
	spv_set_str(record->metadata, "mutation_effect", "partial");
	spv_set_str(record->metadata, "mutation_path", "/p");
	envelope = agent_core_turn_core_envelope(record);
	SP_EXPECT_STR(tool_result_status_str(envelope->status), "failed");
	SP_EXPECT(!envelope->success && envelope->mutation);
	SP_EXPECT_STR(envelope->affected_paths->items[0], "/p");
	SP_EXPECT_STR(envelope->category, "command");
	SP_EXPECT_STR(envelope->error_summary, "boom");
	SP_EXPECT_INT(envelope->output_bytes, 4);

	record = ToolRecord::create("c3", "terminal", spv_dict(), "no", false);
	record->refused = true;
	envelope = agent_core_turn_core_envelope(record);
	SP_EXPECT_STR(envelope->error_category, "denied");
}

/**
 * @brief The core's messages in canonical form, and raw turns as model turns.
 *
 * Arguments that are not a JSON object, malformed ones included, are kept
 * under "_raw".
 */

static void test_canonical(void)
{
	sp_val *messages = sp_json_loads(
		"[{\"role\":\"system\",\"content\":\"A\"},"
		"{\"role\":\"system\",\"content\":[{\"text\":\"B\"},\"z\"]},"
		"{\"role\":\"user\",\"content\":\"hi\"},"
		"{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["
		"{\"id\":\"t1\",\"function\":{\"name\":\"f\",\"arguments\":\"{\\\"x\\\":1}\"}},"
		"{\"id\":\"t2\",\"function\":{\"name\":\"g\",\"arguments\":\"[1]\"}},"
		"{\"id\":\"t3\",\"function\":{\"name\":\"h\",\"arguments\":\"{bad\"}}]},"
		"{\"role\":\"tool\",\"tool_call_id\":\"t1\",\"content\":\"r1\"},"
		"{\"role\":\"tool\",\"tool_call_id\":\"t2\",\"content\":\"r2\"}]");
	ConversationMessage *assistant;
	Vec *conversation;
	const char *system;
	ModelTurn *turn;

	SP_EXPECT_INT(agent_core_turn_canonical_conversation(messages, &system, &conversation), 0);
	SP_EXPECT_STR(system, "A\n\nB");
	SP_EXPECT_INT((int64_t)conversation->len, 3);
	assistant = static_cast<ConversationMessage*>(conversation->items[1]);
	SP_EXPECT_INT((int64_t)assistant->content->len, 3);
	SP_EXPECT_STR(sp_json_dumps(((ToolUseBlock *)assistant->content->items[1])->arguments),
		      "{\"_raw\": [1]}");
	SP_EXPECT_STR(sp_json_dumps(((ToolUseBlock *)assistant->content->items[2])->arguments),
		      "{\"_raw\": \"{bad\"}");
	SP_EXPECT_INT((int64_t)((ConversationMessage *)conversation->items[2])->content->len,
		      2);

	turn = agent_core_turn_model_turn(RawTurn::create("t", NULL, "length", NULL, NULL, NULL, NULL));
	SP_EXPECT_STR(stop_reason_str(turn->stop_reason), "max_tokens");
	turn = agent_core_turn_model_turn(RawTurn::create("t", NULL, NULL, NULL, NULL, "x", NULL));
	SP_EXPECT_STR(stop_reason_str(turn->stop_reason), "error");
	turn = agent_core_turn_model_turn(RawTurn::create(
		"t", sp_json_loads("[{\"id\":\"1\",\"name\":\"n\",\"arguments\":\"\"}]"), "stop", NULL,
		NULL, NULL, NULL));
	SP_EXPECT_STR(stop_reason_str(turn->stop_reason), "tool_use");
	SP_EXPECT_INT((int64_t)spv_len(((ModelToolCall *)turn->tool_calls->items[0])->arguments),
		      0);

	/* Arguments already decoded are kept under "_raw" rather than failing the capture. */

	turn = agent_core_turn_model_turn(RawTurn::create(
		"t", sp_json_loads("[{\"id\":\"1\",\"name\":\"n\",\"arguments\":{\"a\":1}}]"),
		"tool_calls", NULL, NULL, NULL, NULL));
	SP_EXPECT_STR(sp_json_dumps(((ModelToolCall *)turn->tool_calls->items[0])->arguments),
		      "{\"_raw\": {\"a\": 1}}");
}

/**
 * @brief The model turn's helpers: carried results, schema cost, reasons.
 */

static void test_model_turn(void)
{
	Vec *tools = Vec::create();
	Vec *messages = Vec::create();
	enum runtime_terminal_reason reason;
	Set *ids;

	tools->push(ToolDefinition::create("read", "Reads \xC3\xA9",
					       sp_json_loads("{\"type\":\"object\",\"b\":1,"
							     "\"a\":\"\xC3\xBC\"}")));
	SP_EXPECT_INT(model_turn_mixin_tool_schema_tokens(tools, true), 12);
	SP_EXPECT_INT(model_turn_mixin_tool_schema_tokens(tools, false), 0);

	messages->push(ConversationMessage::of("user", NULL,
						      ToolResultBlock::create("k1", "x", false),
						      ToolResultBlock::create("k2", "", false), NULL));
	messages->push(ConversationMessage::of("user", NULL, TextBlock::create("hi"), NULL));
	ids = agent_model_turn_tool_result_ids(messages);
	SP_EXPECT_INT((int64_t)Set::len(ids), 1);
	SP_EXPECT(Set::has(ids, "k1"));

	SP_EXPECT(runtime_terminal_reason_parse("tool_budget_exhausted", &reason));
	SP_EXPECT_STR(runtime_terminal_reason_str(reason), "tool_budget_exhausted");
	SP_EXPECT(!runtime_terminal_reason_parse("nope", &reason));
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_repair_request);
	SP_RUN(test_core_envelope);
	SP_RUN(test_canonical);
	SP_RUN(test_model_turn);

	return sp_test_report();
}
