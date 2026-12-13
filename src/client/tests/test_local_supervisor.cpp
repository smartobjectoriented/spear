/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Tests of the local supervisor: plan validation, the deterministic checks,
 * and one whole item driven through a fake bridge.
 *
 * The bridge client and the terminal reasons belong to other blocks; this
 * program carries small stand-ins for them so that it links on its own.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/agent/integration/agent_context.h>
#include <client/bridge/bridge_watch.h>
#include <client/supervisor/local_supervisor.h>
#include <client/supervisor/local_supervisor_store.h>

SP_EXC_DEFINE(WatchError, Exception);
SP_EXC_DEFINE(BridgeUnreachable, WatchError);

/**
 * @brief Stand-in: the wire value of a terminal reason.
 *
 * @param reason  The reason.
 * @return Its value.
 */

const char *runtime_terminal_reason_str(enum runtime_terminal_reason reason)
{
	static const char *const values[] = {
		"completed", "refusal", "model_failure", "invalid_turn", "round_budget_exhausted",
		"tool_budget_exhausted", "interrupted", "runtime_failure", "stalled",
		"budget_exhausted",
	};

	return values[reason];
}

/**
 * @brief Stand-in: a client with no exchange of its own.
 *
 * @param url    Recorded.
 * @param token  Recorded.
 * @return The client.
 */

struct client *client_new(const char *url, const char *token)
{
	struct client *self = SP_NEW(struct client);

	self->url = url;
	self->token = token;

	return self;
}

/**
 * @brief Stand-in: goes through the client's replacement.
 *
 * @param self       The client.
 * @param name       The tool.
 * @param arguments  Its arguments.
 * @return The replacement's answer.
 */

sp_val *client_call(struct client *self, const char *name, const sp_val *arguments)
{
	return self->call(self->call_ctx, name, arguments);
}

/**
 * @brief Stand-in: there is no real bridge here.
 *
 * @param self       The client.
 * @param name       The tool.
 * @param arguments  Its arguments.
 * @return NULL with BridgeUnreachable.
 */

sp_val *client_call_base(struct client *self, const char *name, const sp_val *arguments)
{
	return static_cast<sp_val*>(sp_raise(&BridgeUnreachable, "no bridge in this test"));
}

/**
 * @brief Stand-in: the default bridge URL.
 *
 * @return A loopback URL.
 */

const char *bridge_watch_default_url(void)
{
	return "http://127.0.0.1:8765/mcp";
}

/**
 * @brief Stand-in: a fixed token.
 *
 * @param state_dir  Ignored.
 * @return "token".
 */

char *bridge_watch_load_token(const char *state_dir)
{
	return sp_strdup("token");
}

/**
 * @brief The fake worker session behind the fake bridge.
 */

struct fake {
	int64_t sent;
	int64_t turns;
	const char *console;
	struct sp_strv *audits;
	struct sp_strv *calls; /**< Names of the tools called, in order. */
};

/**
 * @brief Serves one page of a JSON record from a cursor.
 *
 * @param text    The whole record.
 * @param cursor  Where the page starts.
 * @return The page dict.
 */

static sp_val *page_of(const char *text, int64_t cursor)
{
	return spv_dict_of("json", spv_str(sp_cpslice(text, cursor, INT64_MAX)),
			   "cursor", spv_int((int64_t)sp_cplen(text)), "more", spv_bool(false),
			   "total_chars", spv_int((int64_t)sp_cplen(text)), NULL);
}

/**
 * @brief Answers one bridge tool as the fake session would.
 *
 * @param ctx        The struct fake.
 * @param name       The tool.
 * @param arguments  Its arguments.
 * @return The answer.
 */

static sp_val *fake_call(void *ctx, const char *name, const sp_val *arguments)
{
	struct fake *fake = static_cast<struct fake*>(ctx);
	const char *audit = spv_get_str(arguments, "audit_session");
	int64_t cursor = spv_get_int(arguments, "cursor", 0);

	sp_strv_push(fake->calls, name);

	if (sp_streq(name, "list_sessions")) {
		sp_val *audits = spv_list();

		for (size_t i = 0; i < fake->audits->len; i++)
			spv_append(audits, spv_dict_of("audit_session",
						       spv_str(fake->audits->items[i]), NULL));

		return spv_dict_of(
			"bridge_sessions", spv_list_of(1, spv_dict_of(
				"session", spv_str("w1"), "state", spv_str("idle"),
				"started", spv_str("t0"), "cwd", spv_str("/w"), "group", spv_str(""),
				"console_chars", spv_int(6), "messages_sent", spv_int(fake->sent),
				"turns_seen", spv_int(fake->turns),
				"last_outcome", spv_dict_of("turn", spv_int(fake->turns),
							    "outcome", spv_str("idle"), NULL),
				"last_terminal_reason", spv_str("completed"), NULL)),
			"audit_sessions", audits, NULL);
	}

	if (sp_streq(name, "send")) {
		fake->sent++;
		fake->turns++;
		fake->console = sp_cat(fake->console, "ran ok\n", NULL);
		sp_strv_push(fake->audits, "a2");

		return spv_dict_of("state", spv_str("running"), NULL);
	}

	if (sp_streq(name, "wait"))
		return spv_dict_of("state", spv_str("idle"), NULL);

	if (sp_streq(name, "read_output"))
		return spv_dict_of("output", spv_str(sp_cpslice(fake->console, cursor, INT64_MAX)),
				   "cursor", spv_int((int64_t)sp_cplen(fake->console)),
				   "more", spv_bool(false), NULL);

	if (sp_streq(name, "transcript"))
		return page_of(sp_fmt("[{\"audit_session\": \"%s\", \"task_id\": \"T1\", "
				      "\"conversation\": [{\"role\": \"user\", \"content\": "
				      "\"fix it\"}, {\"role\": \"assistant\", \"content\": "
				      "[{\"type\": \"text\", \"text\": \"done\"}]}]}]", audit), cursor);

	return page_of(sp_fmt("[{\"audit_session\": \"%s\", \"task_id\": \"T1\", \"calls\": "
			      "[{\"index\": 0, \"tool\": \"bash\", \"status\": \"ok\", "
			      "\"result\": \"fine\"}]}]", audit), cursor);
}

/**
 * @brief A clock fixed at 1000 seconds.
 *
 * @param ctx  Unused.
 * @return 1000.
 */

static double fixed_clock(void *ctx)
{
	return 1000.0;
}

/**
 * @brief A wait that returns at once.
 *
 * @param ctx      Unused.
 * @param seconds  Ignored.
 * @return 0.
 */

static int no_sleep(void *ctx, double seconds)
{
	return 0;
}

/**
 * @brief Canonical requests strip a well-formed budget prefix and nothing else.
 */

static void test_canonical_request(void)
{
	SP_EXPECT_STR(local_supervisor_canonical_request("/budget 5 fix it"), "fix it");
	SP_EXPECT_STR(local_supervisor_canonical_request("/budget 0 x y"), "/budget 0 x y");
	SP_EXPECT_STR(local_supervisor_canonical_request("  /budget 3   a b  "), "a b");
	SP_EXPECT_STR(local_supervisor_canonical_request("/budget 3"), "/budget 3");
	SP_EXPECT_STR(local_supervisor_canonical_request("plain"), "plain");

	/* A digit that is no decimal number leaves the text untouched, never a crash. */

	SP_EXPECT_STR(local_supervisor_canonical_request("/budget \xc2\xb2 a b"),
		      "/budget \xc2\xb2 a b");
	SP_EXPECT(!sp_err());
}

/**
 * @brief Plans the supervisor cannot run exactly are refused with the reference wording.
 */

static void test_validate_plan(void)
{
	static const char *const cases[][2] = {
		{ "[]", "the plan must be a JSON object" },
		{ "{\"session\": \"bad id\"}",
		  "'session' must name the worker session (letters, digits, . _ -)" },
		{ "{\"session\": \"w1\", \"group\": \" \"}",
		  "'group' must be a non-empty string or absent" },
		{ "{\"session\": \"w1\", \"items\": []}", "'items' must be a non-empty ordered list" },
		{ "{\"session\": \"w1\", \"items\": [{\"message\": \"m\", \"accepts\": "
		  "{\"kind\": \"nope\"}}]}", "item 1: unknown acceptance predicate kind 'nope'" },
		{ "{\"session\": \"w1\", \"items\": [{\"message\": \"m\", \"max_tool_calls\": true, "
		  "\"accepts\": {\"kind\": \"manual\"}}]}",
		  "item 1: 'max_tool_calls' must be a positive integer" },
		{ "{\"session\": \"w1\", \"items\": [{\"message\": \"m\", \"accepts\": "
		  "{\"kind\": \"manual\"}, \"requires\": {}}]}",
		  "item 1: 'requires' needs 'call_index' or 'tool': it must name the call it requires" },
		{ "{\"session\": \"w1\", \"items\": [{\"message\": \"m\", \"accepts\": "
		  "{\"kind\": \"manual\"}, \"max_attempts\": 4}]}",
		  "item 1: 'max_attempts' must be an integer of at most 3" },
		{ "{\"session\": \"w1\", \"items\": [{\"message\": \"m\", \"accepts\": "
		  "{\"kind\": \"contains\"}}]}", "item 1: 'contains' needs 'text'" },
	};

	for (size_t i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(!local_supervisor_validate_plan(sp_json_loads(cases[i][0])));
		SP_EXPECT(sp_err_is(&PlanError));
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}

	SP_EXPECT_STR(local_supervisor_plan_fingerprint(sp_json_loads(
			      "{\"session\": \"w1\", \"items\": [{\"message\": \"h\\u00e9\", "
			      "\"accepts\": {\"kind\": \"manual\"}, \"x\": 1.5}]}")),
		      "f128489b53c565ff94de9df62d2418d65d2ba0da10cac5780a0d3688c98979ae");
}

/**
 * @brief Required tests pass only on a recorded zero exit; statuses render as expected.
 */

static void test_checks(void)
{
	static const char *const required[][2] = {
		{ "{\"call_index\": 0}", "pass" }, { "{\"call_index\": 1}", "fail" },
		{ "{\"call_index\": 2}", "pass" }, { "{\"call_index\": 3}", "fail" },
		{ "{\"call_index\": 4}", "fail" }, { "{\"tool\": \"terminal\"}", "pass" },
		{ "{\"call_index\": 9}", "fail" },
	};
	sp_val *calls = sp_json_loads(
		"[{\"index\": 0, \"tool\": \"bash\", \"status\": \"ok\", \"result\": \"done\"},"
		" {\"index\": 1, \"tool\": \"bash\", \"status\": \"ok\", \"result\": \"out\\n(exit 2)\"},"
		" {\"index\": 2, \"tool\": \"terminal\", \"status\": \"ok\", \"result\": \"out\\n(exit 0)\\n\"},"
		" {\"index\": 3, \"tool\": \"read\", \"status\": \"ok\", \"result\": \"x\"},"
		" {\"index\": 4, \"tool\": \"bash\", \"status\": \"ok\", \"result\": \"out\\n(exit 12\"}]");
	sp_val *verdict;

	for (size_t i = 0; i < SP_ARRAY_LEN(required); i++)
		SP_EXPECT_STR(local_supervisor_recorded_exit_evidence(
				      calls, sp_json_loads(required[i][0])), required[i][1]);

	SP_EXPECT_STR(local_supervisor_render_status(sp_json_loads(
			      "{\"controller\": \"blocked\", \"plan_fingerprint\": \"abc\", "
			      "\"session\": \"w1\", \"stop_reason\": \"x\", \"items\": [{\"id\": "
			      "\"item-0001\", \"state\": \"passed\", \"turn\": null, "
			      "\"expected_turn\": 4}]}")),
		      "controller  blocked (x)\nplan        abc\nsession     w1\n"
		      "  item-0001  passed  expected turn 4");

	verdict = local_supervisor_judge(sp_json_loads("{\"kind\": \"not_contains\", \"text\": \"x\"}"),
					 sp_json_loads("{\"console\": \"abc\", \"complete\": false}"));
	SP_EXPECT(!verdict && sp_err_is(&IncompleteEvidence));
	sp_err_clear();
	verdict = local_supervisor_judge(sp_json_loads("{\"kind\": \"tool_calls_at_least\", "
						       "\"count\": 2, \"tool\": \"bash\"}"),
					 spv_dict_of("tool_calls", calls, "complete", spv_bool(true),
						     "audit_found", spv_bool(true), NULL));
	SP_EXPECT(spv_truthy(verdict));
	SP_EXPECT(!local_supervisor_judge(sp_json_loads("{\"kind\": \"manual\"}"), spv_dict()) &&
		  !sp_err());
}

/**
 * @brief One item goes from ready to passed through the fake bridge, as the reference does.
 */

static void test_whole_item(void)
{
	struct supervisor_new_opts opts = SUPERVISOR_NEW_OPTS_DEFAULTS;
	struct supervisor_run_opts run = { .max_steps = spv_int(10) };
	struct fake fake = { .sent = 3, .turns = 7, .console = "hello\n" };
	struct client *client = client_new("http://x", "t");
	char *dir = sp_fs_mkdtemp("test_state.", NULL, NULL);
	struct supervisor *supervisor;
	struct journal *journal;
	sp_val *plan, *state;

	fake.audits = sp_strv_of("a1", NULL);
	fake.calls = sp_strv_new();
	client->call = fake_call;
	client->call_ctx = &fake;
	journal = journal_new(dir, fixed_clock, NULL);
	plan = local_supervisor_validate_plan(sp_json_loads(
		"{\"session\": \"w1\", \"items\": [{\"message\": \"fix it\", \"max_tool_calls\": 5, "
		"\"accepts\": {\"kind\": \"contains\", \"text\": \"ran ok\"}}]}"));
	opts.clock = fixed_clock;
	opts.sleep = no_sleep;
	supervisor = supervisor_new(client, journal, plan, &opts);
	SP_EXPECT(supervisor != NULL);
	SP_EXPECT_STR(supervisor_run(supervisor, &run), "done");

	state = sp_json_loads(sp_fs_read_text(sp_path_div(dir, "state.json", NULL)));
	spv_del(spv_get(spv_at(spv_get(state, "items"), 0), "baseline"), "captured_at");
	SP_EXPECT_STR(sp_json_dumps_ex(state, SP_JSON_SORT_KEYS, -1),
		      "{\"controller\": \"done\", \"items\": [{\"attempt\": 1, \"attempts\": "
		      "[{\"dispatched_at\": 1000.0, \"message_sha256\": "
		      "\"80b5fb784962828a57da31dddda50265e2c092b0e32cba34efe3766833e7f71c\", "
		      "\"n\": 1}], \"baseline\": {\"audits\": [\"a1\"], \"cursor\": 6, "
		      "\"identity\": [\"t0\", \"/w\", \"\"], \"messages_sent\": 3, \"turns_seen\": 7}, "
		      "\"dispatched_at\": 1000.0, \"dispatched_message\": \"/budget 5 fix it\", "
		      "\"evidence\": {\"audit_session\": \"a2\", \"complete\": true, "
		      "\"console_chars\": 7, \"session\": \"w1\", \"task_id\": \"T1\", "
		      "\"tool_calls\": 1, \"truncated\": false, \"turn_outcome\": \"idle\", "
		      "\"turn_reason\": \"completed\"}, \"expected_turn\": 4, \"finished_at\": 1000.0, "
		      "\"id\": \"item-0001\", \"index\": 0, \"state\": \"passed\", \"turn\": null, "
		      "\"verdict\": true}], \"plan_fingerprint\": "
		      "\"f5837d24a2e615f7d1eff2cd0c65d3403ccbd3482a3fd3249d683f282b72ac5e\", "
		      "\"schema_version\": 1, \"session\": \"w1\", \"stop_reason\": null}");
	SP_EXPECT_STR(sp_join(" ", fake.calls),
		      "list_sessions send wait list_sessions read_output list_sessions transcript "
		      "tool_results");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_div(dir, "journal.jsonl", NULL)),
		      "{\"at\": 1000.0, \"event\": \"plan_loaded\", \"fingerprint\": "
		      "\"f5837d24a2e615f7d1eff2cd0c65d3403ccbd3482a3fd3249d683f282b72ac5e\", "
		      "\"items\": 1}\n"
		      "{\"at\": 1000.0, \"attempt\": 1, \"dispatched_at\": 1000.0, \"event\": "
		      "\"item_state\", \"item\": \"item-0001\", \"state\": \"intent\"}\n"
		      "{\"at\": 1000.0, \"event\": \"item_state\", \"expected_turn\": 4, \"item\": "
		      "\"item-0001\", \"state\": \"submitted\"}\n"
		      "{\"at\": 1000.0, \"event\": \"item_state\", \"finished_at\": 1000.0, \"item\": "
		      "\"item-0001\", \"state\": \"review\"}\n"
		      "{\"at\": 1000.0, \"event\": \"item_state\", \"evidence\": {\"audit_session\": "
		      "\"a2\", \"complete\": true, \"console_chars\": 7, \"session\": \"w1\", "
		      "\"task_id\": \"T1\", \"tool_calls\": 1, \"truncated\": false, \"turn_outcome\": "
		      "\"idle\", \"turn_reason\": \"completed\"}, \"item\": \"item-0001\", \"state\": "
		      "\"passed\", \"verdict\": true}\n"
		      "{\"at\": 1000.0, \"event\": \"plan_complete\"}\n");
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_canonical_request);
	SP_RUN(test_validate_plan);
	SP_RUN(test_checks);
	SP_RUN(test_whole_item);

	return sp_test_report();
}
