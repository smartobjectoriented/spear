/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the benchmark trace summary. The expected values are the
 * reference output on the same trace.
 */

#include <common/sp_test.h>

#include <client/benchmarks/scoring.h>
#include <common/sp_fs.h>

/**
 * @brief Counts tokens, reads, actions and conclusive verifications; a torn
 *        line costs one event only.
 */

static void test_summarize_trace(void)
{
	char *directory = sp_fs_mkdtemp(NULL, NULL, NULL);
	char *path = sp_path_join(directory, "trace.jsonl", NULL);

	sp_fs_write_text(
		path,
		"{\"event_type\": \"model_request\", \"input_tokens\": 10, \"output_tokens\": true, "
		"\"context_tokens_estimate\": 7}\n"
		"{\"event_type\": \"file_read\", \"metadata\": {\"path\": \"a.c\"}, "
		"\"action_id\": \"x\"}\n"
		"{\"event_type\": \"file_read\", \"metadata\": {\"file\": \"b.c\"}, "
		"\"action_id\": \"x\"}\n"
		"{\"event_type\": \"file_modified\", \"metadata\": {}, \"action_id\": \"y\"}\n"
		"{\"event_type\": \"verification_passed\", \"metadata\": {\"coverage\": \"full\", "
		"\"category\": \"test\"}}\n"
		"{\"event_type\": \"verification_passed\", \"metadata\": {\"coverage\": \"full\", "
		"\"proves_change\": false}}\n"
		"{\"event_type\": \"compaction\"}\n{torn\n");
	SP_EXPECT_STR(
		sp_json_dumps_ex(scoring_summarize_trace(path), SP_JSON_SORT_KEYS, -1),
		"{\"compactions\": 0, \"context_tokens\": 7, \"distinct_actions\": 2, "
		"\"distinct_files_read\": 2, \"event_counts\": {\"compaction\": 1, "
		"\"file_modified\": 1, \"file_read\": 2, \"model_request\": 1, "
		"\"verification_passed\": 2}, \"events\": 8, \"exploration_calls\": 0, "
		"\"files_modified\": 1, \"files_read\": 2, \"input_tokens\": 10, \"model_calls\": 0, "
		"\"modified_paths\": [\"unknown\"], \"output_tokens\": 1, \"read_paths\": "
		"[\"a.c\", \"b.c\"], \"repeated_actions\": 0, \"review_calls\": 0, "
		"\"runtime_verification_categories\": [\"test\"], \"runtime_verifications\": 1, "
		"\"tool_calls\": 0, \"trace_available\": true, \"verifications_failed\": 0, "
		"\"verifications_inconclusive\": 0, \"verifications_passed\": 2}");
	SP_EXPECT_STR(sp_json_dumps_ex(scoring_summarize_trace(sp_cat(path, "x", NULL)),
				       SP_JSON_SORT_KEYS, -1),
		      "{\"events\": 0, \"trace_available\": false}");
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
	SP_RUN(test_summarize_trace);

	return sp_test_report();
}
