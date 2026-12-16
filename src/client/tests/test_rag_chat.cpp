/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the /budget command line. */

#include <client/cli/rag_chat.h>
#include <common/sp_test.h>

/**
 * @brief Renders a parsed /budget line as "limit|request", or "malformed".
 *
 * @param line  The line.
 * @return The rendering; the limit is "None" when cleared.
 */

static char *budget(const char *line)
{
	struct rag_chat_parse_budget_command_result *parsed = rag_chat_parse_budget_command(line);

	if (!parsed)
		return (char*)"malformed";

	return sp_fmt("%s|%s", parsed->limit ? spv_to_str(parsed->limit) : "None",
		      parsed->request);
}

/**
 * @brief Showing, clearing and setting the per-turn limit.
 */

static void test_session_limit(void)
{
	SP_EXPECT_STR(budget("/budget"), "show|");
	SP_EXPECT_STR(budget("/budget off"), "None|");
	SP_EXPECT_STR(budget("/budget 12"), "12|");
}

/**
 * @brief A limit with a request bounds that request, stripped.
 */

static void test_one_request(void)
{
	SP_EXPECT_STR(budget("/budget 3  fix the build "), "3|fix the build");
}

/**
 * @brief Zero, words, and a cleared limit with a request are malformed.
 */

static void test_malformed(void)
{
	SP_EXPECT_STR(budget("/budget 0"), "malformed");
	SP_EXPECT_STR(budget("/budget x"), "malformed");
	SP_EXPECT_STR(budget("/budget default x"), "malformed");
	SP_EXPECT(!sp_err());
}

/**
 * @brief A limit too large for an integer still parses, as the largest one.
 */

static void test_huge_limit(void)
{
	SP_EXPECT_STR(budget("/budget 99999999999999999999999"), "9223372036854775807|");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_session_limit);
	SP_RUN(test_one_request);
	SP_RUN(test_malformed);
	SP_RUN(test_huge_limit);

	return sp_test_report();
}
