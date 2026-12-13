/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the session store. The snapshot and the event lines are those
 * the reference implementation writes: reading them back and saving them
 * again must give the same bytes, so files stay interchangeable.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/session_store.h>

static const char *const reference_snapshot =
		"{\"budget_state\": {\"approximate\": [], \"children\": {}, \"component\": \"mai"
		"n\", \"consumed\": {}, \"limits\": {}, \"schema_version\": 1}, \"checkpoint\": "
		"null, \"compaction_artifact\": null, \"configuration\": {\"context_policy_v"
		"ersion\": \"context-v1\", \"execution_mode\": \"code\", \"model\": \"m1\", \"proje"
		"ct\": \"p\", \"provider\": null, \"tool_registry_version\": \"tools-v1\", \"work"
		"space\": \"/w\"}, \"context_items\": [{\"content\": \"body\", \"eviction_group\":"
		" null, \"freshness\": \"recent\", \"inclusion_reason\": \"available context\","
		" \"item_id\": \"i1\", \"layer\": \"system_rules\", \"priority\": 7, \"protected\":"
		" false, \"source\": \"src\", \"token_estimate\": null, \"token_overhead\": 0, "
		"\"truncatable\": true}], \"conversation\": [{\"authored_by\": \"operator\", \"c"
		"ontent\": [{\"text\": \"fix \xc3""\xbc""\", \"type\": \"text\"}], \"role\": \"user\"}, {\"auth"
		"ored_by\": \"operator\", \"content\": [{\"text\": \"ok\", \"type\": \"text\"}, {\"ar"
		"guments\": {\"path\": \"a\"}, \"id\": \"c1\", \"name\": \"read\", \"type\": \"tool_use"
		"\"}], \"role\": \"assistant\"}, {\"authored_by\": \"harness\", \"content\": [{\"co"
		"ntent\": \"data\", \"is_error\": true, \"tool_call_id\": \"c1\", \"type\": \"tool_"
		"result\"}], \"role\": \"user\"}], \"delegation_results\": [], \"exploration_re"
		"ports\": [], \"in_flight\": {\"kind\": \"tool\", \"mutating\": false, \"name\": \""
		"read\", \"operation_id\": \"c1\"}, \"progress_state\": {\"k\": 1}, \"result_refe"
		"rences\": [\"result_x\"], \"review_results\": [], \"schema_version\": 1, \"seq"
		"uence\": 2, \"session_id\": \"session_one\", \"standard_binding\": null, \"sta"
		"ndard_retrieval_cache_fingerprint\": null, \"standard_source_ids_used\": "
		"[], \"task_id\": \"task_one\", \"tool_exposure\": {}, \"tool_log\": [\"a\"], \"tr"
		"ajectory\": [], \"working_state\": {\"events\": [], \"schema_version\": 1, \"t"
		"ask_id\": \"task_one\"}}";

static const char *const reference_events =
	"{\"event_id\": \"sessionevt_be7ef49f95944d39b3e462f7aa75aa3e\", \"event_type\": "
	"\"session_started\", \"payload\": {\"api_key\": \"[REDACTED]\", \"n\": [1, 2.5, null], "
	"\"text\": \"h\xc3\xa9llo\"}, \"schema_version\": 1, \"sequence\": 1, \"session_id\": "
	"\"session_one\", \"task_id\": \"task_one\", \"timestamp\": "
	"\"2026-12-13T10:29:02.762+00:00\"}\n"
	"{\"event_id\": \"sessionevt_ed12cd22c11643c6b517c71d9029d26d\", \"event_type\": "
	"\"tool_action_started\", \"payload\": {\"call\": \"c1\"}, \"schema_version\": 1, "
	"\"sequence\": 2, \"session_id\": \"session_one\", \"task_id\": \"task_one\", "
	"\"timestamp\": \"2026-12-13T10:29:02.764+00:00\"}\n";

/**
 * @brief Reads reference files, writes them back, and appends after them.
 */

static void test_round_trip(void)
{
	char *root = sp_fs_mkdtemp("spear-test-session-", NULL, NULL);
	char *session = sp_path_join(root, "session_one", NULL);
	char *copy_root = sp_path_join(root, "copy", NULL);
	struct file_session_store *store, *copy;
	struct session_snapshot *snapshot;
	struct session_event *event;
	struct sp_vec *events;
	struct sp_strv *lines;
	struct sp_stat info;
	sp_val *payload;

	sp_fs_mkdir(session, 0700, true, true);
	sp_fs_write_text(sp_path_join(session, "snapshot.json", NULL), reference_snapshot);
	sp_fs_write_text(sp_path_join(session, "events.jsonl", NULL),
			 sp_cat(reference_events, "{\"torn", NULL));
	store = file_session_store_new(root);
	snapshot = file_session_store_load_snapshot(store, "session_one");
	SP_EXPECT(snapshot != NULL);

	if (!snapshot)
		return;

	SP_EXPECT_INT(snapshot->sequence, 2);
	SP_EXPECT_INT(snapshot->conversation->len, 3);
	events = file_session_store_events(store, "session_one", 0);
	SP_EXPECT(events != NULL);
	SP_EXPECT_INT(events->len, 2);
	SP_EXPECT_STR(spv_get_str(((struct session_event *)events->items[0])->payload, "text"),
		      "h\xc3\xa9llo");
	SP_EXPECT_INT(file_session_store_events(store, "session_one", 1)->len, 1);

	copy = file_session_store_new(copy_root);
	SP_EXPECT_INT(file_session_store_save_snapshot(copy, snapshot), 0);
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(copy_root, "session_one", "snapshot.json",
						   NULL)), reference_snapshot);
	SP_EXPECT_INT(sp_fs_stat(sp_path_join(copy_root, "session_one", "snapshot.json", NULL),
			     &info), 0);
	SP_EXPECT_INT(info.mode & 0777, 0600);
	SP_EXPECT_INT(file_session_store_append(copy, static_cast<const struct session_event*>(events->items[0])), 0);
	SP_EXPECT_INT(file_session_store_append(copy, static_cast<const struct session_event*>(events->items[1])), 0);
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(copy_root, "session_one", "events.jsonl",
						   NULL)), reference_events);

	/* The torn tail is cut before the next line goes in. */

	payload = spv_dict_of("token", spv_str("secret"), NULL);
	event = session_event_new(SESSION_EVENT_TYPE_TASK_COMPLETED, "session_one", "task_one", 3,
				  payload);
	SP_EXPECT_INT(file_session_store_append(store, event), 0);
	lines = sp_fs_read_lines(sp_path_join(session, "events.jsonl", NULL), false);
	SP_EXPECT_INT(lines->len, 3);
	SP_EXPECT(sp_contains(lines->items[2], "\"payload\": {\"token\": \"[REDACTED]\"}"));
	SP_EXPECT_INT(file_session_store_append(store, event), -1);
	SP_EXPECT(sp_err_is(&SessionError));
	sp_err_clear();
	SP_EXPECT(session_event_new(SESSION_EVENT_TYPE_TASK_COMPLETED, "bad id", "task_one", 4,
				    NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "invalid session_id");
	sp_err_clear();
	sp_fs_rmtree(root, true);
}

/**
 * @brief A snapshot whose conversation holds a non-object is refused, not crashed on.
 */

static void test_malformed_message(void)
{
	char *root = sp_fs_mkdtemp("spear-test-session-", NULL, NULL);
	char *session = sp_path_join(root, "session_one", NULL);
	struct file_session_store *store = file_session_store_new(root);

	sp_fs_mkdir(session, 0700, true, true);
	sp_fs_write_text(sp_path_join(session, "snapshot.json", NULL),
			 sp_replace(reference_snapshot, "\"conversation\": [",
				    "\"conversation\": [\"oops\", "));
	SP_EXPECT(file_session_store_load_snapshot(store, "session_one") == NULL);
	SP_EXPECT(sp_err_is(&SessionError));
	SP_EXPECT_STR(sp_err_msg(), "malformed conversation message");
	sp_err_clear();
	sp_fs_rmtree(root, true);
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
	SP_RUN(test_round_trip);
	SP_RUN(test_malformed_message);

	return sp_test_report();
}
