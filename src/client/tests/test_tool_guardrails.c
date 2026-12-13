/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the tool-call loop guardrails. The expected values are the
 * reference output for the same inputs.
 */

#include <client/agent/hermes/tool_guardrails.h>

#include <common/sp_test.h>

/**
 * @brief Exact-failure streaks, no-progress warnings, stubs, halts and caps.
 */

static void test_controller(void)
{
	struct tool_call_guardrail_controller *ctl;
	struct tool_guardrail_decision *d;
	struct identical_call_observation *obs;

	ctl = tool_call_guardrail_controller_new(tool_call_guardrail_config_from_mapping(
		sp_json_loads("{\"hard_stop_enabled\": \"yes\", \"hard_stop_after\": "
			      "{\"exact_failure\": 3}, \"warn_after\": {\"exact_failure\": null}}"),
		"cli"));
	d = tool_call_guardrail_controller_before_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_after_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"),
		"{\"exit_code\": 1, \"output\": \"boom\"}", NULL);
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 1);
	SP_EXPECT_STR(tool_guardrails_append_toolguard_guidance("out", d), "out");
	d = tool_call_guardrail_controller_before_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_after_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"),
		"{\"exit_code\": 1, \"output\": \"boom\"}", NULL);
	SP_EXPECT_STR(d->action, "warn");
	SP_EXPECT_STR(d->code, "repeated_exact_failure_warning");
	SP_EXPECT_INT(d->count, 2);
	SP_EXPECT_STR(d->message,
		      "terminal has failed 2 times with identical arguments. This looks like a "
		      "loop; inspect the error and change strategy instead of retrying it uncha"
		      "nged.");
	SP_EXPECT_STR(tool_guardrails_append_toolguard_guidance("out", d),
		      "out\n\n[Tool loop warning: repeated_exact_failure_warning; count=2; term"
		      "inal has failed 2 times with identical arguments. This looks like a loop"
		      "; inspect the error and change strategy instead of retrying it unchanged"
		      ".]");
	d = tool_call_guardrail_controller_before_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_after_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"),
		"{\"exit_code\": 1, \"output\": \"boom\"}", NULL);
	SP_EXPECT_STR(d->action, "warn");
	SP_EXPECT_STR(d->code, "repeated_exact_failure_warning");
	SP_EXPECT_INT(d->count, 3);
	SP_EXPECT_STR(d->message,
		      "terminal has failed 3 times with identical arguments. This looks like a "
		      "loop; inspect the error and change strategy instead of retrying it uncha"
		      "nged.");
	SP_EXPECT_STR(tool_guardrails_append_toolguard_guidance("out", d),
		      "out\n\n[Tool loop warning: repeated_exact_failure_warning; count=3; term"
		      "inal has failed 3 times with identical arguments. This looks like a loop"
		      "; inspect the error and change strategy instead of retrying it unchanged"
		      ".]");
	d = tool_call_guardrail_controller_before_call(
		ctl, "terminal",
		sp_json_loads("{\"command\": \"pytest\", \"x\": [1, \"\\u00e9\"]}"));
	SP_EXPECT_STR(d->action, "block");
	SP_EXPECT_STR(d->code, "repeated_exact_failure_block");
	SP_EXPECT_INT(d->count, 3);
	SP_EXPECT_STR(d->message,
		      "Blocked terminal: the same tool call failed 3 times with identical argum"
		      "ents. Stop retrying it unchanged; change strategy or explain the blocker"
		      ".");
	SP_EXPECT_STR(tool_guardrails_toolguard_synthetic_result(d),
		      "{\"error\": \"Blocked terminal: the same tool call failed 3 times with i"
		      "dentical arguments. Stop retrying it unchanged; change strategy or expla"
		      "in the blocker.\", \"guardrail\": {\"action\": \"block\", \"code\": \"re"
		      "peated_exact_failure_block\", \"message\": \"Blocked terminal: the same "
		      "tool call failed 3 times with identical arguments. Stop retrying it unch"
		      "anged; change strategy or explain the blocker.\", \"tool_name\": \"termi"
		      "nal\", \"count\": 3, \"signature\": {\"tool_name\": \"terminal\", \"args"
		      "_hash\": \"447cf10bef948f86c8677ce6c819122ae18b30ae5782f8de62862a14ff746"
		      "9f9\"}}}");
	tool_call_guardrail_controller_reset_for_turn(ctl);
	d = tool_call_guardrail_controller_after_call(
		ctl, "read_file", sp_json_loads("{\"path\": \"a\"}"),
		"{\"content\": \"x\", \"n\": 1}", spv_bool(false));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 1);
	d = tool_call_guardrail_controller_after_call(
		ctl, "read_file", sp_json_loads("{\"path\": \"a\"}"),
		"{\"n\": 1, \"content\": \"x\"}", spv_bool(false));
	SP_EXPECT_STR(d->action, "warn");
	SP_EXPECT_STR(d->code, "idempotent_no_progress_warning");
	SP_EXPECT_INT(d->count, 2);
	SP_EXPECT_STR(d->message,
		      "read_file returned the same result 2 times. Use the result already provi"
		      "ded or change the query instead of repeating it unchanged.");
	d = tool_call_guardrail_controller_after_call(
		ctl, "read_file", sp_json_loads("{\"path\": \"a\"}"), "{\"n\":1,\"content\":\"x\"}",
		spv_bool(false));
	SP_EXPECT_STR(d->action, "warn");
	SP_EXPECT_STR(d->code, "idempotent_no_progress_warning");
	SP_EXPECT_INT(d->count, 3);
	SP_EXPECT_STR(d->message,
		      "read_file returned the same result 3 times. Use the result already provi"
		      "ded or change the query instead of repeating it unchanged.");
	obs = tool_call_guardrail_controller_observe_call(ctl, "skill_view",
							  sp_json_loads("{\"name\": \"s\"}"),
							  sp_repeat("y", 600), "call_0", false);
	tool_call_guardrail_controller_record_persisted_result(ctl, "call_0", "/tmp/spill.txt");
	SP_EXPECT_STR(obs->notice, NULL);
	SP_EXPECT_STR(obs->stub, NULL);
	obs = tool_call_guardrail_controller_observe_call(ctl, "skill_view",
							  sp_json_loads("{\"name\": \"s\"}"),
							  sp_repeat("y", 600), "call_1", false);
	SP_EXPECT_STR(obs->notice, NULL);
	SP_EXPECT_STR(obs->stub,
		      "[hermes note: this result is byte-identical to the skill_view result ear"
		      "lier this turn (tool_call_id call_0). Refer to that result; it has not c"
		      "hanged. Args: {\"name\":\"s\"}]\n[The referenced result was persisted to"
		      ": /tmp/spill.txt \342\200\224 page through it with read_file if you need"
		      " the full content.]");
	obs = tool_call_guardrail_controller_observe_call(ctl, "skill_view",
							  sp_json_loads("{\"name\": \"s\"}"),
							  sp_repeat("y", 600), "call_2", false);
	SP_EXPECT_STR(obs->notice,
		      "[hermes note: this is the 3rd consecutive identical call to skill_view w"
		      "ith identical arguments returning the same result. Do not repeat it \342"
		      "\200\224 change arguments, use a different tool, or proceed with what yo"
		      "u have.]");
	SP_EXPECT_STR(obs->stub,
		      "[hermes note: this result is byte-identical to the skill_view result ear"
		      "lier this turn (tool_call_id call_0). Refer to that result; it has not c"
		      "hanged. Args: {\"name\":\"s\"}]\n[The referenced result was persisted to"
		      ": /tmp/spill.txt \342\200\224 page through it with read_file if you need"
		      " the full content.]");
	obs = tool_call_guardrail_controller_observe_call(ctl, "skill_view",
							  sp_json_loads("{\"name\": \"s\"}"),
							  sp_repeat("y", 600), "call_3", false);
	SP_EXPECT_STR(obs->notice,
		      "[hermes note: this is the 4th consecutive identical call to skill_view w"
		      "ith identical arguments returning the same result. Do not repeat it \342"
		      "\200\224 change arguments, use a different tool, or proceed with what yo"
		      "u have.]");
	SP_EXPECT_STR(obs->stub,
		      "[hermes note: this result is byte-identical to the skill_view result ear"
		      "lier this turn (tool_call_id call_0). Refer to that result; it has not c"
		      "hanged. Args: {\"name\":\"s\"}]\n[The referenced result was persisted to"
		      ": /tmp/spill.txt \342\200\224 page through it with read_file if you need"
		      " the full content.]");
	obs = tool_call_guardrail_controller_observe_call(ctl, "skill_view",
							  sp_json_loads("{\"name\": \"s\"}"),
							  sp_repeat("y", 600), "call_4", false);
	SP_EXPECT_STR(obs->notice,
		      "[hermes note: this is the 5th consecutive identical call to skill_view w"
		      "ith identical arguments returning the same result. Do not repeat it \342"
		      "\200\224 change arguments, use a different tool, or proceed with what yo"
		      "u have.]");
	SP_EXPECT_STR(obs->stub,
		      "[hermes note: this result is byte-identical to the skill_view result ear"
		      "lier this turn (tool_call_id call_0). Refer to that result; it has not c"
		      "hanged. Args: {\"name\":\"s\"}]\n[The referenced result was persisted to"
		      ": /tmp/spill.txt \342\200\224 page through it with read_file if you need"
		      " the full content.]");
	SP_EXPECT(tool_call_guardrail_controller_halt_decision(ctl) != NULL);
	SP_EXPECT_STR(tool_call_guardrail_controller_halt_decision(ctl)->action, "halt");
	SP_EXPECT_STR(tool_call_guardrail_controller_halt_decision(ctl)->code,
		      "identical_call_streak_halt");
	SP_EXPECT_INT(tool_call_guardrail_controller_halt_decision(ctl)->count, 5);
	SP_EXPECT_STR(tool_call_guardrail_controller_halt_decision(ctl)->message,
		      "Stopped skill_view: the same call with identical arguments returned the "
		      "same result 5 times in a row. Stop repeating it unchanged; use the resul"
		      "t already provided or change strategy.");
	ctl = tool_call_guardrail_controller_new(tool_call_guardrail_config_from_mapping(
		sp_json_loads(
			"{\"loop_caps\": {\"max_subagents\": \"2\", \"max_web_searches\": 1}}"),
		NULL));
	d = tool_call_guardrail_controller_before_call(ctl, "web_search",
						       sp_json_loads("{\"q\": 1}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_before_call(ctl, "web_search",
						       sp_json_loads("{\"q\": 2}"));
	SP_EXPECT_STR(d->action, "block");
	SP_EXPECT_STR(d->code, "loop_web_search_cap");
	SP_EXPECT_INT(d->count, 1);
	SP_EXPECT_STR(d->message,
		      "Blocked web_search: this turn has already made 1 web searches, the per-t"
		      "urn limit. This looks like a runaway search loop. Work with the results "
		      "you already have and give the user your answer.");
	d = tool_call_guardrail_controller_before_call(ctl, "delegate_task",
						       sp_json_loads("{\"tasks\": [1, 2]}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_before_call(ctl, "delegate_task",
						       sp_json_loads("{\"action\": \"Stop\"}"));
	SP_EXPECT_STR(d->action, "allow");
	SP_EXPECT_STR(d->code, "allow");
	SP_EXPECT_INT(d->count, 0);
	d = tool_call_guardrail_controller_before_call(ctl, "delegate_task",
						       sp_json_loads("{\"goal\": \"g\"}"));
	SP_EXPECT_STR(d->action, "block");
	SP_EXPECT_STR(d->code, "loop_subagent_cap");
	SP_EXPECT_INT(d->count, 2);
	SP_EXPECT_STR(d->message,
		      "Blocked delegate_task: this turn has already spawned 2 subagents (limit "
		      "2). This looks like a runaway delegation loop. Finish the work with the "
		      "results you have and answer the user.");
}

/**
 * @brief The fallback failure classifier.
 */

static void test_classify(void)
{
	const char *suffix;

	SP_EXPECT(tool_guardrails_classify_tool_failure("terminal", "{\"exit_code\": 2}", &suffix));
	SP_EXPECT_STR(suffix, " [exit 2]");
	SP_EXPECT(
		!tool_guardrails_classify_tool_failure("terminal", "{\"exit_code\": 0}", &suffix));
	SP_EXPECT_STR(suffix, "");
	SP_EXPECT(!tool_guardrails_classify_tool_failure("terminal", "{\"exit_code\": false}",
							 &suffix));
	SP_EXPECT_STR(suffix, "");
	SP_EXPECT(tool_guardrails_classify_tool_failure(
		"memory", "{\"success\": false, \"error\": \"would exceed the limit\"}", &suffix));
	SP_EXPECT_STR(suffix, " [full]");
	SP_EXPECT(tool_guardrails_classify_tool_failure("read_file", "{\"error\": \"nope\"}",
							&suffix));
	SP_EXPECT_STR(suffix, " [error]");
	SP_EXPECT(tool_guardrails_classify_tool_failure("x", "Error: bad", &suffix));
	SP_EXPECT_STR(suffix, " [error]");
	SP_EXPECT(!tool_guardrails_classify_tool_failure("write_file", "{\"bytes_written\": 2}",
							 &suffix));
	SP_EXPECT_STR(suffix, "");
	SP_EXPECT(!tool_guardrails_classify_tool_failure("x", "fine", &suffix));
	SP_EXPECT_STR(suffix, "");
}

/**
 * @brief A memory result whose error is null is a plain error, not a full memory.
 *
 * The original raised on it instead of classifying it.
 */

static void test_memory_null_error(void)
{
	const char *suffix;

	SP_EXPECT(tool_guardrails_classify_tool_failure(
		"memory", "{\"success\": false, \"error\": null}", &suffix));
	SP_EXPECT_STR(suffix, " [error]");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_controller);
	SP_RUN(test_classify);
	SP_RUN(test_memory_null_error);

	return sp_test_report();
}
