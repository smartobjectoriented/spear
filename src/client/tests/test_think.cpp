/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the think module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/think.h>
#include <common/sp_test.h>

/**
 * @brief Removal of reasoning blocks and tool-call markup.
 */

static void test_think(void)
{
	SP_EXPECT_STR(think_strip_think_blocks("<think>hidden</think>Visible"), "Visible");
	SP_EXPECT_STR(think_strip_think_blocks("A<THINKING>x</Thinking>B"), "AB");
	SP_EXPECT_STR(think_strip_think_blocks("Answer\n<reasoning>unterminated tail"), "Answer");
	SP_EXPECT_STR(think_strip_think_blocks("Use <function> in JS"), "Use <function> in JS");
	SP_EXPECT_STR(think_strip_think_blocks("Done.<function name=\"f\">{}</function> after"),
		      "Done. after");
	SP_EXPECT_STR(
		think_strip_think_blocks("<tool_call>{\"a\":1}</tool_call>text</tool_result>"),
		"text");
	SP_EXPECT_STR(think_strip_think_blocks("stray </think> tag"), "stray tag");
	SP_EXPECT_STR(think_strip_think_blocks(""), "");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_think);

	return sp_test_report();
}
