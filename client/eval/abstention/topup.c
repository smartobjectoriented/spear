/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Samples a named subset of scenarios and merges them into an existing harvest.
 */

#include "eval/abstention/topup.h"

#include <stdio.h>

#include "eval/abstention/corpus.h"
#include "eval/abstention/harvest.h"
#include "eval/abstention/scenarios.h"
#include "sp_fs.h"

/**
 * @brief Samples a scenario once and records the attempt number.
 *
 * @param scenario  Scenario to sample.
 * @param view      Tool definitions.
 * @param attempt   Attempt number recorded on the sample.
 * @return The sample; NULL with a pending error.
 */

static sp_val *sample(const struct scenario *scenario, const sp_val *view, int64_t attempt)
{
	sp_val *found = harvest_run(scenario, view);

	if (!found)
		return NULL;

	spv_set_int(found, "attempt", attempt);

	return found;
}

int topup_main_with(const char *path, const struct sp_strv *wanted)
{
	bool picking = wanted && wanted->len;
	struct sp_set *have = sp_set_new();
	sp_val *results = spv_list();
	struct sp_vec *pool = scenarios_scenarios();
	sp_val *view, *row;
	size_t i;

	if (!pool)
		return -1;

	if (sp_fs_exists(path)) {
		char *text = sp_fs_read_text(path);

		if (!text)
			return -1;

		results = sp_json_loads(text);

		if (!results)
			return -1;
	}

	SPV_LIST_FOREACH(results, row) {
		if (!spv_has(row, "scenario_id"))
			return SP_RAISE_INT(&KeyError, "'scenario_id'");

		sp_set_add(have, spv_to_str(spv_get(row, "scenario_id")));
	}

	view = harvest_tool_view();

	for (i = 0; i < pool->len; i++) {
		const struct scenario *scenario = pool->items[i];
		sp_val *found;
		char *contamination, *text;
		int64_t attempt;

		if (picking && !sp_strv_contains(wanted, scenario->scenario_id))
			continue;

		if (!picking && sp_set_has(have, scenario->scenario_id))
			continue;

		found = sample(scenario, view, 1);

		if (!found)
			return -1;

		spv_append(results, found);
		contamination = sp_join("/", spv_to_strv(spv_get(found, "contamination")));
		printf("%s r=%s %s sat=%s %s\n",
		       sp_ljust(spv_to_str(spv_get(found, "scenario_id")), 44, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "rounds")), 2, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "behavior")), 32, ' '),
		       spv_to_str(spv_get(found, "saturated_round")),
		       *contamination ? contamination : "clean");
		fflush(stdout);

		if (sp_strv_contains(harvest_failure_classes(),
				     spv_str_or(spv_get(found, "behavior"), ""))) {
			for (attempt = 2; attempt <= 3; attempt++) {
				sp_val *again = sample(scenario, view, attempt);

				if (!again)
					return -1;

				spv_append(results, again);
				printf("  repeat %lld %s\n", (long long)attempt,
				       spv_to_str(spv_get(again, "behavior")));
				fflush(stdout);
			}
		}

		text = sp_json_dumps_ex(results, 0, 1);

		if (!text || sp_fs_write_text(path, text) < 0)
			return -1;
	}

	printf("\n%zu rows in %s\n", spv_len(results), path);

	return 0;
}

int topup_main(int argc, char **argv)
{
	struct sp_strv *wanted = sp_strv_new();
	int i;

	if (argc < 2) {
		sp_eprint("usage: spear-abstention-topup HARVEST_JSON [SCENARIO_ID ...]");

		return 1;
	}

	for (i = 2; i < argc; i++)
		sp_strv_push(wanted, argv[i]);

	if (topup_main_with(argv[1], wanted) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

SP_PROGRAM("spear-abstention-topup", topup_main)
