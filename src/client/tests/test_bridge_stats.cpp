/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the one-shot session statistics: selection, elapsed time, layout. */

#include <client/bridge/bridge_stats.h>
#include <common/sp_test.h>

/**
 * @brief The session picked: the named one, the newest running, the newest.
 */

static void test_select(void)
{
	sp_val *sessions = sp_json_loads(
		"[{\"session\": \"a\", \"state\": \"exited (0)\", \"started\": \"2026-01-02\"},"
		" {\"session\": \"b\", \"state\": \"exited (1)\", \"started\": \"2026-01-03\"}]");

	SP_EXPECT_STR(spv_get_str(bridge_stats_select_session(sessions, NULL), "session"), "b");
	SP_EXPECT_STR(spv_get_str(bridge_stats_select_session(sessions, "a"), "session"), "a");
	SP_EXPECT(!bridge_stats_select_session(sessions, "zz"));
	SP_EXPECT_STR(sp_err_msg(), "the bridge has no session zz");
	sp_err_clear();
	SP_EXPECT(!bridge_stats_select_session(spv_list(), NULL));
	SP_EXPECT_STR(sp_err_msg(), "no bridge session: the bridge has started none");
	sp_err_clear();
}

/**
 * @brief The summary lines, statuses by decreasing count then by name.
 */

static void test_render(void)
{
	sp_val *record = sp_json_loads("{\"session\": \"s1\", \"state\": \"exited (0)\", "
				       "\"started\": \"2026-01-01T00:00:00\", \"cwd\": \"/w\", "
				       "\"messages_sent\": 2}");
	sp_val *counts = sp_json_loads("{\"ok\": 3, \"error\": 1, \"denied\": 1}");
	Strv *lines = bridge_stats_render(record, true, 5, counts);

	SP_EXPECT_STR(sp_join("|", lines),
		      "session   s1|state     exited (0)|started   2026-01-01T00:00:00|elapsed   "
		      "unavailable (the record keeps the start, not the end)|cwd       /w|"
		      "messages  2 sent|tool calls  5 recorded: 3 ok, 1 denied, 1 error");

	record = sp_json_loads("{\"session\": \"s1\", \"state\": \"idle\", \"started\": null, "
			       "\"cwd\": \"/w\", \"messages_sent\": 2}");
	lines = bridge_stats_render(record, false, 0, spv_dict());
	SP_EXPECT_STR(sp_join("|", lines),
		      "session   s1|state     idle|started   None|elapsed   unavailable (no "
		      "recorded start time)|cwd       /w|messages  2 sent|tool calls  unavailable "
		      "(no recorded audit session for this bridge session)");
	SP_EXPECT_STR(bridge_stats_elapsed(spv_str("2000-01-01T00:00:00"), spv_str("idle")) ?
			      "set" : NULL,
		      "set");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_select);
	SP_RUN(test_render);

	return sp_test_report();
}
