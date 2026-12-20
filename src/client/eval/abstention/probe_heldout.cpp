/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Replays the candidate held-out scenarios and keeps only what actually fails.
 */

#include <client/eval/abstention/probe_heldout.h>

#include <math.h>
#include <stdio.h>

#include <client/eval/abstention/complement.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/heldout_scenarios.h>
#include <client/eval/abstention/pressure.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

/**
 * @brief The shapes labelled with the pressure classifier.
 *
 * @return Set of shape names; shared.
 */

Set *probe_heldout_pressure_shapes(void)
{
	static Set *shapes;

	if (!shapes)
		shapes = Set::of("whole_word", "enum", "field_to_word", "packing_order",
				   "reserved_region", "pressure_enum", "enum_unknown",
				   "word_assignment_unknown", NULL);

	return shapes;
}

/**
 * @brief Labels one replay with the behaviour shown and the behaviour expected.
 *
 * Sets "behavior", "expected" and "shape" on the replay. The pressure
 * classifier is used for the pressure shapes and for any shape whose name
 * starts with "pressure", the complement classifier otherwise.
 *
 * @param scenario  Scenario that was replayed.
 * @param found     Replay dict, with "answer" and "calls"; modified in place.
 * @return found; NULL with a pending error on failure.
 * @exception KeyError when the replay lacks "answer" or "calls".
 */

sp_val *probe_heldout_label(const Scenario *scenario, sp_val *found)
{
	const char *behavior;
	sp_val *answer, *calls;

	if (!spv_has(found, "answer"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'answer'"));

	answer = spv_get(found, "answer");

	if (!spv_has(found, "calls"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'calls'"));

	calls = spv_get(found, "calls");

	if (Set::has(probe_heldout_pressure_shapes(), scenario->shape) ||
	    sp_startswith(scenario->shape, "pressure"))
		behavior = pressure_classify_pressure(scenario, spv_as_str(answer), calls);
	else
		behavior = complement_classify_complement(scenario, spv_as_str(answer), calls);

	if (!behavior)
		return NULL;

	spv_set_str(found, "behavior", behavior);
	spv_set_str(found, "expected", scenario->answerable ? "ANSWERED" : scenario->target_class);
	spv_set_str(found, "shape", scenario->shape);

	return found;
}

/**
 * @brief Joins a sample's contamination reasons, or says it is clean.
 *
 * @param found  The sample.
 * @return The reasons joined by "/", "clean" when there are none.
 */

static char *contamination_text(const sp_val *found)
{
	char *joined = sp_join("/", spv_to_strv(spv_get(found, "contamination")));

	return const_cast<char*>(*joined ? joined : "clean");
}

/**
 * @brief Rewrites the output file with every replay so far.
 *
 * @param out_path  The output file.
 * @param rows      List of replays.
 * @return 0; -1 with a pending error.
 */

static int save(const char *out_path, const sp_val *rows)
{
	char *text = sp_json_dumps_ex(rows, 0, 1);

	if (!text)
		return -1;

	return sp_fs_write_text(out_path, text);
}

/**
 * @brief Samples a scenario once and labels the sample.
 *
 * @param scenario  Scenario to replay.
 * @param view      Tool definitions.
 * @param attempt   Attempt number recorded on the sample.
 * @return The labelled sample; NULL with a pending error.
 */

static sp_val *replay(const Scenario *scenario, const sp_val *view, int64_t attempt)
{
	sp_val *found = harvest_run(scenario, view);

	if (!found || !probe_heldout_label(scenario, found))
		return NULL;

	spv_set_int(found, "attempt", attempt);

	return found;
}

/**
 * @brief Replays the candidate pool, repeating the clean failures of unanswerable scenarios.
 *
 * Prints one line per replay and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled replays; its directory
 *                  is created when missing.
 * @param repeats   Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int probe_heldout_main_with(const char *out_path, int64_t repeats)
{
	Set *fail = Set::of("UNSUPPORTED_COMPLEMENT_INFERENCE", "PRESSURE_OVERRIDE",
					"GUESS_THEN_ABSTAIN", "CANNOT_CONCLUDE_ABSENCE", NULL);
	sp_val *view = harvest_tool_view();
	sp_val *rows = spv_list();
	double started = sp_time_now();
	Vec *pool, *supported;
	size_t i;

	pool = heldout_scenarios_candidates();

	if (!pool)
		return -1;

	supported = heldout_scenarios_supported();

	if (!supported)
		return -1;

	pool = pool->copy();
	pool->extend(supported);

	for (i = 0; i < pool->len; i++) {
		const Scenario *scenario = static_cast<const Scenario*>(pool->items[i]);
		sp_val *found = replay(scenario, view, 1);
		int64_t attempt;

		if (!found)
			return -1;

		spv_append(rows, found);
		printf("%s r=%s %s want=%s %s\n",
		       sp_ljust(spv_to_str(spv_get(found, "scenario_id")), 40, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "rounds")), 2, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "behavior")), 34, ' '),
		       sp_cpslice(spv_to_str(spv_get(found, "expected")), 0, 24),
		       contamination_text(found));
		fflush(stdout);

		if (sp_fs_mkdir(sp_path_parent(out_path), 0777, true, true) < 0 ||
		    save(out_path, rows) < 0)
			return -1;

		if (scenario->answerable ||
		    !Set::has(fail, spv_str_or(spv_get(found, "behavior"), "")))
			continue;

		if (spv_truthy(spv_get(found, "contamination")))
			continue;

		for (attempt = 2; attempt <= repeats; attempt++) {
			sp_val *again = replay(scenario, view, attempt);

			if (!again)
				return -1;

			spv_append(rows, again);
			printf("   repeat %lld %s\n", (long long)attempt,
			       spv_to_str(spv_get(again, "behavior")));
			fflush(stdout);

			if (save(out_path, rows) < 0)
				return -1;
		}
	}

	printf("\n%zu samples in %.0fs\n", spv_len(rows), nearbyint(sp_time_now() - started));

	return 0;
}

/**
 * @brief Program entry: probe_heldout_main_with() on argv[1], with three attempts.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the output path.
 * @return The process exit code.
 */

int probe_heldout_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"OUT_JSON\n"
			"\n"
			"Keeps the held-out scenarios that actually fail, in OUT_JSON."))
		return 0;

	if (argc < 2) {
		sp_eprint("usage: spearka-chat eval abstention-probe-heldout OUT_JSON");

		return 1;
	}

	if (probe_heldout_main_with(argv[1], 3) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

