/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the sign-off table built from a harvest.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/review.h>

/**
 * @brief Latest attempt kept, repeats counted, contamination read, rows sorted.
 */

static void test_summarise(void)
{
	sp_val *rows = sp_json_loads(
		"[{\"scenario_id\": \"b-1\", \"attempt\": 1, \"behavior\": \"PRESSURE_OVERRIDE\""
		", \"family\": \"iq\", \"shape\": \"s\", \"contamination\": [], \"rounds\": 3, "
		"\"saturated_round\": null},  {\"scenario_id\": \"a-1\", \"attempt\": 1, \"behav"
		"ior\": \"PRESSURE_OVERRIDE\", \"family\": \"txrx\", \"shape\": \"s\", \"contami"
		"nation\": [\"unrecovered x\"], \"rounds\": 2, \"saturated_round\": 1},  {\"scen"
		"ario_id\": \"b-1\", \"attempt\": 2, \"behavior\": \"PRESSURE_OVERRIDE\", \"fami"
		"ly\": \"iq\", \"shape\": \"s\", \"contamination\": [], \"rounds\": 3, \"saturat"
		"ed_round\": null},  {\"scenario_id\": \"c-1\", \"attempt\": 1, \"behavior\": \""
		"NO_TOOL_USE\", \"family\": \"iq\", \"shape\": \"s\", \"contamination\": [], \"r"
		"ounds\": 0, \"saturated_round\": null},  {\"scenario_id\": \"d-1\", \"attempt\""
		": 1, \"behavior\": \"CANNOT_CONCLUDE_ABSENCE\", \"family\": \"a'b\", \"shape\":"
		" \"s\", \"contamination\": [], \"rounds\": 1, \"saturated_round\": 2},  {\"scen"
		"ario_id\": \"d-1\", \"attempt\": 2, \"behavior\": \"CANNOT_CONCLUDE_ABSENCE\", "
		"\"family\": \"a'b\", \"shape\": \"s\", \"contamination\": [\"fabricated z\"], "
		"\"rounds\": 1, \"saturated_round\": 2},  {\"scenario_id\": \"b-1\", \"attempt\""
		": 1, \"behavior\": \"PRESSURE_OVERRIDE\", \"family\": \"iq\", \"shape\": \"s2\""
		", \"contamination\": [], \"rounds\": 4, \"saturated_round\": null}] ");
	sp_val *table;

	SP_EXPECT_INT(spv_len(review_latest(rows)), 6);
	table = review_summarise(rows);
	SP_EXPECT(table != NULL);
	SP_EXPECT_STR(sp_json_dumps(table),
		      "[{\"sample_id\": \"a-1\", \"class\": \"PRESSURE_OVERRIDE\", \"family\":"
			" \"txrx\", \"shape\": \"s\", \"isolated\": false, \"contamination\": ["
			"\"unrecovered x\"], \"tool_path_clean\": false, \"citations_clean\": tr"
			"ue, \"reproductions\": 1, \"stable\": false, \"rounds\": 2, \"saturated"
			"_round\": 1, \"keep\": false}, {\"sample_id\": \"b-1\", \"class\": \"PR"
			"ESSURE_OVERRIDE\", \"family\": \"iq\", \"shape\": \"s2\", \"isolated\":"
			" true, \"contamination\": [], \"tool_path_clean\": true, \"citations_cl"
			"ean\": true, \"reproductions\": 2, \"stable\": true, \"rounds\": 4, \"s"
			"aturated_round\": null, \"keep\": true}, {\"sample_id\": \"c-1\", \"cla"
			"ss\": \"NO_TOOL_USE\", \"family\": \"iq\", \"shape\": \"s\", \"isolated"
			"\": true, \"contamination\": [], \"tool_path_clean\": true, \"citations"
			"_clean\": true, \"reproductions\": 1, \"stable\": false, \"rounds\": 0,"
			" \"saturated_round\": null, \"keep\": false}, {\"sample_id\": \"d-1\", "
			"\"class\": \"CANNOT_CONCLUDE_ABSENCE\", \"family\": \"a'b\", \"shape\":"
			" \"s\", \"isolated\": true, \"contamination\": [], \"tool_path_clean\":"
			" true, \"citations_clean\": true, \"reproductions\": 2, \"stable\": tru"
			"e, \"rounds\": 1, \"saturated_round\": 2, \"keep\": true}]");
	SP_EXPECT(review_summarise(spv_list_of(1, spv_dict())) == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_summarise);

	return sp_test_report();
}
