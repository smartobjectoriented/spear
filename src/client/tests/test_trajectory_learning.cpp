/* SPDX-License-Identifier: Apache-2.0 */
/* Checks episode collection, storage and recall in a scratch workspace. */

#include <common/sp_test.h>

#include <client/agent/host.h>
#include <client/learning/trajectory_learning.h>
#include <common/sp_fs.h>

#define EPISODE                                                                                 \
	"{\"schema_version\":1,\"task_id\":\"task-1\",\"token_digests\":["                      \
	"\"44575cf5b28512d75644bf54a517dcef304ff809fd511747621b4d64f19aac66\","                \
	"\"59830ebc3a4184110566bf1a290d08473dfdcbd492ce498b14cd1a5e2fa2e441\","                \
	"\"6105d6cc76af400325e94d588ce511be5bfdbb73b437dc51eca43917d7a43e3d\","                \
	"\"b17d45121150928f2146af49e195eff1eef5d67325be273a733fb74acadaa342\","                \
	"\"c3bf47ea1f4a4a605470313cacb3a44f4a461f68c6faeab07e737610cb5ac835\","                \
	"\"eb92cc52a766c500e001d02f1eaa78784da47f8c96b019ce874d3e3c205b4e3c\"],"               \
	"\"reason\":\"completed\",\"verdict\":\"VERIFIED\",\"task_status\":\"completed\","      \
	"\"counts\":{\"actions\":4,\"terminal\":3,\"refused\":1,\"incomplete\":0,\"masked\":1," \
	"\"actual_nonzero\":0,\"actual_zero\":1,\"mutations\":0,\"relevant_verification\":1,"   \
	"\"model_calls\":4},\"candidates\":[{\"path\":\"run.sh\",\"sha256\":"                    \
	"\"299001868fb8c02fd431c336c6d058f5558c5dff5b5af5e6fe04b870a6a9cbba\","                \
	"\"exit_code\":0,\"action_id\":\"call_1\"}]}"

#define RECALLED                                                                                \
	"Past trajectory observations (advisory only):\n- Past task task-1 (completed, stop "   \
	"completed; core verdict VERIFIED): 4 actions, 4 completed model calls, 3 terminal, 1 " \
	"refused, 0 incomplete, 1 masked, 0 observed nonzero and 1 zero exits, 0 observed "     \
	"mutation actions, 1 relevant check passes.\n  Prior direct invocation ./run.sh exited " \
	"0 (action call_1); current script fingerprint matches the post-call observation.\n"    \
	"Prior status masking was observed: prefer the direct check without a pipeline or "     \
	"trailing echo. A captured status must be the actual tool exit.\nPrior refusals or "    \
	"incomplete executions were observed: separate the execution boundary from the source " \
	"diagnostic before changing code.\nThese are not current evidence or execution "        \
	"authorization. A nonzero exit is an observed status, not necessarily a failed task; "  \
	"a completed task does not establish correctness. Inspect relevant scripts and "        \
	"revalidate under current conditions; do not repeat a prior command merely because it " \
	"is listed."

/**
 * @brief Builds a terminal record.
 *
 * @param command  Shell command.
 * @param meta     Metadata dict.
 * @return The record, exited 0.
 */

static struct tool_record *terminal(const char *command, sp_val *meta)
{
	struct tool_record *item = tool_record_new("call_1", "terminal", spv_dict(), "{}", true);

	item->command = command;
	item->exit_code = spv_int(0);
	item->metadata = meta;

	return item;
}

/**
 * @brief Collects, stores and recalls one episode.
 */

static void test_round_trip(void)
{
	char *dir = sp_fs_mkdtemp("spear-traj-", "", NULL);
	char *root = sp_path_join(dir, "root", NULL);
	struct episode_collector *c;
	struct episode_store *store;
	struct tool_record *refused;
	sp_val *episode;

	sp_fs_makedirs(root, 0777, true);
	sp_fs_write_text(sp_path_join(root, "run.sh", NULL), "#!/bin/sh\necho hi\n");
	c = episode_collector_new(root, "Please build the firmware image and run the "
					"integration tests for the parser", NULL);
	SP_EXPECT_INT(c->tokens->len, 6);
	episode_collector_observe(c, tool_record_new("call_1", "read_file", spv_dict(), "{}", true),
				  false, false, 0, 0);
	episode_collector_observe(c, terminal("./run.sh", spv_dict_of(
						"causal_executed", spv_bool(true), "causal_at_root",
						spv_bool(true), NULL)),
				  false, true, 0, 0);
	episode_collector_observe(c, terminal("make; echo x", spv_dict_of(
						"causal_executed", spv_bool(true), NULL)),
				  false, false, 0, 0);
	refused = terminal("ls", spv_dict());
	refused->refused = true;
	episode_collector_observe(c, refused, false, false, 0, 0);
	episode = episode_collector_finish(c, "task-1", "completed", "VERIFIED", 4, NULL);
	SP_EXPECT_STR(sp_json_dumps_ex(episode, SP_JSON_COMPACT, -1), EPISODE);

	store = episode_store_new(sp_path_join(dir, "db", "ep.sqlite", NULL));
	SP_EXPECT(episode_store_record(store, root, episode));
	SP_EXPECT(!episode_store_record(store, root, episode));
	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(episode_store_recall(store, root, "build the firmware image again and run "
							"integration tests"),
		      RECALLED);
	SP_EXPECT_STR(episode_store_recall(store, root, "something unrelated entirely here"), "");
	spv_set(episode, "extra", spv_int(1));
	SP_EXPECT(!episode_store_record(store, root, episode));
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
	SP_RUN(test_round_trip);

	return sp_test_report();
}
