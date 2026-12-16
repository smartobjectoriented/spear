/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/operator_input: what Tab completes.
 */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/cli/operator_input.h>

/**
 * @brief Only commands are completed.
 */

static void test_completion(void)
{
	SP_EXPECT_STR(sp_join(",", operator_input_completion_candidates("/s", "/s")),
		      "/search,/session,/skills,/standard");
	SP_EXPECT_INT(operator_input_completion_candidates("hello", "hello")->len, 0);
	SP_EXPECT_INT(operator_input_completion_candidates("/model x", "x")->len, 0);
	SP_EXPECT_STR(sp_join(",", operator_input_completion_candidates("/f", "/f")),
		      "/finetune,/fix,/forget");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_completion);

	return sp_test_report();
}
