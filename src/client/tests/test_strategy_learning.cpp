/* SPDX-License-Identifier: Apache-2.0 */
/* Checks experiment parsing, trial classification and strategy comparisons. */

#include <common/sp_test.h>

#include <client/agent/host.h>
#include <client/learning/strategy_learning.h>

/**
 * @brief Builds a tool record.
 *
 * @param name     Tool name.
 * @param command  Shell command; NULL for none.
 * @param code     Exit code.
 * @param meta     Metadata dict.
 * @param result   Result text.
 * @return The record.
 */

static struct tool_record *record(const char *name, const char *command, int64_t code,
				  sp_val *meta, const char *result)
{
	struct tool_record *item = tool_record_new("c1", name, spv_dict(), result, true);

	item->command = command;
	item->exit_code = spv_int(code);
	item->metadata = meta;

	return item;
}

/**
 * @brief Builds a stored episode carrying a trial.
 *
 * @param case_     Case label.
 * @param strategy  Strategy of the trial.
 * @param passed    Whether it passed.
 * @param actions   Actions of the episode.
 * @return The episode dict.
 */

static sp_val *episode(const char *case_, const char *strategy, bool passed, int64_t actions)
{
	char *oracle = sp_repeat("a", 64);
	sp_val *trial = spv_dict_of(
		"case", spv_str(case_), "family", spv_str("f"), "oracle", spv_str(oracle), "mode",
		spv_str("adaptive"), "recommendation", spv_str("none"), "strategy",
		spv_str(strategy), "hit_action", passed ? spv_int(1) : NULL, "passed",
		spv_bool(passed), "policy_version", spv_int(2), NULL);
	sp_val *counts = spv_dict_of("actions", spv_int(actions), "mutations", spv_int(0),
				     "model_calls", spv_int(1), NULL);

	return spv_dict_of("counts", counts, "task_status", spv_str("completed"), "reason",
			   spv_str("completed"), "strategy_trial", trial, NULL);
}

/**
 * @brief Checks the experiment reader.
 */

static void test_parse_spec(void)
{
	static const char *const bad[][2] = {
		{"{\"case\":\"c1\",\"case\":\"c2\"}", "duplicate experiment field"},
		{"{\"case\":\"c1\"}",
		 "expected case, family, mode, commands, expected_exit, marker"},
		{"{\"case\":\"c 1\",\"family\":\"f\",\"mode\":\"adaptive\",\"commands\":[\"x\"],"
		 "\"expected_exit\":0,\"marker\":\"m\"}",
		 "invalid experiment labels or mode"},
		{"{\"case\":\"c1\",\"family\":\"f\",\"mode\":\"adaptive\",\"commands\":[\"x\","
		 "\"x\"],"
		 "\"expected_exit\":0,\"marker\":\"m\"}",
		 "invalid exact command alternatives"},
		{"{\"case\":\"c1\",\"family\":\"f\",\"mode\":\"adaptive\",\"commands\":[\"x\"],"
		 "\"expected_exit\":true,\"marker\":\"m\"}",
		 "invalid exit or output marker"},
	};
	struct experiment_spec *spec = strategy_learning_parse_spec(
		"{\"case\": \"c1\", \"family\": \"f\", \"mode\": \"adaptive\", \"commands\": "
		"[\"./run.sh\", \"make test\"], \"expected_exit\": 0, \"marker\": \"PASS\"}",
		"/tmp");
	size_t i;

	SP_EXPECT_STR(experiment_spec_oracle(spec),
		      "d1cc756b3a00b1493495e27758ff49eb2b9c9a50d6e8cf6788775c53461ff42a");

	for (i = 0; i < SP_ARRAY_LEN(bad); i++) {
		SP_EXPECT(strategy_learning_parse_spec(bad[i][0], "/tmp") == NULL);
		SP_EXPECT_STR(sp_err_msg(), bad[i][1]);
		sp_err_clear();
	}
}

/**
 * @brief Checks a focused trial that hits the oracle, and its report.
 */

static void test_trial(void)
{
	struct experiment_spec *spec = strategy_learning_parse_spec(
		"{\"case\": \"c1\", \"family\": \"f\", \"mode\": \"adaptive\", \"commands\": "
		"[\"./run.sh\", \"make test\"], \"expected_exit\": 0, \"marker\": \"PASS\"}",
		"/tmp");
	struct trial *trial = trial_new(spec, "focused");
	sp_val *meta = spv_dict_of("causal_executed", spv_bool(true), "causal_at_root",
				   spv_bool(true), NULL);
	sp_val *finished, *ep;

	trial_observe(trial, record("read_file", NULL, 0, spv_dict(), "{}"), false, 0, 0);
	trial_observe(trial,
		      record("terminal", "./run.sh", 0, meta,
			     "{\"exit_code\": 0, \"output\": \"all PASS\", \"error\": null}"),
		      false, 0, 0);
	finished = trial_finish(trial, "completed", "completed");
	SP_EXPECT_STR(sp_json_dumps(finished),
		      "{\"case\": \"c1\", \"family\": \"f\", \"oracle\": "
		      "\"d1cc756b3a00b1493495e27758ff49eb2b9c9a50d6e8cf6788775c53461ff42a\", "
		      "\"mode\": \"adaptive\", \"recommendation\": \"focused\", \"strategy\": "
		      "\"focused\", \"hit_action\": 2, \"policy_version\": 2, \"passed\": true}");
	ep = spv_dict_of("counts", spv_dict_of("actions", spv_int(2), "mutations", spv_int(0),
					       "model_calls", spv_int(3), NULL),
			 "task_status", spv_str("completed"), "reason", spv_str("completed"),
			 "strategy_trial", finished, NULL);
	SP_EXPECT(strategy_learning_valid_trial(finished, ep));
	SP_EXPECT_STR(strategy_learning_report(spv_list_of(1, ep)),
		      "H8 observed trials (oracle pass is not a general task verdict):\n"
		      "c1 adaptive focused oracle=PASS hit=2 actions=2 model_calls=3 "
		      "advice=focused policy=v2");
}

/**
 * @brief Checks the comparisons and the recommendation drawn from them.
 */

static void test_recommendation(void)
{
	sp_val *eps = spv_list_of(
		8, episode("a", "focused", true, 3), episode("a", "exploratory", true, 5),
		episode("a", "exploratory", false, 9), episode("b", "focused", true, 4),
		episode("b", "exploratory", true, 4), episode("c", "focused", true, 2),
		episode("c", "focused", true, 5), episode("c", "exploratory", true, 7));
	struct experiment_spec *spec = strategy_learning_parse_spec(
		"{\"case\":\"z\",\"family\":\"f\",\"mode\":\"adaptive\",\"commands\":[\"x\"],"
		"\"expected_exit\":0,\"marker\":\"m\"}", "/tmp");
	struct sp_vec *found = strategy_learning_comparisons(eps, "f", NULL);
	const char *note;

	SP_EXPECT_INT(found->len, 2);
	SP_EXPECT_STR(SP_VEC_AT(struct strategy_learning_comparison, found, 1)->case_, "c");
	SP_EXPECT_STR(strategy_learning_recommendation(eps, spec, &note), "focused");
	SP_EXPECT(sp_startswith(note,
				"H8 learned strategy (pilot observations on other tasks, advisory "
				"only):\n- a: exploratory: 1/2 oracle passes, median 5 actions on "
				"passes; focused: 1/1 oracle passes, median 3 actions on passes.\n"
				"- c: exploratory: 1/1 oracle passes, median 7 actions on passes; "
				"focused: 2/2 oracle passes, median 3.5 actions on passes.\n"
				"Prefer a focused experiment."));
}

/**
 * @brief Checks the coach's review cadence and its probe recognition.
 */

static void test_coach(void)
{
	struct focused_coach *coach = focused_coach_new();
	sp_val *meta = spv_dict_of("causal_executed", spv_bool(true), NULL);

	SP_EXPECT(!focused_coach_observe(coach, record("read_file", NULL, 0, spv_dict(), "{}")));
	SP_EXPECT(!focused_coach_observe(coach, record("read_file", NULL, 0, spv_dict(), "{}")));
	SP_EXPECT(focused_coach_observe(coach, record("read_file", NULL, 0, spv_dict(), "{}")));
	SP_EXPECT_INT(coach->next_review, 6);
	SP_EXPECT(focused_coach_observe(coach, record("terminal", "cd x && sh ci/t.sh -q",
						       1, meta, "{}")));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_parse_spec);
	SP_RUN(test_trial);
	SP_RUN(test_recommendation);
	SP_RUN(test_coach);

	return sp_test_report();
}
