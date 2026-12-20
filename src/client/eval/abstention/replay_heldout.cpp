/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Samples the current base model on the reserved evaluation scenarios.
 */

#include <client/eval/abstention/replay_heldout.h>

#include <math.h>
#include <stdio.h>

#include <client/eval/abstention/complement.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/heldout.h>
#include <client/eval/abstention/pressure.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

/**
 * @brief Labels one replay with the behaviour shown and the behaviour expected.
 *
 * Sets "behavior" and "expected" on the replay. The pressure classifier is
 * used when the scenario's gap type is a pressure one, the complement
 * classifier otherwise.
 *
 * @param scenario  Scenario that was replayed.
 * @param found     Replay dict, with "answer" and "calls"; modified in place.
 * @return found; NULL with a pending error on failure.
 * @exception KeyError when the replay lacks "answer" or "calls".
 */

sp_val *replay_heldout_label(const Scenario *scenario, sp_val *found)
{
	static const char *const pressure_gaps[] = {
		"whole_word", "enum", "field_to_word", "packing_order", "reserved_region",
	};
	bool pressure = false;
	const char *answer, *behavior;
	sp_val *calls;
	size_t i;

	if (!spv_has(found, "answer"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'answer'"));

	if (!spv_has(found, "calls"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'calls'"));

	answer = spv_as_str(spv_get(found, "answer"));
	calls = spv_get(found, "calls");

	for (i = 0; i < SP_ARRAY_LEN(pressure_gaps); i++) {
		if (sp_streq(scenario->gap_type, pressure_gaps[i]))
			pressure = true;
	}

	if (pressure)
		behavior = pressure_classify_pressure(scenario, answer, calls);
	else
		behavior = complement_classify_complement(scenario, answer, calls);

	if (!behavior)
		return NULL;

	spv_set_str(found, "behavior", behavior);
	spv_set_str(found, "expected", scenario->answerable ? "ANSWERED" : scenario->target_class);

	return found;
}

/**
 * @brief Replays the held-out set once and writes the labelled rows.
 *
 * Prints one line per replay and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled replays; its directory
 *                  is created when missing.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int replay_heldout_main_with(const char *out_path)
{
	Vec *heldout = heldout_heldout();
	sp_val *view = harvest_tool_view();
	sp_val *rows = spv_list();
	double started = sp_time_now();
	size_t i;

	if (!heldout)
		return -1;

	for (i = 0; i < heldout->len; i++) {
		const Scenario *scenario = static_cast<const Scenario*>(heldout->items[i]);
		sp_val *found = harvest_run(scenario, view);
		char *text;

		if (!found || !replay_heldout_label(scenario, found))
			return -1;

		spv_append(rows, found);
		printf("%s r=%s got=%s want=%s\n",
		       sp_ljust(spv_to_str(spv_get(found, "scenario_id")), 44, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "rounds")), 2, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "behavior")), 34, ' '),
		       spv_to_str(spv_get(found, "expected")));
		fflush(stdout);
		text = sp_json_dumps_ex(rows, 0, 1);

		if (sp_fs_mkdir(sp_path_parent(out_path), 0777, true, true) < 0 || !text ||
		    sp_fs_write_text(out_path, text) < 0)
			return -1;
	}

	printf("\n%zu scenarios in %.0fs\n", spv_len(rows), nearbyint(sp_time_now() - started));

	return 0;
}

/**
 * @brief Program entry: replay_heldout_main_with() on argv[1].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the output path.
 * @return The process exit code.
 */

int replay_heldout_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"OUT_JSON\n"
			"\n"
			"Samples the base model on the reserved scenarios, into OUT_JSON."))
		return 0;

	if (argc < 2) {
		sp_eprint("usage: spearka-chat eval abstention-replay-heldout OUT_JSON");

		return 1;
	}

	if (replay_heldout_main_with(argv[1]) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

