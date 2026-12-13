/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of workspace knowledge: the statement classifiers, the text forms of
 * a record, source evidence, the store's lifecycle and the turn's door,
 * checked against the reference output.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/workspace_knowledge.h>

static const char *dir;
static struct sp_strv *audited;

/**
 * @brief Audit hook of the test store: keeps the event kinds.
 *
 * @param ctx       Unused.
 * @param kind      The audit event.
 * @param metadata  Unused.
 */

static void audit(void *ctx, const char *kind, sp_val *metadata)
{
	sp_strv_push(audited, kind);
}

/**
 * @brief The classifiers and the text forms of a record.
 */

static void test_texts(void)
{
	struct record *record = record_new("k-1", "ws", KIND_BUILD_FACT, "build",
					   "the build uses make and a very long statement indeed here",
					   PROVENANCE_USER_CONFIRMED,
					   WORKSPACE_KNOWLEDGE_VERIFICATION_USER_CONFIRMED,
					   LIFECYCLE_ACTIVE);
	struct sp_vec *one = sp_vec_new();

	sp_vec_push(record->sources, source_ref_new("file", "Makefile", "abc", spv_int(3), "all:"));
	sp_vec_push(one, record);
	SP_EXPECT_STR(workspace_knowledge_normalise("  The Build: uses ./make.sh!! "),
		      "the build uses ./make.sh");
	SP_EXPECT(workspace_knowledge_instruction("Always run make"));
	SP_EXPECT(!workspace_knowledge_instruction("the build uses make"));
	SP_EXPECT(workspace_knowledge_transient("I think it works"));
	SP_EXPECT(workspace_knowledge_transient("the build failed once"));
	SP_EXPECT_STR(record_fingerprint(record), "ed69e859451d93b8");
	SP_EXPECT_STR(workspace_knowledge_full(record),
		      "- k-1 [BUILD_FACT] build: the build uses make and a very long statement "
		      "indeed here (USER_CONFIRMED, USER_CONFIRMED, Makefile:3)");
	SP_EXPECT_STR(workspace_knowledge_summary(record, WORKSPACE_KNOWLEDGE_SUMMARY_CHARS, true),
		      "- k-1 [BUILD_FACT] build: the build uses make and a very long sta\xe2\x80\xa6");
	SP_EXPECT_STR(workspace_knowledge_index(one, WORKSPACE_KNOWLEDGE_SUMMARY_CHARS),
		      "BUILD_FACT:\n- k-1 build: the build uses make and a very long sta\xe2\x80\xa6");
	SP_EXPECT_INT(workspace_knowledge_estimate("abcdefg"), 3);
	SP_EXPECT(workspace_knowledge_matches(record, "how does the Build work"));
	SP_EXPECT(workspace_knowledge_matches(record, "look at makefile please"));
}

/**
 * @brief Source evidence, the lifecycle of records, and the door.
 */

static void test_store(void)
{
	char *ws = sp_path_join(dir, "ws", NULL);
	struct knowledge_store_add_opts opts = { 0 };
	struct record *record, *again, *proposal, *accepted;
	struct knowledge_store *store;
	struct workspace_knowledge_door *door;
	struct source_ref *source;
	struct sp_vec *stale;
	const char *why;
	char *output;

	audited = sp_strv_new();
	sp_fs_mkdir(ws, 0777, true, true);
	sp_fs_write_text(sp_path_join(ws, "Makefile", NULL), "all:\n\tmake -C src\n");
	store = knowledge_store_new(sp_path_join(dir, "k.sqlite3", NULL), NULL, false, audit,
				    NULL);
	SP_EXPECT(store != NULL);
	source = workspace_knowledge_source_evidence(ws, "Makefile", "", spv_int(2), &why);
	SP_EXPECT(source != NULL);
	SP_EXPECT_STR(source->digest,
		      "534f5306e1637e5787d8a06c4a208d835c58b720bea9947c72bfe3560bc82a4b");
	SP_EXPECT_STR(source->quote, "make -C src");
	SP_EXPECT(!workspace_knowledge_source_evidence(ws, "../x", "", NULL, &why));
	SP_EXPECT_STR(why, "../x is not inside the workspace");
	SP_EXPECT(!workspace_knowledge_source_evidence(ws, "Makefile", "nothing", NULL, &why));
	SP_EXPECT_STR(why, "Makefile does not contain the quoted evidence");

	source = workspace_knowledge_source_evidence(ws, "Makefile", "make -C src", NULL, &why);
	opts.sources = sp_vec_new();
	sp_vec_push((struct sp_vec *)opts.sources, source);
	opts.tags = sp_strv_of("Make  Tool", "x", NULL);
	record = knowledge_store_add(store, "ws1", KIND_BUILD_FACT, "build",
				     "The   build runs make in src", PROVENANCE_PROJECT_SOURCE, &opts);
	SP_EXPECT(record != NULL);
	SP_EXPECT_INT(record->lifecycle, LIFECYCLE_ACTIVE);
	SP_EXPECT_INT(record->verification, WORKSPACE_KNOWLEDGE_VERIFICATION_SOURCE_VERIFIED);
	SP_EXPECT_STR(sp_join(",", record->tags), "make tool,x");
	opts.tags = NULL;
	again = knowledge_store_add(store, "ws1", KIND_BUILD_FACT, "build",
				    "the build runs make in src", PROVENANCE_USER_CONFIRMED, &opts);
	SP_EXPECT(again && sp_streq(again->record_id, record->record_id));
	SP_EXPECT_STR(sp_join(",", audited), "knowledge_activated,knowledge_duplicate");

	proposal = knowledge_store_add(store, "ws1", KIND_DECISION, "",
				       "we chose GPLv2 for the kernel module",
				       PROVENANCE_MODEL_DERIVED, NULL);
	SP_EXPECT_STR(proposal->subject, "we chose GPLv2 for the kernel module");
	SP_EXPECT_INT(proposal->lifecycle, LIFECYCLE_PROPOSED);
	SP_EXPECT(!knowledge_store_add(store, "ws1", KIND_DECISION, "x", "always run make",
				       PROVENANCE_USER_CONFIRMED, NULL));
	SP_EXPECT(sp_startswith(sp_err_msg(), "this reads as an instruction, not a fact"));
	sp_err_clear();
	accepted = knowledge_store_accept(store, "ws1", proposal->record_id);
	SP_EXPECT_INT(accepted->version, 2);

	sp_fs_write_text(sp_path_join(ws, "Makefile", NULL), "all:\n\tninja\n");
	stale = knowledge_store_validate(store, "ws1", ws);
	SP_EXPECT_INT(stale->len, 1);
	SP_EXPECT_STR(((struct record *)stale->items[0])->reason,
		      "Makefile changed since the fact was verified");
	SP_EXPECT_INT(knowledge_store_history(store, "ws1", record->record_id)->len, 2);

	door = workspace_knowledge_door_new(store, "ws1");
	SP_EXPECT_INT(workspace_knowledge_door_run(door, "spear-knowledge list", &output), 0);
	SP_EXPECT_STR(output, sp_fmt("- %s [DECISION] we chose GPLv2 for the kernel module: we "
				     "chose GPLv2 for the kernel module", proposal->record_id));
	SP_EXPECT_INT(workspace_knowledge_door_run(door, "spear-knowledge propose '[1]'", &output),
		      2);
	SP_EXPECT_STR(output, "spear-knowledge propose: 'list' object has no attribute 'get'");
	SP_EXPECT_INT(workspace_knowledge_door_run(
			      door, "spear-knowledge propose '{\"kind\":\"NOPE\",\"statement\":\"x\"}'",
			      &output), 2);
	SP_EXPECT_STR(output, "spear-knowledge propose: 'NOPE' is not a valid Kind");
	SP_EXPECT_INT(workspace_knowledge_door_run(door, "spear-knowledge show nope", &output), 1);
	SP_EXPECT_STR(output, "nope: no such record in this workspace.");
	SP_EXPECT_INT(knowledge_store_purge(store, "ws1"), 2);
	knowledge_store_close(store);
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
	dir = sp_fs_mkdtemp("spear-test-knowledge-", NULL, NULL);
	SP_RUN(test_texts);
	SP_RUN(test_store);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
