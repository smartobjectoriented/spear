/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of spearka-status, answered from scripted facts and a scratch state directory. */

#include <common/sp_test.h>

#include <common/sp_fs.h>

#include <client/harness/runtime_status.h>

/**
 * @brief The facts of a fictitious session.
 *
 * @param ctx  The state directory.
 * @return The facts.
 */

static sp_val *facts(void *ctx)
{
	return spv_dict_of("mode", spv_str("auto"), "model", spv_str("m1"), "endpoint",
			   spv_str(""), "state_dir", spv_str(static_cast<const char*>(ctx)), NULL);
}

/**
 * @brief Refusals and an answer.
 */

static void test_door(void)
{
	const char *state = sp_fs_mkdtemp("status-", NULL, NULL);
	RuntimeStatusDoor *door = RuntimeStatusDoor::create(facts, (void *)state);
	const char *text = NULL;

	sp_env_unset("SPEARKA_STATE_DIR");
	sp_env_unset("SPEARKA_BRIDGE_SESSION");
	sp_env_set("SPEARKA_CONNECT_RUN", state);
	sp_env_set("SPEARKA_SUPERVISOR_RUN", state);
	SP_EXPECT_INT(door->run("spearka-status now", &text), 2);
	SP_EXPECT_STR(text, "spearka-status takes no arguments.");

	sp_fs_mkdir(sp_path_join(state, "supervisor", NULL), 0755, true, true);
	sp_fs_write_text(sp_path_join(state, "supervisor", "state.json", NULL),
			 "{\"controller\":\"c\",\"session\":\"w\",\"items\":[{\"id\":\"a\","
			 "\"state\":\"passed\"},{\"id\":\"b\",\"state\":\"failed\",\"reason\":\"r\"}]}");
	SP_EXPECT_INT(door->run("spearka-status", &text), 0);
	SP_EXPECT_STR(text, sp_fmt(
		"SPEARKA runtime\n  mode          auto\n  model         m1\n  state         %s\n"
		"  bridge        not seen from here; sessions mode unset, thinking unset\n"
		"  this session  not started by the bridge\n"
		"  on record     0 bridge sessions under %s/bridge/sessions\n"
		"  supervisor    not running; state %s/supervisor\n"
		"                controller c, worker w, 1/2 items passed\n"
		"                b: failed (r)\n"
		"  reads         outside the workspace by absolute path, read-only; credential "
		"files are refused and masked", state, state, state));

	/* Fixed: a record that is not an object was a crash. */

	sp_fs_write_text(sp_path_join(state, "supervisor", "state.json", NULL), "[1]");
	SP_EXPECT_INT(door->run("spearka-status", &text), 0);
	SP_EXPECT(sp_contains(text, "                no plan recorded\n"));
	sp_fs_rmtree(state, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_door);

	return sp_test_report();
}
