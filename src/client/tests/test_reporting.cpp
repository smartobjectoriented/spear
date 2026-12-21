/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the benchmark report. The expected values are the reference
 * output on the same rows.
 */

#include <common/sp_test.h>

#include <client/benchmarks/reporting.h>
#include <common/sp_fs.h>

/**
 * @brief Gives five rows over three groups, with every kind of duration.
 *
 * @return A list of row dicts.
 */

static sp_val *sample_rows(void)
{
	return spv_list_of(
		5,
		spv_dict_of("configuration", spv_dict_of("name", spv_str("full"), NULL),
			    "task_class", spv_str("edit"), "success", spv_bool(true),
			    "functionally_correct", spv_bool(true), "duration_seconds",
			    spv_float(2.0), NULL),
		spv_dict_of("configuration", spv_dict_of("name", spv_str("full"), NULL),
			    "task_class", spv_str("edit"), "success", spv_bool(false),
			    "duration_seconds", spv_int(1), NULL),
		spv_dict_of("configuration", spv_dict_of("name", spv_str("full"), NULL),
			    "task_class", spv_str("edit"), "success", spv_bool(false),
			    "functionally_correct", spv_bool(true), "duration_seconds",
			    spv_bool(true), NULL),
		spv_dict_of("configuration", spv_dict_of("name", spv_str("base"), NULL),
			    "task_class", spv_str("review"), "success", spv_bool(true),
			    "duration_seconds", NULL, NULL),
		spv_dict_of("configuration", spv_dict_of("name", spv_str("base"), NULL),
			    "task_class", spv_str("edit"), "success", spv_bool(true),
			    "duration_seconds", spv_float(3.5), NULL));
}

/**
 * @brief Groups are sorted, booleans count as durations, rates are fractions.
 */

static void test_aggregate(void)
{
	SP_EXPECT_STR(
		sp_json_dumps_ex(reporting_aggregate(sample_rows()), SP_JSON_SORT_KEYS, -1),
		"{\"functional_rate\": 0.4, \"functionally_correct\": 2, \"groups\": "
		"{\"base/edit\": {\"functional_rate\": 0.0, \"functionally_correct\": 0, "
		"\"mean_wall_seconds\": 3.5, \"median_wall_seconds\": 3.5, \"n\": 1, "
		"\"success_rate\": 1.0, \"successes\": 1}, \"base/review\": {\"functional_rate\": "
		"0.0, \"functionally_correct\": 0, \"mean_wall_seconds\": null, "
		"\"median_wall_seconds\": null, \"n\": 1, \"success_rate\": 1.0, \"successes\": 1}, "
		"\"full/edit\": {\"functional_rate\": 0.6666666666666666, \"functionally_correct\": "
		"2, \"mean_wall_seconds\": 1.3333333333333333, \"median_wall_seconds\": 1.0, \"n\": "
		"3, \"success_rate\": 0.3333333333333333, \"successes\": 1}}, \"n\": 5, "
		"\"success_rate\": 0.6, \"successes\": 3}");
}

/**
 * @brief The Markdown summary has one line per group and a dash for no median.
 */

static void test_write_report(void)
{
	char *directory = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *json_path, *md_path;

	SP_EXPECT_INT(reporting_write_report(sample_rows(), directory, &json_path, &md_path), 0);
	SP_EXPECT_STR(md_path, sp_path_join(directory, "summary.md", NULL));
	SP_EXPECT_STR(sp_fs_read_text(md_path),
		      "# SPEARKA benchmark summary\n\nRuns: 5\nTask successes: 3 (60.0%)\n"
		      "Functionally correct: 2 (40.0%)\n\nA gap between the two is runs that "
		      "left the right file behind without doing what the task asked.\n\n"
		      "| configuration/task class | N | task success | functionally correct | "
		      "median wall (s) |\n|---|---:|---:|---:|---:|\n"
		      "| base/edit | 1 | 100.0% | 0.0% | 3.50 |\n"
		      "| base/review | 1 | 100.0% | 0.0% | — |\n"
		      "| full/edit | 3 | 33.3% | 66.7% | 1.00 |\n");
	SP_EXPECT(sp_fs_exists(json_path));
	sp_fs_rmtree(directory, true);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_aggregate);
	SP_RUN(test_write_report);

	return sp_test_report();
}
