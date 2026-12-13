/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of runtime tracing: identifier sanitizing, redaction, the event
 * dict, spans and the JSONL recorder, checked against the reference output.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/tracing.h>

/**
 * @brief Action identifiers keep a sanitized, bounded prefix.
 */

static void test_action_id(void)
{
	char *id = tracing_new_action_id("tool call/\xc3\xa9!");

	SP_EXPECT(sp_startswith(id, "tool_call____"));
	SP_EXPECT_INT(strlen(id), strlen("tool_call___") + 33);
	SP_EXPECT(sp_startswith(tracing_new_action_id(""), "action_"));
	SP_EXPECT(sp_startswith(tracing_new_task_id(), "task_"));
}

/**
 * @brief Redaction of keys and inline secrets, and the depth limit.
 */

static void test_safe_value(void)
{
	sp_val *value = spv_dict_of("api_key", spv_str("x"),
				    "note", spv_str("password=hunter2, Bearer abc.def=="),
				    "list", spv_list_of(4, spv_int(1), spv_float(2.5), NULL,
							spv_bool(true)),
				    "Authorization-Header", spv_str("v"),
				    "tokens", spv_int(3), NULL);
	sp_val *deep = spv_dict(), *cursor = deep;
	int i;

	SP_EXPECT_STR(sp_json_dumps(tracing_safe_value(value)),
		      "{\"api_key\": \"[REDACTED]\", \"note\": \"password=[REDACTED], Bearer "
		      "[REDACTED]\", \"list\": [1, 2.5, null, true], \"Authorization-Header\": "
		      "\"[REDACTED]\", \"tokens\": 3}");

	for (i = 0; i < 10; i++) {
		sp_val *next = spv_dict();

		spv_set(cursor, "k", next);
		cursor = next;
	}

	SP_EXPECT_STR(sp_json_dumps(tracing_safe_value(deep)),
		      "{\"k\": {\"k\": {\"k\": {\"k\": {\"k\": {\"k\": {\"k\": {\"k\": {\"k\": "
		      "\"[MAX_DEPTH]\"}}}}}}}}}");
}

/**
 * @brief SPEAR_TRACE values that enable tracing.
 */

static void test_enabled(void)
{
	struct sp_map *env = sp_map_new();

	sp_map_set(env, "SPEAR_TRACE", (void*)(" Yes "));
	SP_EXPECT(tracing_tracing_enabled(env));
	sp_map_set(env, "SPEAR_TRACE", (void*)("2"));
	SP_EXPECT(!tracing_tracing_enabled(env));
	SP_EXPECT(!tracing_create_trace_emitter("/nonexistent/t.jsonl", env)->enabled);
}

/**
 * @brief A span written through the JSONL recorder: shapes of both lines.
 */

static void test_span(void)
{
	char *dir = sp_fs_mkdtemp("spear-test-trace-", NULL, NULL);
	char *path = sp_path_join(dir, "sub", "t.jsonl", NULL);
	struct jsonl_trace_recorder *recorder = jsonl_trace_recorder_new(path);
	struct trace_emitter *emitter = trace_emitter_new(&recorder->base);
	struct trace_fields fields = { .session_id = "s1", .tool_name = "run" };
	struct trace_span *span;
	struct sp_strv *lines;
	sp_val *started, *failed;

	span = trace_emitter_start_span(emitter, EVENT_TYPE_TOOL_CALL_STARTED,
					EVENT_TYPE_TOOL_CALL_FINISHED, EVENT_TYPE_TOOL_CALL_FAILED,
					"task_1", &fields);
	SP_EXPECT(trace_span_fail(span, &ValueError, "token=abc broke", NULL) != NULL);
	SP_EXPECT(trace_span_finish(span, NULL) == NULL);
	lines = sp_fs_read_lines(path, false);
	SP_EXPECT_INT(lines->len, 2);
	started = sp_json_loads(lines->items[0]);
	failed = sp_json_loads(lines->items[1]);
	SP_EXPECT_STR(sp_join(",", spv_keys(started)),
		      "event_id,task_id,timestamp,monotonic_ns,event_type,session_id,tool_name,"
		      "action_id,status");
	SP_EXPECT(sp_startswith(spv_get_str(started, "action_id"), "tool_call_started_"));
	SP_EXPECT_STR(spv_get_str(started, "status"), "started");
	SP_EXPECT_INT(strlen(spv_get_str(started, "timestamp")), 29);
	SP_EXPECT(sp_endswith(spv_get_str(started, "timestamp"), "+00:00"));
	SP_EXPECT_STR(spv_get_str(failed, "event_type"), "tool_call_failed");
	SP_EXPECT_STR(spv_get_str(failed, "parent_event_id"), spv_get_str(started, "event_id"));
	SP_EXPECT_STR(spv_get_str(failed, "error_category"), "ValueError");
	SP_EXPECT_STR(spv_get_str(failed, "error_summary"), "token=[REDACTED] broke");
	SP_EXPECT_STR(spv_get_str(failed, "session_id"), "s1");
	SP_EXPECT(spv_is_float(spv_get(failed, "duration_ms")));
	SP_EXPECT_INT(recorder->failure_count, 0);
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
	SP_RUN(test_action_id);
	SP_RUN(test_safe_value);
	SP_RUN(test_enabled);
	SP_RUN(test_span);

	return sp_test_report();
}
