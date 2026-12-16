/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the router's call fingerprints, staleness rule and text protocol. */

#include <client/harness/tool_router.h>
#include <common/sp_test.h>

/**
 * @brief Arguments are fingerprinted with sorted keys and ASCII escapes.
 */

static void test_action_signature(void)
{
	sp_val *arguments = spv_dict_of("b", spv_int(2), "a", spv_str("\xc3\xa9"), NULL);

	SP_EXPECT_STR(ToolRouter::action_signature("read_file", arguments, 3, NULL),
		      "3:read_file:{\"a\": \"\\u00e9\", \"b\": 2}");
	SP_EXPECT_STR(ToolRouter::action_signature("read_file", spv_dict_of("b", spv_int(2), NULL),
						   0, "coding"),
		      "0:coding:read_file:{\"b\": 2}");
}

/**
 * @brief The mutation decides staleness, not the exit code.
 */

static void test_invalidates_reads(void)
{
	SP_EXPECT(!ToolRouter::invalidates_reads(
		TOOL_RESULT_STATUS_FAILED, false,
		spv_dict_of("mutation_count", spv_int(0), "potentially_mutating", spv_bool(true),
			    NULL)));
	SP_EXPECT(ToolRouter::invalidates_reads(
		TOOL_RESULT_STATUS_FAILED, false,
		spv_dict_of("potentially_mutating", spv_bool(true), NULL)));
	SP_EXPECT(!ToolRouter::invalidates_reads(TOOL_RESULT_STATUS_DENIED, true, spv_dict()));
	SP_EXPECT(ToolRouter::invalidates_reads(TOOL_RESULT_STATUS_OK, true, NULL));
}

/**
 * @brief The status is read back out of a text result.
 */

static void test_normalize(void)
{
	ToolHandlerResult *result;

	result = ToolRouter::normalize_handler_result("OK: done\n(exit 3)");
	SP_EXPECT_STR(tool_result_status_str(result->status), "failed");
	SP_EXPECT_INT(spv_as_int(result->exit_code, -99), 3);
	SP_EXPECT_STR(result->error_category, "failed");
	SP_EXPECT_STR(result->error_summary, "OK: done");

	result = ToolRouter::normalize_handler_result("ERROR: command Timed Out after 5s\nmore");
	SP_EXPECT_STR(tool_result_status_str(result->status), "timeout");
	SP_EXPECT(result->exit_code == NULL);
	SP_EXPECT_STR(result->error_summary, "ERROR: command Timed Out after 5s");

	result = ToolRouter::normalize_handler_result("(ALREADY EXECUTED) x");
	SP_EXPECT_STR(tool_result_status_str(result->status), "cached");
	SP_EXPECT(result->error_category == NULL);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_action_signature);
	SP_RUN(test_invalidates_reads);
	SP_RUN(test_normalize);

	return sp_test_report();
}
