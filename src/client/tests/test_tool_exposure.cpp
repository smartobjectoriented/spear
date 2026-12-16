/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of what makes a turn read-only and of the tools a role always keeps. */

#include <client/harness/tool_exposure.h>
#include <common/sp_test.h>

/**
 * @brief Only a general prohibition, or a question about a change, makes a turn read-only.
 */

static void test_read_only_reason(void)
{
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason(
			      "Look at main.c without editing any files."),
		      "the request says \"without editing any files.\"");
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason("Stay read-only and tell me"),
		      "the request says \"Stay read-only\"");
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason(
			      "Fix the greeting and do not edit the unrelated data file"),
		      "");
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason("Implement the read-only command watch"),
		      "");
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason("Could we move X to Y?"),
		      "the request asks whether or how to change something, not for the change");
	SP_EXPECT_STR(ToolExposurePolicy::read_only_reason("fix the bug"), "");
}

/**
 * @brief The floor of each role and toolset.
 */

static void test_floor(void)
{
	SP_EXPECT_STR(sp_join(",", ToolExposurePolicy::floor(AGENT_ROLE_MAIN, false, "coding")),
		      "read_file,search_files,terminal,patch,write_file,delete_file");
	SP_EXPECT_STR(sp_join(",", ToolExposurePolicy::floor(AGENT_ROLE_EXPLORER, false, NULL)),
		      "bash,search_corpus");
	SP_EXPECT_STR(sp_join(",", ToolExposurePolicy::floor(AGENT_ROLE_MAIN, true, NULL)),
		      "bash,search_corpus");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_read_only_reason);
	SP_RUN(test_floor);

	return sp_test_report();
}
