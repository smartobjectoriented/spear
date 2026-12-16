/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the workspace boundary and of where the sandbox mounts its roots. */

#include <client/harness/sandbox/workspace.h>
#include <common/sp_test.h>

/**
 * @brief The identity mount is refused wherever it would hide the runtime.
 */

static void test_identity_mount(void)
{
	SP_EXPECT(!Workspace::identity_mount_for("/", NULL));
	SP_EXPECT(!Workspace::identity_mount_for("/usr/local", NULL));
	SP_EXPECT(!Workspace::identity_mount_for("/home/x", Strv::of("/home/x/y", NULL)));
	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(Workspace::identity_mount_for("/opt/llm/nonexist/zz", NULL),
		      "/opt/llm/nonexist/zz");
}

/**
 * @brief Secondary roots sharing a basename get a numeric suffix.
 */

static void test_mount_map(void)
{
	Workspace *ws = Workspace::create("/srv/a", false,
					     Strv::of("/data/so3", "/other/so3", "/z/w", NULL));
	Map *mounts = ws->mount_map(NULL, false);

	SP_EXPECT_STR(mounts->get("/srv/a"), "/workspace");
	SP_EXPECT_STR(mounts->get("/data/so3"), "/workspaces/so3");
	SP_EXPECT_STR(mounts->get("/other/so3"), "/workspaces/so3-2");
	SP_EXPECT_STR(mounts->get("/z/w"), "/workspaces/w");
}

/**
 * @brief The refusal hint lists three trees and counts the others.
 */

static void test_boundary_hint(void)
{
	Workspace *ws = Workspace::create("/srv/a", false,
					     Strv::of("/data/so3", "/other/so3", "/z/w", NULL));

	SP_EXPECT_STR(ws->boundary_hint(false),
		      " Writable trees: /srv/a, /data/so3, /other/so3 (+1 more).");
	SP_EXPECT_STR(ws->boundary_hint(true),
		      " Writable trees: /srv/a, /data/so3, /other/so3 (+1 more). Anywhere else is "
		      "READ-ONLY and reachable by absolute path, from bash (cat/sed/ls/grep) and "
		      "from read_file and search_files. To make a tree writable, declare it as a "
		      "corpus.");
}

/**
 * @brief Labels are relative to their root, secondary roots qualified.
 */

static void test_relative(void)
{
	Workspace *ws = Workspace::create("/srv/a", false,
					     Strv::of("/data/so3", "/other/so3", "/z/w", NULL));

	SP_EXPECT_STR(ws->relative("/data/so3/x/y"), "so3:x/y");
	SP_EXPECT_STR(ws->relative("/srv/a"), ".");
	SP_EXPECT_STR(ws->relative("sub/f"), "sub/f");
	SP_EXPECT(!ws->relative("/elsewhere/f"));
	SP_EXPECT_STR(sp_err_msg(), "path escapes the workspace");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_identity_mount);
	SP_RUN(test_mount_map);
	SP_RUN(test_boundary_hint);
	SP_RUN(test_relative);

	return sp_test_report();
}
