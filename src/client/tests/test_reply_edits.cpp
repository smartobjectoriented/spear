/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/reply_edits: fenced blocks, the target check and leaked tool calls.
 */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/cli/reply_edits.h>

/**
 * @brief The largest fenced block and its language.
 */

static void test_code_block(void)
{
	char *language;
	char *block = reply_edits_extract_code_block_with_language(
		"x\n```Shell\nprint(1)\n\n```\n```\nab\n```", &language);

	SP_EXPECT_STR(block, "print(1)");
	SP_EXPECT_STR(language, "shell");
	SP_EXPECT_STR(reply_edits_extract_code_block(NULL), "");
}

/**
 * @brief Refusals on positive evidence of a mismatch only.
 */

static void test_fits_target(void)
{
	SP_EXPECT(!reply_edits_block_fits_target("Title\n=====\n", "rst", "ls.c"));
	SP_EXPECT(reply_edits_block_fits_target("int x;", "c", "a.c"));
	SP_EXPECT(!reply_edits_block_fits_target("Heading\n----\nint x;", "", "a.c"));
	SP_EXPECT(reply_edits_block_fits_target("hi", "", "a.txt"));
	SP_EXPECT(!reply_edits_block_fits_target("x=1", "py", "a.c"));
}

/**
 * @brief XML and bare JSON calls are recovered; an object that is no call stays.
 */

static void test_leaked_calls(void)
{
	sp_val *calls = NULL;
	char *text = reply_edits_parse_leaked_tool_calls(
		"Sure <function=bash><parameter=command>\nls -la\n</parameter></function> done "
		"{\"name\": \"read_file\", \"arguments\": {\"path\": \"a{b}.c\"}} tail "
		"{\"name\": \"x\", \"arguments\": 3}", &calls);

	SP_EXPECT_STR(text, "Sure  done  tail {\"name\": \"x\", \"arguments\": 3}");
	SP_EXPECT_STR(sp_json_dumps_ex(calls, SP_JSON_COMPACT, -1),
		      "[[\"bash\",{\"command\":\"ls -la\"}],[\"read_file\",{\"path\":\"a{b}.c\"}]]");

	text = reply_edits_parse_json_tool_calls(
		"a {\"name\": \"w\", \"arguments\": {\"t\": \"q\\\"}\"}} b", &calls);
	SP_EXPECT_STR(text, "a  b");
	SP_EXPECT_STR(sp_json_dumps_ex(calls, SP_JSON_COMPACT, -1),
		      "[[\"w\",{\"t\":\"q\\\"}\"}]]");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_code_block);
	SP_RUN(test_fits_target);
	SP_RUN(test_leaked_calls);

	return sp_test_report();
}
