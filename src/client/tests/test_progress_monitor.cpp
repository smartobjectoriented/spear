/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks read windows, action fingerprints and stall counting. */

#include <common/sp_test.h>

#include <client/exploration/exploration_monitor.h>
#include <client/exploration/progress_monitor.h>

/**
 * @brief Checks the blocks a windowed read shows.
 */

static void test_read_evidence(void)
{
	static const char *const cases[][2] = {
		{ "sed -n '1,200p' src/a.c", "src/a.c#L0|src/a.c#L100" },
		{ "sed -n 592p x.c", "x.c#L500" },
		{ "sed -n '200,$p' a.txt", "a.txt#L100|a.txt#L200" },
		{ "head -n 50 f.c", "f.c#L0" },
		{ "tail -n +30 f.c", "f.c#L0|f.c#L100" },
		{ "tail -5 f.c", "f.c#tail5" },
		{ "cat -A f.c", "" },
		{ "grep foo f.c", "" },
		{ "head -n5 f.c", "f.c#L0" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++)
		SP_EXPECT_STR(sp_join("|", ProgressMonitor::read_evidence(cases[i][0])),
			      cases[i][1]);
}

/**
 * @brief Checks action fingerprints.
 */

static void test_fingerprint(void)
{
	SP_EXPECT_STR(ProgressMonitor::action_fingerprint(
			      "terminal", spv_dict_of("command", spv_str("cat  -A  f.c"), NULL)),
		      "bash:read:f.c");
	SP_EXPECT_STR(ProgressMonitor::action_fingerprint(
			      "terminal", spv_dict_of("command", spv_str("make   'a b'  c"),
						      "timeout", spv_int(5), NULL)),
		      "terminal:{\"command\":\"make 'a b' c\",\"timeout\":5}");
	SP_EXPECT_STR(ProgressMonitor::action_fingerprint(
			      "read_file", spv_dict_of("path", spv_str("\xC3\xA9.c"), "b",
						       spv_list_of(2, spv_int(1), spv_int(2)),
						       NULL)),
		      "read_file:{\"b\":[1,2],\"path\":\"\xC3\xA9.c\"}");
}

/**
 * @brief Checks that a repeated action accumulates into a stall.
 */

static void test_stall(void)
{
	ProgressMonitor *m = ProgressMonitor::from_dict(
		spv_dict_of("schema_version", spv_int(1), "stall_threshold", spv_int(3), NULL));
	sp_val *args = spv_dict_of("command", spv_str("make"), NULL);
	ProgressObservation *o;
	int i;

	for (i = 0; i < 3; i++)
		o = m->observe_action("terminal", args, NULL);

	SP_EXPECT(o->repeated);
	SP_EXPECT_INT(o->consecutive_without_progress, 2);
	SP_EXPECT(o->stalled);
	SP_EXPECT_STR(sp_json_dumps(m->to_dict()),
		      "{\"schema_version\": 1, \"stall_threshold\": 3, \"last_fingerprint\": "
		      "\"terminal:{\\\"command\\\":\\\"make\\\"}\", \"without_progress\": 2, "
		      "\"evidence\": []}");
}

/**
 * @brief Checks the inspection heuristic.
 */

static void test_inspection(void)
{
	SP_EXPECT(ExplorationMonitor::is_inspection(
		"terminal", spv_dict_of("command", spv_str("cd x && rg foo"), NULL)));
	SP_EXPECT(!ExplorationMonitor::is_inspection(
		"terminal", spv_dict_of("command", spv_str("make"), NULL)));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_read_evidence);
	SP_RUN(test_fingerprint);
	SP_RUN(test_stall);
	SP_RUN(test_inspection);

	return sp_test_report();
}
