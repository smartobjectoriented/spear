/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the web search adapter's offline parts. */

#include <common/sp_test.h>

#include <client/harness/web/web_search.h>

/**
 * @brief The layout the source display parses, and the empty query.
 */

static void test_format(void)
{
	sp_val *results = sp_json_loads(
		"[{\"title\":\"T\",\"url\":\"https://a\",\"snippet\":\"S\",\"published\":\"2d\"},"
		"{\"title\":\"U\",\"url\":\"https://b\",\"snippet\":\"\"}]");

	SP_EXPECT_STR(web_search_format_results(results),
		      "[1] T\n    https://a\n    Provider date/age: 2d\n    S\n\n[2] U\n    https://b\n    ");
	SP_EXPECT_STR(web_search_format_results(spv_list()), "");
	SP_EXPECT_INT(spv_len(web_search_search_web("   ", 6)), 0);
	SP_EXPECT(!sp_err());
	SP_EXPECT_INT(spv_len(web_search_search_web(NULL, 6)), 0);
	SP_EXPECT_STR(web_search_search_backends()->items[1], "mojeek");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_format);

	return sp_test_report();
}
