/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the legacy notes migration: a dry run, an applied run with its
 * marker, and a second run that finds only duplicates, against the reference
 * counts.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/knowledge_migration.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief Writes legacy notes with an unreadable sidecar and migrates them.
 */

static void test_migrate(void)
{
	char *dir = sp_fs_mkdtemp("spearka-test-migration-", NULL, NULL);
	char *notes = sp_path_join(dir, "notes.md", NULL);
	KnowledgeStore *store;
	static const enum lifecycle wanted[] = { LIFECYCLE_PROPOSED, LIFECYCLE_ACTIVE };
	sp_val *report, *marker;

	sp_fs_write_text(notes, "- [2024-01-02] the build uses make\n- always run the tests first\n"
			 "- [2024-01-03] I think it is broken today\n"
			 "- [2024-01-02] the build uses make\n");
	sp_fs_write_text(sp_cat(notes, ".metadata.json", NULL), "{bad\n");
	store = KnowledgeStore::create(sp_path_join(dir, "k.sqlite3", NULL), NULL, false, NULL, NULL);
	SP_EXPECT(store != NULL);

	report = knowledge_migration_migrate(store, "ws1", notes, false);
	SP_EXPECT_STR(sp_json_dumps(report),
		      sp_fmt("{\"file\": \"%s\", \"found\": 4, \"applied\": false, \"counts\": "
			     "{\"user_confirmed\": 0, \"proposed_model_derived\": 0, "
			     "\"imported_unknown\": 2, \"duplicate\": 0, \"skipped_rule_like\": 1, "
			     "\"invalid\": 1, \"superseded\": 0}, \"created\": []}", notes));
	SP_EXPECT(!sp_fs_exists(knowledge_migration_marker(notes)));

	report = knowledge_migration_migrate(store, "ws1", notes, true);
	SP_EXPECT_INT(spv_len(spv_get(report, "created")), 2);
	marker = sp_json_loads(sp_fs_read_text(knowledge_migration_marker(notes)));
	SP_EXPECT_STR(sp_join(",", spv_keys(marker)), "workspace,migrated_at,counts,created");
	SP_EXPECT(sp_startswith(sp_fs_read_text(knowledge_migration_marker(notes)),
				"{\n \"workspace\": \"ws1\",\n \"migrated_at\": \""));
	SP_EXPECT_INT(spv_get_int(spv_get(marker, "counts"), "imported_unknown", -1), 2);

	report = knowledge_migration_migrate(store, "ws1", notes, true);
	SP_EXPECT_INT(spv_get_int(spv_get(report, "counts"), "duplicate", -1), 2);
	SP_EXPECT_INT(spv_get_int(spv_get(report, "counts"), "imported_unknown", -1), 0);
	SP_EXPECT_INT(store->list("ws1", wanted, SP_ARRAY_LEN(wanted))->len, 2);
	store->close();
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
	SP_RUN(test_migrate);

	return sp_test_report();
}
