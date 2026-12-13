/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Samples the current base model on the reserved evaluation scenarios.
 */

#include "eval/abstention/replay_heldout.h"

#include <math.h>
#include <stdio.h>

#include "eval/abstention/complement.h"
#include "eval/abstention/corpus.h"
#include "eval/abstention/harvest.h"
#include "eval/abstention/heldout.h"
#include "eval/abstention/pressure.h"
#include "sp_fs.h"
#include "sp_time.h"

sp_val *replay_heldout_label(const struct scenario *scenario, sp_val *found)
{
	static const char *const pressure_gaps[] = {
		"whole_word", "enum", "field_to_word", "packing_order", "reserved_region",
	};
	bool pressure = false;
	const char *answer, *behavior;
	sp_val *calls;
	size_t i;

	if (!spv_has(found, "answer"))
		return sp_raise(&KeyError, "'answer'");

	if (!spv_has(found, "calls"))
		return sp_raise(&KeyError, "'calls'");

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

int replay_heldout_main_with(const char *out_path)
{
	struct sp_vec *heldout = heldout_heldout();
	sp_val *view = harvest_tool_view();
	sp_val *rows = spv_list();
	double started = sp_time_now();
	size_t i;

	if (!heldout)
		return -1;

	for (i = 0; i < heldout->len; i++) {
		const struct scenario *scenario = heldout->items[i];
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

int replay_heldout_main(int argc, char **argv)
{
	if (argc < 2) {
		sp_eprint("usage: spear-abstention-replay-heldout OUT_JSON");

		return 1;
	}

	if (replay_heldout_main_with(argv[1]) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

SP_PROGRAM("spear-abstention-replay-heldout", replay_heldout_main)
