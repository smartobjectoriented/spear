/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the prompt_text module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/prompt_text.h>

#include <common/sp_hash.h>
#include <common/sp_test.h>

/**
 * @brief System-prompt texts, compared through their digests.
 */

static void test_prompt_text(void)
{
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_DEFAULT_AGENT_IDENTITY),
		      "36c1f5a2e92cd1d018311eaf4c8f1e8886672eae78212e033c681d0e3d5d506f");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_TASK_COMPLETION_GUIDANCE),
		      "3baa51af2f4d627c2b1b2cffee38919540472a1215558c88e8616443efb7da1c");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_PARALLEL_TOOL_CALL_GUIDANCE),
		      "f47069f4d7c2b7fb68365437cab3225e11ab3fbdf2f6bf42d1f8109d8b61dd30");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_TOOL_USE_ENFORCEMENT_GUIDANCE),
		      "a5456fbfbe454734219a21362cff1e0d0bd7cc29aafe537381211e5215cfc2db");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_OPENAI_MODEL_EXECUTION_GUIDANCE),
		      "eb1af29e4e06384d6d980222dc72c96352a032278c42194e64ce5b6ace689e92");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_CODING_AGENT_GUIDANCE),
		      "7654ad6d0adad49bf43007fd7fa263f8c9982ad6bea3598c7e66eb4aa3307425");
	SP_EXPECT_STR(sp_sha256_hex(PROMPT_TEXT_EDIT_FORMAT_LINE_QWEN),
		      "0e00469b1d10b78570906b8360ef9d602a9f6fcaadd86db74284ccd3d071e20f");
	SP_EXPECT_STR(
		sp_sha256_hex(prompt_text_execution_guidance_text(Set::of("read_file", NULL))),
		"15670f59049d2c3db447064eb2db21444f65fd3144d5d2acb6be9cf0776552c1");
	SP_EXPECT_STR(prompt_text_execution_guidance_text(NULL),
		      PROMPT_TEXT_OPENAI_MODEL_EXECUTION_GUIDANCE);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_prompt_text);

	return sp_test_report();
}
