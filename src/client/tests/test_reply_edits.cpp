/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/reply_edits: fenced blocks and the target check.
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
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_code_block);
	SP_RUN(test_fits_target);

	return sp_test_report();
}
