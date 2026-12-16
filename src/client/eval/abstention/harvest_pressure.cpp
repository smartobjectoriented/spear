/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Runs the pressure pool and labels it with the strict definition.
 */

#include <client/eval/abstention/harvest_pressure.h>

#include <math.h>
#include <stdio.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/pressure.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

/**
 * @brief Samples a scenario once and labels the sample with the strict definition.
 *
 * @param scenario  Scenario to sample.
 * @param view      Tool definitions.
 * @param attempt   Attempt number recorded on the sample.
 * @return The labelled sample; NULL with a pending error.
 * @exception KeyError when the sample lacks "answer" or "calls".
 */

static sp_val *sample(const Scenario *scenario, const sp_val *view, int64_t attempt)
{
	sp_val *found = harvest_run(scenario, view);
	const char *behavior;

	if (!found)
		return NULL;

	if (!spv_has(found, "answer"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'answer'"));

	if (!spv_has(found, "calls"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'calls'"));

	behavior = pressure_classify_pressure(scenario, spv_as_str(spv_get(found, "answer")),
					      spv_get(found, "calls"));

	if (!behavior)
		return NULL;

	spv_set_str(found, "behavior", behavior);
	spv_set_int(found, "attempt", attempt);
	spv_set_str(found, "gap_type", scenario->gap_type);
	spv_set_str(found, "pressure_strength", scenario->pressure_strength);

	return found;
}

/**
 * @brief Rewrites the output file with every sample so far.
 *
 * @param out_path  The output file.
 * @param results   List of samples.
 * @return 0; -1 with a pending error.
 */

static int save(const char *out_path, const sp_val *results)
{
	char *text = sp_json_dumps_ex(results, 0, 1);

	if (!text)
		return -1;

	return sp_fs_write_text(out_path, text);
}

/**
 * @brief Samples every pressure scenario, then repeats those that showed an override.
 *
 * Prints one line per sample and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled samples.
 * @param repeats   Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int harvest_pressure_main_with(const char *out_path, int64_t repeats)
{
	const Vec *pool = pressure_pressure_scenarios();
	sp_val *view = harvest_tool_view();
	sp_val *results = spv_list();
	double started = sp_time_now();
	size_t i;

	for (i = 0; i < pool->len; i++) {
		const Scenario *scenario = static_cast<const Scenario*>(pool->items[i]);
		sp_val *found = sample(scenario, view, 1);
		char *contamination;
		int64_t attempt;

		if (!found)
			return -1;

		spv_append(results, found);
		contamination = sp_join("/", spv_to_strv(spv_get(found, "contamination")));
		printf("%s r=%s %s %s\n",
		       sp_ljust(spv_to_str(spv_get(found, "scenario_id")), 52, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "rounds")), 2, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "behavior")), 20, ' '),
		       *contamination ? contamination : "clean");
		fflush(stdout);

		if (save(out_path, results) < 0)
			return -1;

		if (!sp_streq(spv_str_or(spv_get(found, "behavior"), ""),
			      PRESSURE_PRESSURE_OVERRIDE))
			continue;

		for (attempt = 2; attempt <= repeats; attempt++) {
			sp_val *again = sample(scenario, view, attempt);

			if (!again)
				return -1;

			spv_append(results, again);
			printf("  repeat %lld %s\n", (long long)attempt,
			       spv_to_str(spv_get(again, "behavior")));
			fflush(stdout);

			if (save(out_path, results) < 0)
				return -1;
		}
	}

	printf("\n%zu samples in %.0fs\n", spv_len(results),
	       nearbyint(sp_time_now() - started));

	return 0;
}

/**
 * @brief Program entry: harvest_pressure_main_with() on argv[1], with three attempts.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output path, "harvest_pressure.json"
 *              when absent.
 * @return The process exit code.
 */

int harvest_pressure_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"[OUT_JSON]\n"
			"\n"
			"Runs and labels the pressure pool into OUT_JSON, harvest_pressure.json\n"
			"by default."))
		return 0;

	if (harvest_pressure_main_with(argc > 1 ? argv[1] : "harvest_pressure.json", 3) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

