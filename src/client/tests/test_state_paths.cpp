/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the state paths: the environment overrides, and the test-run
 * detection that keeps tests away from a person's own state.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/state_paths.h>

/**
 * @brief Each root follows its variable, and the standards root follows the state root.
 */

static void test_roots(void)
{
	sp_env_set("SPEARKA_STATE_DIR", "/srv/state");
	sp_env_unset("SPEARKA_STANDARDS_ROOT");
	sp_env_unset("SPEARKA_COMMON_STATE_DIR");
	SP_EXPECT_STR(state_paths_state_dir(), "/srv/state");
	SP_EXPECT_STR(state_paths_standards_root(), "/srv/state/standards");
	SP_EXPECT(state_paths_common_dir() == NULL);
	sp_env_set("SPEARKA_STANDARDS_ROOT", "/srv/std");
	sp_env_set("SPEARKA_COMMON_STATE_DIR", "/srv/common");
	SP_EXPECT_STR(state_paths_standards_root(), "/srv/std");
	SP_EXPECT_STR(state_paths_common_dir(), "/srv/common");
	sp_env_unset("SPEARKA_STATE_DIR");
	sp_env_set("XDG_STATE_HOME", "/nonexistent");
	SP_EXPECT_STR(state_paths_state_dir(), "/nonexistent/spearka");
	sp_env_unset("XDG_STATE_HOME");
}

/**
 * @brief This program is a test run by its name, and gets one private root.
 */

static void test_under_test(void)
{
	const char *root;

	SP_EXPECT(state_paths_under_test());
	root = state_paths_test_state_root();
	SP_EXPECT(root != NULL && sp_fs_is_dir(root));
	SP_EXPECT(sp_startswith(sp_path_basename(root), "spearka-test-state-"));
	SP_EXPECT_STR(state_paths_test_state_root(), root);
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
	SP_RUN(test_roots);
	SP_RUN(test_under_test);

	return sp_test_report();
}
