/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of session recording and replay. The recording a fake backend
 * leaves must be the one the reference implementation writes, line for line,
 * and the replay must give back its turns, conditions and verdicts.
 */

#include <client/agent/host.h>
#include <client/models/model_backend.h>
#include <client/models/thinking.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/session_replay.h>

static int64_t ctx_limit;

/**
 * @brief Test double of the core's reply cap, which the agent slice owns.
 *
 * @return The default cap.
 */

int64_t agent_core_turn_response_max_tokens(void)
{
	return 16384;
}

/**
 * @brief Test double of the CLI's planning window setter: keeps the value.
 *
 * @param limit  The window.
 */

void model_io_set_ctx_limit(int64_t limit)
{
	ctx_limit = limit;
}

/**
 * @brief Test double of the CLI's window source setter.
 *
 * @param source  Ignored.
 */

void model_io_set_ctx_source(const char *source)
{
}

static const char *const reference_recording =
	"{\"kind\": \"header\", \"model\": \"m-\\u00e9\", \"context_window\": 8192, "
	"\"response_cap\": 1024, \"thinking_profile\": \"bounded\", \"thinking_budget\": 512}\n"
	"{\"text\": \"h\xc3\xa9\", \"tool_calls\": [{\"id\": \"c1\", \"name\": \"read\", "
	"\"arguments\": {\"p\": 1}}], \"stop_reason\": \"tool_use\", \"usage\": {\"in\": 3}, "
	"\"error\": null}\n"
	"{\"kind\": \"raw_turn\", \"text\": \"raw\", \"calls\": [{\"id\": \"c2\", \"name\": \"x\", "
	"\"arguments\": \"{}\"}], \"finish_reason\": \"stop\", \"usage\": {\"o\": 1}, "
	"\"metrics\": null}\n"
	"{\"kind\": \"tool_result\", \"call_id\": \"c1\", \"name\": \"read\", \"ok\": true, "
	"\"refused\": false, \"exit_code\": null, \"content_ref\": "
	"\"cb9294e90987aec8ccb3a2bc0df25f2f82a83060ac73c38c5c6b6b0ed289ae82\"}\n";

/**
 * @brief The fake backend's canonical turn.
 *
 * @return One turn with one tool call.
 */

static struct model_turn *fake_complete(void *self, const char *system,
					const struct sp_vec *conversation,
					const struct sp_vec *tools, bool use_tools,
					model_backend_token_fn on_token, void *on_token_ctx)
{
	struct sp_vec *calls = sp_vec_new();

	sp_vec_push(calls, model_tool_call_new("c1", "read", spv_dict_of("p", spv_int(1), NULL)));

	return model_turn_new("h\xc3\xa9", calls, STOP_REASON_TOOL_USE,
			      spv_dict_of("in", spv_int(3), NULL), NULL);
}

/**
 * @brief The fake backend's raw turn.
 *
 * @return One raw turn with one call.
 */

static struct raw_turn *fake_complete_messages(void *self, const sp_val *messages,
					       const sp_val *tools, int64_t max_tokens,
					       model_backend_token_fn on_token, void *on_token_ctx,
					       model_backend_stop_fn stop, void *stop_ctx)
{
	sp_val *call = spv_dict_of("id", spv_str("c2"), "name", spv_str("x"),
				   "arguments", spv_str("{}"), NULL);

	return raw_turn_new("raw", spv_list_of(1, call), "stop", "",
			    spv_dict_of("o", spv_int(1), NULL), NULL, NULL);
}

/**
 * @brief The fake backend's attributes: its model and its conditions.
 *
 * @param self  Unused.
 * @param name  The attribute.
 * @return The value, or NULL.
 */

static sp_val *fake_attr(void *self, const char *name)
{
	if (sp_streq(name, "model"))
		return spv_str("m-\xc3\xa9");

	if (sp_streq(name, "context_window"))
		return spv_int(8192);

	if (sp_streq(name, "response_cap") || sp_streq(name, "max_tokens"))
		return spv_int(1024);

	if (sp_streq(name, "thinking"))
		return spv_ptr(thinking_policy_new("bounded", spv_int(512)), "thinking_policy");

	return NULL;
}

static struct model_backend fake = {
	.kind = "fake", .complete = fake_complete,
	.complete_messages = fake_complete_messages, .attr = fake_attr,
};

/**
 * @brief Records a session, compares the file, and replays it.
 */

static void test_record_and_replay(void)
{
	char *dir = sp_fs_mkdtemp("spear-test-replay-", NULL, NULL);
	char *path = sp_path_join(dir, "sub", "rec.jsonl", NULL);
	struct tool_record item = { .call_id = "c1", .name = "read", .result = "data", .ok = true };
	struct tool_record bad = item;
	struct recording_backend *recording;
	struct replay_backend *replay;
	struct result_comparison *comparison;
	sp_val *evidence;

	SP_EXPECT_STR(session_replay_result_content("hello", "k1"),
		      "958a91d085768abe7198288c5e5b2e19398498ed33e20d8353ec2cf5cbd33729");
	SP_EXPECT(session_replay_result_content("x", NULL) == NULL);

	recording = recording_backend_new(&fake, path);
	SP_EXPECT(recording != NULL);
	SP_EXPECT(model_backend_complete(recording->backend, "s", NULL, NULL, true, NULL, NULL));
	SP_EXPECT(model_backend_complete_messages(recording->backend, NULL, NULL, 10, NULL, NULL,
						  NULL, NULL));
	recording_backend_record_tool_result(recording, &item);
	SP_EXPECT_STR(sp_fs_read_text(path), reference_recording);
	SP_EXPECT(recording_backend_cast(recording->backend) == recording);
	SP_EXPECT(replay_backend_cast(recording->backend) == NULL);

	replay = replay_backend_new(path, NULL);
	SP_EXPECT(replay != NULL);
	SP_EXPECT_STR(sp_json_dumps(replay->conditions),
		      "{\"context_window\": 8192, \"response_cap\": 1024, \"thinking_profile\": "
		      "\"bounded\", \"thinking_budget\": 512}");
	SP_EXPECT_STR(replay_backend_thinking_label(replay),
		      "bounded, 512 reasoning tokens per model call");
	SP_EXPECT_STR(spv_as_str(model_backend_attr(replay->backend, "model")), "m-\xc3\xa9");
	SP_EXPECT_STR(replay_backend_complete(replay, "", NULL, NULL, true, NULL, NULL)->text,
		      "h\xc3\xa9");
	SP_EXPECT_STR(replay_backend_complete(replay, "", NULL, NULL, true, NULL, NULL)->text,
		      SESSION_REPLAY_EXHAUSTED_TEXT);
	SP_EXPECT_STR(replay_backend_complete_messages(replay, NULL, NULL, 1, NULL, NULL, NULL,
						       NULL)->text, "raw");
	SP_EXPECT(result_comparison_check(replay->comparison, &item) == NULL);
	SP_EXPECT_STR(sp_json_dumps(replay_backend_result_report(replay)),
		      "{\"checked\": 1, \"expected\": 1, \"divergences\": [], \"first_divergence\": "
		      "null, \"content_checked\": 1, \"content_unavailable\": null, "
		      "\"agreement\": true}");

	bad.call_id = "c9";
	comparison = result_comparison_new(replay->expected_results, "k1");
	evidence = result_comparison_check(comparison, &bad);
	SP_EXPECT_STR(spv_get_str(evidence, "detail"), "call id 'c1' was recorded, 'c9' arrived");
	bad.call_id = "c1";
	bad.ok = false;
	bad.exit_code = spv_int(2);
	comparison = result_comparison_new(replay->expected_results, "k1");
	SP_EXPECT_STR(sp_json_dumps(result_comparison_check(comparison, &bad)),
		      "{\"category\": \"verdict\", \"position\": 0, \"call_id\": \"c1\", \"name\": "
		      "\"read\", \"detail\": \"ok differs: recorded True, observed False\", "
		      "\"expected\": {\"ok\": true, \"refused\": false, \"exit_code\": null}, "
		      "\"observed\": {\"ok\": false, \"refused\": false, \"exit_code\": 2}}");
	bad = item;
	bad.result = "other";
	comparison = result_comparison_new(replay->expected_results, "k1");
	SP_EXPECT_STR(spv_get_str(result_comparison_check(comparison, &bad), "category"),
		      "content");
	comparison = result_comparison_new(replay->expected_results, NULL);
	SP_EXPECT_STR(spv_get_str(result_comparison_check(comparison, &item), "category"),
		      "content_unavailable");
	SP_EXPECT(!spv_truthy(spv_get(result_comparison_report(comparison), "agreement")));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Restated conditions: refusals and a valid set.
 */

static void test_conditions_from_env(void)
{
	static const char *const refused[][2] = {
		{ "{\"context_window\": 10}",
		  "SPEAR_REPLAY_CONDITIONS is missing response_cap, thinking_profile; no value is "
		  "implied" },
		{ "[1]", "SPEAR_REPLAY_CONDITIONS must be a JSON object" },
		{ "{\"x\":1,\"a\":2}", "SPEAR_REPLAY_CONDITIONS states unknown field(s) 'a', 'x'" },
		{ "{\"context_window\":10,\"response_cap\":5,\"thinking_profile\":\"off\","
		  "\"thinking_budget\":3}",
		  "thinking_budget is set but thinking_profile is 'off': a budget applies only to "
		  "the bounded profile" },
		{ "nope", "SPEAR_REPLAY_CONDITIONS must be a JSON object stating context_window, "
		  "response_cap, thinking_profile, thinking_budget" },
		{ "{\"context_window\":true,\"response_cap\":5,\"thinking_profile\":\"off\","
		  "\"thinking_budget\":null}",
		  "context_window=True: the context window must be a positive number of tokens" },
	};
	struct sp_map *env = sp_map_new();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(refused); i++) {
		sp_map_set(env, SESSION_REPLAY_REPLAY_CONDITIONS_ENV, (char *)refused[i][0]);
		SP_EXPECT(session_replay_conditions_from_env(env) == NULL);
		SP_EXPECT(sp_err_is(&ReplayConditionsError));
		SP_EXPECT_STR(sp_err_msg(), refused[i][1]);
		sp_err_clear();
	}

	sp_map_set(env, SESSION_REPLAY_REPLAY_CONDITIONS_ENV,
		   (void*)("{\"context_window\":10,\"response_cap\":5,\"thinking_profile\":\" Bounded \","
		   "\"thinking_budget\":64.0}"));
	SP_EXPECT_STR(sp_json_dumps(session_replay_conditions_from_env(env)),
		      "{\"context_window\": 10, \"response_cap\": 5, \"thinking_profile\": "
		      "\"bounded\", \"thinking_budget\": 64}");
}

/**
 * @brief The window SPEAR_CTX states completes a header when the backend has none.
 *
 * The original passed the variable's text to a check that only counts
 * numbers, so the environment was never asked.
 */

static void test_env_window(void)
{
	char *dir = sp_fs_mkdtemp("spear-test-replay-", NULL, NULL);
	char *path = sp_path_join(dir, "rec.jsonl", NULL);
	struct model_backend bare = { .kind = "bare", .attr = NULL };
	struct replay_backend *replay;

	sp_env_set("SPEAR_CTX", " 4096 ");
	sp_env_set("SPEAR_THINKING", "off");
	SP_EXPECT(recording_backend_new(&bare, path) != NULL);
	sp_env_unset("SPEAR_CTX");
	replay = replay_backend_new(path, NULL);
	SP_EXPECT(replay != NULL);
	SP_EXPECT_INT(spv_as_int(replay_backend_context_window(replay), 0), 4096);
	SP_EXPECT_STR(spv_get_str(replay->conditions, "thinking_profile"), "off");
	SP_EXPECT_INT(spv_get_int(replay->conditions, "response_cap", 0), 16384);
	SP_EXPECT(replay_backend_apply_runtime_conditions(replay));
	SP_EXPECT_INT(ctx_limit, 4096);
	SP_EXPECT_STR(sp_env_get("SPEAR_CTX", NULL), "4096");
	sp_err_clear();
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	sp_env_set(SESSION_REPLAY_RESULT_KEY_ENV, "k1");
	sp_env_unset("SPEAR_CTX");
	SP_RUN(test_record_and_replay);
	SP_RUN(test_conditions_from_env);
	SP_RUN(test_env_window);

	return sp_test_report();
}
