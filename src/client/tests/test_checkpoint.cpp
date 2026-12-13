/* SPDX-License-Identifier: Apache-2.0 */
/* Checks of the filesystem checkpoints: metadata, capture and rollback. */

#include <common/sp_test.h>

#include <common/sp_fs.h>

#include <client/harness/checkpoint.h>

/**
 * @brief Malformed metadata is refused with the reference's messages.
 */

static void test_from_val(void)
{
	static const char *const cases[][2] = {
		{ "{\"schema_version\":1}", "malformed checkpoint metadata: 'checkpoint_id'" },
		{ "{\"schema_version\":1.0,\"checkpoint_id\":5}", "invalid checkpoint_id" },
		{ "{\"schema_version\":true,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"zz\"}",
		  "malformed checkpoint metadata: 'zz' is not a valid CheckpointStatus" },
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":5}",
		  "malformed checkpoint metadata: 5 is not a valid CheckpointStatus" },
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"active\","
		  "\"paths\":{\"a\":{\"relative_path\":\"a\"}}}",
		  "malformed checkpoint path: 'original_exists'" },
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"active\","
		  "\"paths\":{\"a\":{\"relative_path\":\"a\",\"original_exists\":1,"
		  "\"mutation_type\":\"x\"}}}",
		  "malformed checkpoint path: 'x' is not a valid MutationType" },
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"active\","
		  "\"paths\":{\"b\":{\"relative_path\":\"a\",\"original_exists\":1}}}",
		  "checkpoint path key mismatch" },
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"active\",\"paths\":[]}",
		  "malformed checkpoint metadata: paths must be an object" },
		/* Fixed: entries and documents that are not objects were a crash. */
		{ "{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		  "\"session_id\":\"abcdefgh3\",\"created_at\":3,\"status\":\"active\","
		  "\"paths\":{\"a\":[]}}",
		  "malformed checkpoint path: list is not an object" },
		{ "[]", "unsupported checkpoint schema" },
	};
	struct checkpoint *checkpoint;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(!checkpoint_from_val(sp_json_loads(cases[i][0])));
		SP_EXPECT(sp_err_is(&CheckpointError));
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}

	checkpoint = checkpoint_from_val(sp_json_loads(
		"{\"schema_version\":1,\"checkpoint_id\":\"abcdefgh1\",\"task_id\":\"abcdefgh2\","
		"\"session_id\":\"abcdefgh3\",\"created_at\":3.5,\"status\":\"active\","
		"\"paths\":{\"a\":{\"relative_path\":\"a\",\"original_exists\":1,"
		"\"original_mode\":420,\"mutation_type\":\"created\"}}}"));
	SP_EXPECT_STR(sp_json_dumps_ex(checkpoint_to_val(checkpoint), SP_JSON_SORT_KEYS, -1),
		      "{\"checkpoint_id\": \"abcdefgh1\", \"created_at\": \"3.5\", \"paths\": "
		      "{\"a\": {\"action_id\": null, \"blob_name\": null, \"mutation_type\": "
		      "\"created\", \"original_exists\": true, \"original_hash\": null, "
		      "\"original_mode\": 420, \"post_mutation_hash\": null, \"relative_path\": "
		      "\"a\"}}, \"schema_version\": 1, \"session_id\": \"abcdefgh3\", \"status\": "
		      "\"active\", \"task_id\": \"abcdefgh2\"}");
}

/**
 * @brief Capture, mutation, conflict and rollback in a scratch workspace.
 */

static void test_manager(void)
{
	const char *top = sp_fs_mkdtemp("checkpoint-test-", NULL, NULL);
	const char *workspace = sp_path_join(top, "ws", NULL);
	const char *file = sp_path_join(workspace, "a.txt", NULL);
	const char *created = sp_path_join(workspace, "new.txt", NULL);
	struct checkpoint_manager *manager;
	struct checkpoint *checkpoint, *loaded;
	struct rollback_result *result;
	struct sp_bytes *original;

	sp_fs_mkdir(workspace, 0755, true, true);
	sp_fs_write_text(file, "before\n");
	manager = checkpoint_manager_new(sp_path_join(top, "store", NULL), workspace, NULL);
	SP_EXPECT(manager != NULL);
	checkpoint = checkpoint_manager_begin_checkpoint(manager, "task_0001", "session_0001");
	SP_EXPECT(checkpoint != NULL);
	SP_EXPECT(sp_startswith(checkpoint->checkpoint_id, "checkpoint_"));
	SP_EXPECT(sp_endswith(checkpoint->created_at, "+00:00"));

	SP_EXPECT_STR(checkpoint_manager_capture(manager, checkpoint, "a.txt")->relative_path,
		      "a.txt");
	SP_EXPECT(checkpoint_manager_capture(manager, checkpoint, created) != NULL);
	SP_EXPECT(!checkpoint_manager_capture(manager, checkpoint, "/etc/passwd"));
	SP_EXPECT_STR(sp_err_msg(), "checkpoint target escapes workspace");
	sp_err_clear();

	sp_fs_write_text(file, "after\n");
	sp_fs_write_text(created, "made\n");
	SP_EXPECT_INT(checkpoint_manager_record_mutation(manager, checkpoint, file, "act1",
							 MUTATION_TYPE_NONE), 0);
	SP_EXPECT_INT(checkpoint_manager_record_mutation(manager, checkpoint, "new.txt", "act2",
							 MUTATION_TYPE_NONE), 0);
	SP_EXPECT_INT(((struct checkpoint_path *)sp_map_get(checkpoint->paths, "new.txt"))
			      ->mutation_type, MUTATION_TYPE_CREATED);

	loaded = checkpoint_manager_load(manager, checkpoint->checkpoint_id, "task_0001", NULL);
	SP_EXPECT(loaded && sp_map_len(loaded->paths) == 2);
	original = checkpoint_manager_original_bytes(manager, checkpoint, "a.txt");
	SP_EXPECT(original && original->len == 7);

	/* Someone else changed the file: everything is refused. */

	sp_fs_write_text(file, "foreign\n");
	result = checkpoint_manager_rollback(manager, checkpoint, true);
	SP_EXPECT_INT(result->status, ROLLBACK_STATUS_CONFLICT);
	SP_EXPECT_STR(sp_json_dumps(rollback_result_to_val(result)),
		      sp_fmt("{\"checkpoint_id\": \"%s\", \"status\": \"conflict\", \"paths\": "
			     "[{\"path\": \"a.txt\", \"status\": \"conflict\", \"summary\": \"current "
			     "file differs from task-owned post-state\"}, {\"path\": \"new.txt\", "
			     "\"status\": \"restored\", \"summary\": null}]}",
			     checkpoint->checkpoint_id));

	sp_fs_write_text(file, "after\n");
	result = checkpoint_manager_rollback(manager, checkpoint, true);
	SP_EXPECT_INT(result->status, ROLLBACK_STATUS_SUCCESS);
	SP_EXPECT_STR(sp_fs_read_text(file), "before\n");
	SP_EXPECT(!sp_fs_exists(created));
	SP_EXPECT_INT(checkpoint->status, CHECKPOINT_STATUS_ROLLED_BACK);
	SP_EXPECT(!checkpoint_manager_rollback(manager, checkpoint, true));
	SP_EXPECT_STR(sp_err_msg(), "checkpoint is not rollback-eligible");
	sp_err_clear();
	sp_fs_rmtree(top, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_from_val);
	SP_RUN(test_manager);

	return sp_test_report();
}
