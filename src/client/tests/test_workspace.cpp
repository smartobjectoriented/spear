/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the workspace boundary. */

#include <unistd.h>

#include <client/harness/execution/workspace.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief /tmp paths resolve to the real /tmp, and a link out of it is refused.
 */

static void test_temporary(void)
{
	char *root = sp_fs_mkdtemp("ws-", NULL, NULL);
	char *dir = sp_fs_mkdtemp("tmp-", NULL, "/tmp");
	char *link = sp_path_div(dir, "out", NULL);
	char *tmp = sp_path_resolve("/tmp", false);
	Workspace *ws = Workspace::from_path(root, NULL);
	char *file = sp_path_div(dir, "f", NULL);

	SP_EXPECT_STR(ws->resolve(file, false), sp_path_resolve(file, false));
	SP_EXPECT_STR(ws->relative(file), sp_path_resolve(file, false));
	SP_EXPECT(sp_path_is_relative_to(ws->resolve("/tmp", false), tmp));
	SP_EXPECT_INT(symlink("/etc", link), 0);
	SP_EXPECT(!ws->resolve(sp_path_div(link, "passwd", NULL), false));
	SP_EXPECT_STR(sp_err_msg(), "path escapes /tmp");
	sp_err_clear();
	SP_EXPECT(!ws->resolve("/etc/passwd", false));
	sp_err_clear();
	sp_fs_rmtree(dir, true);
	sp_fs_rmtree(root, true);
}

/**
 * @brief The refusal hint lists three trees and counts the others.
 */

static void test_boundary_hint(void)
{
	Workspace *ws = Workspace::create("/srv/a",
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
	Workspace *ws = Workspace::create("/srv/a",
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
	SP_RUN(test_temporary);
	SP_RUN(test_boundary_hint);
	SP_RUN(test_relative);

	return sp_test_report();
}
