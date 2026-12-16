/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the tool_result_classification module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/tool_result_classification.h>
#include <common/sp_test.h>

/**
 * @brief Side-effect and landed-write classification of tool results.
 */

static void test_tool_result_classification(void)
{
	SP_EXPECT(tool_result_classification_file_mutation_result_landed("write_file",
									 "{\"bytes_written\": 3}"));
	SP_EXPECT(!tool_result_classification_file_mutation_result_landed(
		"write_file", "{\"error\": \"x\", \"bytes_written\": 3}"));
	SP_EXPECT(tool_result_classification_file_mutation_result_landed("patch",
									 "{\"success\": true}"));
	SP_EXPECT(!tool_result_classification_file_mutation_result_landed("patch",
									  "{\"success\": 1}"));
	SP_EXPECT(!tool_result_classification_file_mutation_result_landed("patch", "not json"));
	SP_EXPECT(!tool_result_classification_file_mutation_result_landed("terminal",
									  "{\"success\": true}"));
	SP_EXPECT(!tool_result_classification_tool_may_have_side_effect("read_file"));
	SP_EXPECT(tool_result_classification_tool_may_have_side_effect("terminal"));
	SP_EXPECT(tool_result_classification_tool_may_have_side_effect("mcp_x"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_tool_result_classification);

	return sp_test_report();
}
