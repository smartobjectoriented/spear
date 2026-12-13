/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of what a command granted workspace write may still not change. */

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/safeguards/write_protection.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

static const char *top;

/**
 * @brief Writes a file of the fixture, its directories first.
 *
 * @param rel   Path under the fixture.
 * @param text  Content.
 */

static void put(const char *rel, const char *text)
{
	const char *path = sp_path_join(top, rel, NULL);

	sp_fs_makedirs(sp_path_dirname(path), 0777, true);
	sp_fs_write_text(path, text);
}

/**
 * @brief A path under the fixture.
 *
 * @param rel  Relative path.
 * @return The absolute path.
 */

static const char *at(const char *rel)
{
	return sp_path_join(top, rel, NULL);
}

/**
 * @brief Builds a repository with a worktree, outputs, copies and fingerprints.
 */

static void fixture(void)
{
	top = sp_path_realpath(sp_fs_mkdtemp("test-write-protection-", NULL, NULL));
	put("repo/.git/HEAD", "ref\n");
	sp_fs_makedirs(at("repo/.git/objects"), 0777, true);
	put("repo/src/main.c", "see linux.sha256\n");
	put("repo/src/gen.h", "/* DO NOT EDIT */\n");
	put("repo/generated/out.c", "x\n");
	sp_fs_makedirs(at("repo/linux"), 0777, true);
	put("repo/linux.attach.sha256", "s\n");
	put("repo/linux.sha256", "s\n");
	sp_fs_makedirs(at("repo/rootfs"), 0777, true);
	put("repo/rootfs.0/f", "f\n");
	put("repo/wt/.git", "gitdir: ../.git/worktrees/wt\n");
	put("repo/.git/worktrees/wt/HEAD", "x\n");
	put("repo/.git/worktrees/wt/commondir", "../..\n");
	put("repo/build/tmp/work/x", "x\n");
	sp_fs_makedirs(at("repo/build/conf"), 0777, true);
}

/**
 * @brief Checks root matching and test runner detection.
 */

static void test_words(void)
{
	SP_EXPECT_STR(write_protection_within("/a/b/c", sp_strv_of("/a", "/a/b", "/a/bc", NULL)),
		      "/a/b");
	SP_EXPECT_STR(write_protection_within("/a/bc", sp_strv_of("/a/b", NULL)), "");
	SP_EXPECT_STR(write_protection_within("/a/b", sp_strv_of("/a/b/", NULL)), "");
	SP_EXPECT(write_protection_is_test_run("tox exec -- pytest -q"));
	SP_EXPECT(write_protection_is_test_run("exec -m unittest tests.test_x"));
	SP_EXPECT(!write_protection_is_test_run("cat pytest.ini"));
	SP_EXPECT(write_protection_started() > 0);
}

/**
 * @brief Checks the walk for trees and fingerprints.
 */

static void test_trees(void)
{
	struct protected_trees *trees;

	write_protection_forget();
	trees = write_protection_trees(at("repo"));
	SP_EXPECT_INT(trees->git->len, 3);
	SP_EXPECT_STR(sp_join(" ", trees->git),
		      sp_fmt("%s %s %s", at("repo/.git"), at("repo/.git/worktrees/wt"),
			     at("repo/wt/.git")));
	SP_EXPECT_STR(sp_join(" ", trees->outputs),
		      sp_fmt("%s %s %s", at("repo/build/tmp"), at("repo/generated"),
			     at("repo/rootfs.0")));
	SP_EXPECT_STR(sp_join(" ", trees->control),
		      sp_fmt("%s %s", at("repo/linux.attach.sha256"), at("repo/linux.sha256")));
	SP_EXPECT(write_protection_trees(at("repo")) == trees);
	SP_EXPECT_INT(write_protection_trees(at("missing"))->git->len, 0);
}

/**
 * @brief A step of a git command, as the command policy lists it.
 *
 * @param kind   "cd" or "git".
 * @param words  Its directories.
 * @return The step.
 */

static struct command_policy_git_step *step(const char *kind, struct sp_strv *words)
{
	struct command_policy_git_step *s = SP_NEW(struct command_policy_git_step);

	s->kind = kind;
	s->words = words;

	return s;
}

/**
 * @brief Checks which git directories a git command may write.
 */

static void test_git_dirs(void)
{
	struct sp_strv *roots = sp_strv_of(at("repo"), NULL);
	struct sp_vec *steps = sp_vec_new();
	struct sp_map *aliases = sp_map_new();

	sp_vec_push(steps, step("cd", sp_strv_of("wt", NULL)));
	sp_vec_push(steps, step("git", sp_strv_new()));
	SP_EXPECT_STR(sp_join(" ", write_protection_git_dirs(steps, roots, NULL, NULL)),
		      sp_fmt("%s %s", at("repo/.git/worktrees/wt"), at("repo/.git")));

	steps = sp_vec_new();
	sp_vec_push(steps, step("git", sp_strv_of("src", NULL)));
	SP_EXPECT_STR(sp_join(" ", write_protection_git_dirs(steps, roots, NULL, NULL)),
		      at("repo/.git"));

	steps = sp_vec_new();
	sp_vec_push(steps, step("cd", sp_strv_of("$X", NULL)));
	sp_vec_push(steps, step("git", sp_strv_new()));
	SP_EXPECT_INT(write_protection_git_dirs(steps, roots, NULL, NULL)->len, 0);

	steps = sp_vec_new();
	sp_vec_push(steps, step("git", sp_strv_new()));
	sp_map_set(aliases, "/workspace", (void *)at("repo"));
	SP_EXPECT_STR(sp_join(" ", write_protection_git_dirs(steps, roots, "/workspace/src",
							     aliases)),
		      at("repo/.git"));
}

/**
 * @brief Checks the protected files a command reaches, directly or through
 *        the files it reads.
 */

static void test_command_files(void)
{
	const char *command = "cat src/gen.h > generated/out.c; cp src/main.c rootfs.0/";
	struct sp_strv *roots = sp_strv_of(at("repo"), NULL);
	struct sp_strv *files;

	target_policy_forget_refused();
	files = write_protection_command_files(command, roots, at("repo"), false, NULL);
	SP_EXPECT(files != NULL);
	SP_EXPECT_STR(sp_join(" ", files),
		      sp_fmt("%s %s %s", at("repo/src/gen.h"), at("repo/generated/out.c"),
			     at("repo/linux.sha256")));
	files = write_protection_command_files(command, roots, at("repo"), true, NULL);
	SP_EXPECT_STR(sp_join(" ", files),
		      sp_fmt("%s %s", at("repo/src/gen.h"), at("repo/generated/out.c")));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	int rc;

	sp_init();
	fixture();
	SP_RUN(test_words);
	SP_RUN(test_trees);
	SP_RUN(test_git_dirs);
	SP_RUN(test_command_files);
	rc = sp_test_report();
	sp_fs_rmtree(top, true);

	return rc;
}
