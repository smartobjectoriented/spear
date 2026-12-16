/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the per-user directories: the SPEAR_* variable, then the XDG
 * base, then the home directory.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Clears every variable the two directories are resolved from.
 */

static void clear_env(void)
{
	sp_env_unset("SPEAR_CONFIG_DIR");
	sp_env_unset("SPEAR_STATE_DIR");
	sp_env_unset("XDG_CONFIG_HOME");
	sp_env_unset("XDG_STATE_HOME");
}

/**
 * @brief Without any variable, both directories are under the home directory.
 */

static void test_home(void)
{
	clear_env();
	sp_env_set("HOME", "/home/u");
	SP_EXPECT_STR(sp_app_config_dir(), "/home/u/.config/spear");
	SP_EXPECT_STR(sp_app_state_dir(), "/home/u/.local/state/spear");
	SP_EXPECT_STR(sp_app_config_file("projects.json"), "/home/u/.config/spear/projects.json");
}

/**
 * @brief An absolute XDG base wins over the home directory; an empty or a
 *        relative one is ignored.
 */

static void test_xdg(void)
{
	clear_env();
	sp_env_set("HOME", "/home/u");
	sp_env_set("XDG_CONFIG_HOME", "/cfg");
	sp_env_set("XDG_STATE_HOME", "/st");
	SP_EXPECT_STR(sp_app_config_dir(), "/cfg/spear");
	SP_EXPECT_STR(sp_app_state_dir(), "/st/spear");
	sp_env_set("XDG_CONFIG_HOME", "");
	sp_env_set("XDG_STATE_HOME", "relative");
	SP_EXPECT_STR(sp_app_config_dir(), "/home/u/.config/spear");
	SP_EXPECT_STR(sp_app_state_dir(), "/home/u/.local/state/spear");
}

/**
 * @brief A SPEAR_* variable names the directory outright; an empty one counts
 *        as unset.
 */

static void test_spear_vars(void)
{
	clear_env();
	sp_env_set("HOME", "/home/u");
	sp_env_set("XDG_CONFIG_HOME", "/cfg");
	sp_env_set("XDG_STATE_HOME", "/st");
	sp_env_set("SPEAR_CONFIG_DIR", "/etc/spear/");
	sp_env_set("SPEAR_STATE_DIR", "/srv/state");
	SP_EXPECT_STR(sp_app_config_dir(), "/etc/spear");
	SP_EXPECT_STR(sp_app_state_dir(), "/srv/state");
	sp_env_set("SPEAR_CONFIG_DIR", "");
	sp_env_set("SPEAR_STATE_DIR", "");
	SP_EXPECT_STR(sp_app_config_dir(), "/cfg/spear");
	SP_EXPECT_STR(sp_app_state_dir(), "/st/spear");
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
	SP_RUN(test_home);
	SP_RUN(test_xdg);
	SP_RUN(test_spear_vars);

	return sp_test_report();
}
