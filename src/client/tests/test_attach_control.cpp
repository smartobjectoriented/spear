/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks of the attach state's protection in a scratch tree. */

#include <common/sp_test.h>

#include <common/sp_fs.h>

#include <client/harness/attach_control.h>
#include <client/harness/provenance.h>

/**
 * @brief Recipes an updiff runs on; an empty stage names none.
 */

static void test_updiff_recipes(void)
{
	Vec *stages = Vec::create();

	stages->push(Strv::of("/x/updiff.sh", "linux", NULL));
	stages->push(Strv::of("bitbake", "-c", "updiff", "u-boot", "-f", NULL));
	stages->push(Strv::of("bitbake", "core-image", NULL));
	stages->push(Strv::create());
	SP_EXPECT_STR(sp_join(" ", attach_control_updiff_recipes(stages)), "linux u-boot");
}

/**
 * @brief A command's change to the attach state is undone; a build may write it.
 */

static void test_enforce(void)
{
	const char *top = sp_path_realpath(sp_fs_mkdtemp("attach-", NULL, NULL));
	const char *tree = sp_path_join(top, "linux", NULL);
	const char *manifest = sp_cat(tree, ".attach.sha256", NULL);
	Map *before;
	Strv *changed;
	struct attach_control_refresh_result *result;

	sp_fs_mkdir(tree, 0755, true, true);
	sp_fs_write_text(sp_path_join(tree, "a.c", NULL), "int a;\n");
	sp_fs_write_text(manifest, "0  ./a.c\n");
	sp_fs_write_text(sp_cat(tree, ".attach.pf", NULL), "linux-6.1\n");
	provenance_capture(Strv::of(top, NULL), false, NULL, NULL);

	SP_EXPECT(attach_control_is_attach_metadata(manifest));
	before = attach_control_snapshot();
	SP_EXPECT_INT(Map::get_len(before), 2);

	sp_fs_write_text(manifest, "forged\n");
	sp_fs_write_text(sp_cat(tree, ".attach.new", NULL), "x");
	changed = attach_control_enforce(before, false);
	SP_EXPECT_INT(changed->len, 2);
	SP_EXPECT_STR(sp_fs_read_text(manifest), "0  ./a.c\n");
	SP_EXPECT(!sp_fs_exists(sp_cat(tree, ".attach.new", NULL)));

	sp_fs_write_text(manifest, "rebuilt\n");
	SP_EXPECT_INT(attach_control_enforce(before, true)->len, 0);
	SP_EXPECT_STR(sp_fs_read_text(manifest), "rebuilt\n");

	SP_EXPECT(attach_control_build_owned(sp_path_join(top, "x/generated/y", NULL)));
	SP_EXPECT(attach_control_build_owned(sp_path_join(tree, "built.o", NULL)));
	sp_fs_write_text(manifest, "0  ./a.c\n");
	SP_EXPECT_STR(sp_join(",", attach_control_violations(Strv::of(
			      sp_path_join(tree, "a.c", NULL), manifest, NULL))),
		      sp_path_join(tree, "a.c", NULL));

	result = attach_control_refresh("u-boot", attach_control_now());
	SP_EXPECT_STR(result->why, "0 attached trees belong to u-boot");
	result = attach_control_refresh("linux", attach_control_now());
	SP_EXPECT_STR(result->why, sp_fmt("no project build directory above %s", tree));
	provenance_forget();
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
	SP_RUN(test_updiff_recipes);
	SP_RUN(test_enforce);

	return sp_test_report();
}
