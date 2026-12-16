/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Checks of training_data: record parsing, redaction and answer lookup.
 */

#include <common/sp_test.h>
#include <client/training/training_data.h>
#include <client/tests/training_fixture.h>

/**
 * @brief A call parses from its dict form and refuses missing or unknown fields.
 */

static void test_tool_call(void)
{
	TrainingToolCall *call = TrainingToolCall::from_val(
		spv_dict_of("tool_call_id", spv_str("x"), "name", spv_str("n"),
			    "arguments", spv_dict_of("a", spv_int(1), NULL), NULL));

	SP_EXPECT(call != NULL);
	SP_EXPECT_STR(sp_json_dumps_ex(call->to_val(), SP_JSON_SORT_KEYS, -1),
		      "{\"action_id\": null, \"arguments\": {\"a\": 1}, \"model_content\": null, "
		      "\"name\": \"n\", \"provenance\": \"tool_output\", \"result_reference\": "
		      "null, \"status\": null, \"tool_call_id\": \"x\"}");
	SP_EXPECT(!TrainingToolCall::from_val(spv_dict_of("tool_call_id", spv_str("x"), NULL)));
	SP_EXPECT_STR(sp_err_msg(), "TrainingToolCall.__init__() missing 2 required positional "
		      "arguments: 'name' and 'arguments'");
	sp_err_clear();
	SP_EXPECT(!TrainingToolCall::from_val(
		spv_dict_of("tool_call_id", spv_str("x"), "name", spv_str("n"),
			    "arguments", spv_dict(), "bogus", spv_int(1), NULL)));
	SP_EXPECT_STR(sp_err_msg(),
		      "TrainingToolCall.__init__() got an unexpected keyword argument 'bogus'");
	sp_err_clear();
}

/**
 * @brief An unknown schema version is refused.
 */

static void test_episode_schema(void)
{
	SP_EXPECT(!TrainingEpisode::from_val(spv_dict_of("schema_version", spv_int(2), NULL)));
	SP_EXPECT(sp_err_is(&TrainingDataError));
	SP_EXPECT_STR(sp_err_msg(), "unsupported training schema: 2");
	sp_err_clear();
}

/**
 * @brief Configured secrets and known credential shapes are both redacted.
 */

static void test_redaction(void)
{
	Strv *secrets = Strv::of("hunter2-secret-value", "short", NULL);
	TrainingRedactionPolicy *policy = TrainingRedactionPolicy::create(secrets);
	sp_val *metadata = NULL;
	sp_val *cleaned = policy->redact(spv_dict_of("t", spv_str("pw hunter2-secret-value and Bearer "
						 "abcdefghijklmnop"),
				    "k", spv_str("sk-abcdefghijklmnopqrstuv"), NULL),
		&metadata);

	SP_EXPECT_STR(spv_as_str(spv_get(cleaned, "t")),
		      "pw [REDACTED:environment_secret] and Bearer abcdefghijklmnop");
	SP_EXPECT_STR(spv_as_str(spv_get(cleaned, "k")), "[REDACTED:api_key]");
	SP_EXPECT_STR(sp_json_dumps_ex(metadata, 0, -1),
		      "{\"policy_version\": 1, \"redaction_count\": 2, \"categories\": "
		      "[\"api_key\", \"environment_secret\"]}");
}

/**
 * @brief The answer of an episode is its last turn without tool calls.
 */

static void test_answer_turn(void)
{
	Vec *episodes = training_fixture_episodes();
	TrainingTurn *turn = training_data_answer_turn(static_cast<const TrainingEpisode*>(episodes->items[3]));

	SP_EXPECT(turn != NULL);
	SP_EXPECT_STR(turn->turn_id, "t-gamma-2ea566a10d0fd2ac-2");
	SP_EXPECT_STR(turn->assistant_output, "It is recursive descent.");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_tool_call);
	SP_RUN(test_episode_schema);
	SP_RUN(test_redaction);
	SP_RUN(test_answer_turn);

	return sp_test_report();
}
