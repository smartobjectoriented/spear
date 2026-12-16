/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the loop_constants module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/loop_constants.h>
#include <common/sp_test.h>

/**
 * @brief Trailing continue-intent detection and the loop's message texts.
 */

static void test_loop_constants(void)
{
	SP_EXPECT(loop_constants_trailing_continue_intent("Let me now check the file."));
	SP_EXPECT(loop_constants_trailing_continue_intent("I'll now run tests:"));
	SP_EXPECT(!loop_constants_trailing_continue_intent(
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok ok "
		"ok ok ok ok ok ok ok ok ok ok ok let me now go"));
	SP_EXPECT(!loop_constants_trailing_continue_intent("Done. The answer is 4."));
	SP_EXPECT(loop_constants_trailing_continue_intent("Next, I will edit it\342\200\246"));
	SP_EXPECT(!loop_constants_trailing_continue_intent(NULL));
	SP_EXPECT_STR(LOOP_CONSTANTS_LENGTH_CONTINUATION_OUTPUT_LIMIT,
		      "[System: Your previous response was truncated by the output length limit"
		      ". Continue exactly where you left off. Do not restart or repeat prior te"
		      "xt. Finish the answer directly.]");
	SP_EXPECT_STR(LOOP_CONSTANTS_EMPTY_TOOL_RESPONSE_NUDGE,
		      "You just executed tool calls but returned an empty response. Please proc"
		      "ess the tool results above and continue with the task.");
	SP_EXPECT_STR(LOOP_CONSTANTS_CODEX_ACK_CONTINUATION_NUDGE,
		      "[System: Continue now. Execute the required tool calls and only send you"
		      "r final answer after completing the task.]");
	SP_EXPECT_STR(LOOP_CONSTANTS_DROPPED_TOOLCALL_NUDGE_CONTENT,
		      "Your previous turn indicated a tool call but none was included. Do not n"
		      "arrate a plan or restate intent \342\200\224 issue the actual tool call "
		      "now to continue the task.");
	SP_EXPECT_STR(LOOP_CONSTANTS_MAX_ITERATIONS_SUMMARY_REQUEST,
		      "You've reached the maximum number of tool-calling iterations allowed. Pl"
		      "ease provide a final response summarizing what you've found and accompli"
		      "shed so far, without calling any more tools.");
	SP_EXPECT_STR(LOOP_CONSTANTS_INVALID_JSON_SIBLING_RESULT,
		      "Skipped: other tool call in this response had invalid JSON.");
	SP_EXPECT_STR(LOOP_CONSTANTS_TRUNCATED_RESPONSE,
		      "Response truncated due to output length limit");
	SP_EXPECT_STR(sp_fmt(LOOP_CONSTANTS_INVALID_JSON_RESULT, "Expecting value"),
		      "Error: Invalid JSON arguments. Expecting value. For tools with no requir"
		      "ed parameters, use an empty object: {}. Please retry with valid JSON.");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_loop_constants);

	return sp_test_report();
}
