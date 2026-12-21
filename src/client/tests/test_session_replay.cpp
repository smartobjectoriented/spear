/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
 * @brief A backend that answers canned turns, the model a recording is made from.
 */

class FakeBackend : public ModelBackend {
public:
	/**
	 * @brief Names the backend.
	 *
	 * @return "fake".
	 */

	const char *kind() const override
	{
		return "fake";
	}

	ModelTurn *complete(const char *system, const Vec *conversation, const Vec *tools,
			    bool use_tools, model_backend_token_fn on_token,
			    void *on_token_ctx) override;
	RawTurn *complete_messages(const sp_val *messages, const sp_val *tools, int64_t max_tokens,
				   model_backend_token_fn on_token, void *on_token_ctx,
				   model_backend_stop_fn stop, void *stop_ctx) override;
	sp_val *attr(const char *name) override;
};

/**
 * @brief A backend without turns or attributes.
 */

class BareBackend : public ModelBackend {
public:
	/**
	 * @brief Names the backend.
	 *
	 * @return "bare".
	 */

	const char *kind() const override
	{
		return "bare";
	}

	/**
	 * @brief Never called.
	 *
	 * @return NULL.
	 */

	ModelTurn *complete(const char *system, const Vec *conversation, const Vec *tools,
			    bool use_tools, model_backend_token_fn on_token,
			    void *on_token_ctx) override
	{
		return NULL;
	}
};

/**
 * @brief The fake backend's canonical turn.
 *
 * @return One turn with one tool call.
 */

ModelTurn *FakeBackend::complete(const char *system, const Vec *conversation, const Vec *tools,
				 bool use_tools, model_backend_token_fn on_token, void *on_token_ctx)
{
	Vec *calls = Vec::create();

	calls->push(ModelToolCall::create("c1", "read", spv_dict_of("p", spv_int(1), NULL)));

	return ModelTurn::create("h\xc3\xa9", calls, STOP_REASON_TOOL_USE,
			      spv_dict_of("in", spv_int(3), NULL), NULL);
}

/**
 * @brief The fake backend's raw turn.
 *
 * @return One raw turn with one call.
 */

RawTurn *FakeBackend::complete_messages(const sp_val *messages, const sp_val *tools,
				       int64_t max_tokens, model_backend_token_fn on_token,
				       void *on_token_ctx, model_backend_stop_fn stop,
				       void *stop_ctx)
{
	sp_val *call = spv_dict_of("id", spv_str("c2"), "name", spv_str("x"),
				   "arguments", spv_str("{}"), NULL);

	return RawTurn::create("raw", spv_list_of(1, call), "stop", "",
			    spv_dict_of("o", spv_int(1), NULL), NULL, NULL);
}

/**
 * @brief The fake backend's attributes: its model and its conditions.
 *
 * @param name  The attribute.
 * @return The value, or NULL.
 */

sp_val *FakeBackend::attr(const char *name)
{
	if (sp_streq(name, "model"))
		return spv_str("m-\xc3\xa9");

	if (sp_streq(name, "context_window"))
		return spv_int(8192);

	if (sp_streq(name, "response_cap") || sp_streq(name, "max_tokens"))
		return spv_int(1024);

	if (sp_streq(name, "thinking"))
		return spv_ptr(ThinkingPolicy::create("bounded", spv_int(512)), "thinking_policy");

	return NULL;
}

static FakeBackend fake;

/**
 * @brief Records a session, compares the file, and replays it.
 */

static void test_record_and_replay(void)
{
	char *dir = sp_fs_mkdtemp("spearka-test-replay-", NULL, NULL);
	char *path = sp_path_join(dir, "sub", "rec.jsonl", NULL);
	ToolRecord item = { .call_id = "c1", .name = "read", .result = "data", .ok = true };
	ToolRecord bad = item;
	RecordingBackend *recording;
	ReplayBackend *replay;
	ResultComparison *comparison;
	sp_val *evidence;

	SP_EXPECT_STR(session_replay_result_content("hello", "k1"),
		      "958a91d085768abe7198288c5e5b2e19398498ed33e20d8353ec2cf5cbd33729");
	SP_EXPECT(session_replay_result_content("x", NULL) == NULL);

	recording = RecordingBackend::create(&fake, path);
	SP_EXPECT(recording != NULL);
	SP_EXPECT(recording->complete("s", NULL, NULL, true, NULL, NULL));
	SP_EXPECT(recording->complete_messages(NULL, NULL, 10, NULL, NULL,
						  NULL, NULL));
	RecordingBackend::record_tool_result(recording, &item);
	SP_EXPECT_STR(sp_fs_read_text(path), reference_recording);
	SP_EXPECT(RecordingBackend::cast(recording) == recording);
	SP_EXPECT(ReplayBackend::cast(recording) == NULL);

	replay = ReplayBackend::create(path, NULL);
	SP_EXPECT(replay != NULL);
	SP_EXPECT_STR(sp_json_dumps(replay->conditions),
		      "{\"context_window\": 8192, \"response_cap\": 1024, \"thinking_profile\": "
		      "\"bounded\", \"thinking_budget\": 512}");
	SP_EXPECT_STR(replay->thinking_label(),
		      "bounded, 512 reasoning tokens per model call");
	SP_EXPECT_STR(spv_as_str(ModelBackend::get_attr(replay, "model")), "m-\xc3\xa9");
	SP_EXPECT_STR(replay->complete("", NULL, NULL, true, NULL, NULL)->text,
		      "h\xc3\xa9");
	SP_EXPECT_STR(replay->complete("", NULL, NULL, true, NULL, NULL)->text,
		      SESSION_REPLAY_EXHAUSTED_TEXT);
	SP_EXPECT_STR(replay->complete_messages(NULL, NULL, 1, NULL, NULL, NULL,
						       NULL)->text, "raw");
	SP_EXPECT(replay->comparison->check(&item) == NULL);
	SP_EXPECT_STR(sp_json_dumps(replay->result_report()),
		      "{\"checked\": 1, \"expected\": 1, \"divergences\": [], \"first_divergence\": "
		      "null, \"content_checked\": 1, \"content_unavailable\": null, "
		      "\"agreement\": true}");

	bad.call_id = "c9";
	comparison = ResultComparison::create(replay->expected_results, "k1");
	evidence = comparison->check(&bad);
	SP_EXPECT_STR(spv_get_str(evidence, "detail"), "call id 'c1' was recorded, 'c9' arrived");
	bad.call_id = "c1";
	bad.ok = false;
	bad.exit_code = spv_int(2);
	comparison = ResultComparison::create(replay->expected_results, "k1");
	SP_EXPECT_STR(sp_json_dumps(comparison->check(&bad)),
		      "{\"category\": \"verdict\", \"position\": 0, \"call_id\": \"c1\", \"name\": "
		      "\"read\", \"detail\": \"ok differs: recorded True, observed False\", "
		      "\"expected\": {\"ok\": true, \"refused\": false, \"exit_code\": null}, "
		      "\"observed\": {\"ok\": false, \"refused\": false, \"exit_code\": 2}}");
	bad = item;
	bad.result = "other";
	comparison = ResultComparison::create(replay->expected_results, "k1");
	SP_EXPECT_STR(spv_get_str(comparison->check(&bad), "category"),
		      "content");
	comparison = ResultComparison::create(replay->expected_results, NULL);
	SP_EXPECT_STR(spv_get_str(comparison->check(&item), "category"),
		      "content_unavailable");
	SP_EXPECT(!spv_truthy(spv_get(comparison->report(), "agreement")));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Restated conditions: refusals and a valid set.
 */

static void test_conditions_from_env(void)
{
	static const char *const refused[][2] = {
		{ "{\"context_window\": 10}",
		  "SPEARKA_REPLAY_CONDITIONS is missing response_cap, thinking_profile; no value is "
		  "implied" },
		{ "[1]", "SPEARKA_REPLAY_CONDITIONS must be a JSON object" },
		{ "{\"x\":1,\"a\":2}", "SPEARKA_REPLAY_CONDITIONS states unknown field(s) 'a', 'x'" },
		{ "{\"context_window\":10,\"response_cap\":5,\"thinking_profile\":\"off\","
		  "\"thinking_budget\":3}",
		  "thinking_budget is set but thinking_profile is 'off': a budget applies only to "
		  "the bounded profile" },
		{ "nope", "SPEARKA_REPLAY_CONDITIONS must be a JSON object stating context_window, "
		  "response_cap, thinking_profile, thinking_budget" },
		{ "{\"context_window\":true,\"response_cap\":5,\"thinking_profile\":\"off\","
		  "\"thinking_budget\":null}",
		  "context_window=True: the context window must be a positive number of tokens" },
	};
	Map *env = Map::create();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(refused); i++) {
		env->set(SESSION_REPLAY_REPLAY_CONDITIONS_ENV, (char *)refused[i][0]);
		SP_EXPECT(session_replay_conditions_from_env(env) == NULL);
		SP_EXPECT(sp_err_is(&ReplayConditionsError));
		SP_EXPECT_STR(sp_err_msg(), refused[i][1]);
		sp_err_clear();
	}

	env->set(SESSION_REPLAY_REPLAY_CONDITIONS_ENV,
		   (void*)("{\"context_window\":10,\"response_cap\":5,\"thinking_profile\":\" Bounded \","
		   "\"thinking_budget\":64.0}"));
	SP_EXPECT_STR(sp_json_dumps(session_replay_conditions_from_env(env)),
		      "{\"context_window\": 10, \"response_cap\": 5, \"thinking_profile\": "
		      "\"bounded\", \"thinking_budget\": 64}");
}

/**
 * @brief The window SPEARKA_CTX states completes a header when the backend has none.
 *
 * The original passed the variable's text to a check that only counts
 * numbers, so the environment was never asked.
 */

static void test_env_window(void)
{
	char *dir = sp_fs_mkdtemp("spearka-test-replay-", NULL, NULL);
	char *path = sp_path_join(dir, "rec.jsonl", NULL);
	BareBackend bare;
	ReplayBackend *replay;

	sp_env_set("SPEARKA_CTX", " 4096 ");
	sp_env_set("SPEARKA_THINKING", "off");
	SP_EXPECT(RecordingBackend::create(&bare, path) != NULL);
	sp_env_unset("SPEARKA_CTX");
	replay = ReplayBackend::create(path, NULL);
	SP_EXPECT(replay != NULL);
	SP_EXPECT_INT(spv_as_int(replay->context_window(), 0), 4096);
	SP_EXPECT_STR(spv_get_str(replay->conditions, "thinking_profile"), "off");
	SP_EXPECT_INT(spv_get_int(replay->conditions, "response_cap", 0), 16384);
	SP_EXPECT(replay->apply_runtime_conditions());
	SP_EXPECT_INT(ctx_limit, 4096);
	SP_EXPECT_STR(sp_env_get("SPEARKA_CTX", NULL), "4096");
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
	sp_env_unset("SPEARKA_CTX");
	SP_RUN(test_record_and_replay);
	SP_RUN(test_conditions_from_env);
	SP_RUN(test_env_window);

	return sp_test_report();
}
