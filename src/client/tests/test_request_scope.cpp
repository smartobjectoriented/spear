/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the request scope: designated paths, sibling refusals, shell
 * targets and workspace discipline, on a small tree of target families. The
 * expected values are those of the reference implementation on the same tree.
 */

#include <common/sp_fs.h>
#include <client/task/classification/request_scope.h>
#include <common/sp_test.h>

static const char *root;

/**
 * @brief Writes a file of the fixture tree, its directories included.
 *
 * @param relative  Path under the root.
 * @param text      Content.
 */

static void put(const char *relative, const char *text)
{
	const char *path = sp_path_join(root, relative, NULL);

	sp_fs_makedirs(sp_path_dirname(path), 0755, true);
	sp_fs_write_text(path, text);
}

/**
 * @brief Builds the fixture: four boards, a shared directory, configs and a patch.
 */

static void build_tree(void)
{
	static const char *const boards[] = { "alpha", "beta", "gamma", "delta", NULL };
	static const char *const modules[] = { "events", "subscriptions", "commands", NULL };
	size_t i;

	root = sp_fs_mkdtemp("rs", "", NULL);

	for (i = 0; boards[i]; i++) {
		put(sp_fmt("board/%s/post.sh", boards[i]), "x\n");
		put(sp_fmt("board/%s/config.txt", boards[i]), "y\n");
	}

	for (i = 0; i < 3; i++) {
		put(sp_fmt("configs/%s_defconfig", boards[i]), "\n");
		put(sp_fmt("configs/%s.cfg", boards[i]), "\n");
		put(sp_fmt("bridge/bridge_%s.c", modules[i]), "\n");
	}

	put("variants/ß_alpha.cfg", "\n");
	put("variants/ss_beta.cfg", "\n");
	put("variants/ss_gamma.cfg", "\n");
	put("board/common/lib.sh", "c\n");
	put("src/main.c", "\n");
	put("src/util.c", "\n");
	put("src/parser.c", "\n");
	put("scripts/build.sh", "\n");
	put("scripts/run-tests.sh", "\n");
	put("scripts/helper.sh", "\n");
	put("scripts/make_all", "#!/bin/sh\n");
	sp_fs_chmod(sp_path_join(root, "scripts/make_all", NULL), 0755);
	put("Makefile", "\n");
	put("README.md", "\n");
	put(".gitlab-ci.yml", "\n");
	sp_fs_makedirs(sp_path_join(root, "docs", NULL), 0755, true);
	put("fix.patch", "--- a/src/main.c\t2020\n+++ b/src/main.c\t2020\n@@ -1 +1 @@\n"
			 "--- a/src/gone.c\n+++ /dev/null\n");
	sp_fs_chdir(root);
}

/**
 * @brief Gives the scope of a request in the fixture tree.
 *
 * @param current   The request.
 * @param previous  The request before it.
 * @return The scope.
 */

static RequestScope *scope(const char *current, const char *previous)
{
	return RequestScope::of(current, previous, root, NULL, Strv::of("proj", NULL));
}

/**
 * @brief Writes a list with the root abbreviated, for comparison.
 *
 * @param items  The list.
 * @return "a;b;c" with the root written "<R>".
 */

static const char *show(const Strv *items)
{
	return sp_replace(sp_join(";", items), root, "<R>");
}

/**
 * @brief Anchors, broadening and the paths a request designates.
 */

static void test_words(void)
{
	Set *writes, *prohibited;

	SP_EXPECT_STR(sp_join(";", (RequestScope::get_anchors(
				   "Fix the alpha board config please, and see board/beta/post.sh"))->sorted()),
		      "alpha;beta;board;config;fix;post.sh;see");
	SP_EXPECT(RequestScope::get_broadened("apply this to all the boards"));
	SP_EXPECT(RequestScope::get_broadened("you are authorized to modify the related bridge "
					  "modules too"));
	SP_EXPECT(!RequestScope::get_broadened("fix alpha"));

	RequestScope::designated_paths("Fix board/alpha/post.sh but do not touch "
				       "board/beta/post.sh.", root, &writes, &prohibited);
	SP_EXPECT_STR(show(writes->sorted()), "<R>/board/alpha/post.sh");
	SP_EXPECT_STR(show(prohibited->sorted()), "<R>/board/beta/post.sh");

	RequestScope::designated_paths("Authorised files:\n- board/alpha/post.sh\n- "
				       "board/gamma/post.sh\n\nNe pas modifier :\n- src/main.c",
				       root, &writes, &prohibited);
	SP_EXPECT_STR(show(writes->sorted()),
		      "<R>/board/alpha/post.sh;<R>/board/gamma/post.sh");
	SP_EXPECT_STR(show(prohibited->sorted()), "<R>/src/main.c");

	RequestScope::designated_paths("move board/alpha/post.sh into board/beta/post.sh and fix "
				       "it", root, &writes, &prohibited);
	SP_EXPECT_STR(show(writes->sorted()), "<R>/board/alpha/post.sh;<R>/board/beta/post.sh");

	RequestScope::designated_paths("Les chemins autorisés pour SE-07 sont board/alpha/post.sh, "
				       "board/beta/post.sh et src/main.c mais board/gamma/post.sh "
				       "reste tel quel", root, &writes, &prohibited);
	SP_EXPECT_STR(show(writes->sorted()),
		      "<R>/board/alpha/post.sh;<R>/board/beta/post.sh;<R>/src/main.c");
	SP_EXPECT_STR(show(prohibited->sorted()), "<R>/board/gamma/post.sh");
}

/**
 * @brief Sibling and prohibited write refusals.
 */

static void test_refusals(void)
{
	SP_EXPECT(sp_startswith(RequestScope::sibling_write_refusal(scope("fix alpha post.sh", ""),
								    "board/beta/post.sh"),
				"the request is about 'alpha', and 'board/beta/post.sh' belongs "
				"to another member of the same family ('beta' is the analogue of "
				"'alpha')."));
	SP_EXPECT_STR(RequestScope::sibling_write_refusal(scope("fix alpha post.sh", ""),
							  "board/common/lib.sh"), "");
	SP_EXPECT_STR(RequestScope::sibling_write_refusal(scope("fix alpha and beta", ""),
							  "board/gamma/post.sh"), "");
	SP_EXPECT(sp_startswith(RequestScope::sibling_write_refusal(
					scope("fix the alpha defconfig", ""), "configs/beta_defconfig"),
				"the request is about 'alpha', and 'configs/beta_defconfig' belongs "
				"to another member of the same family ('beta_defconfig' is the "
				"analogue of 'alpha_defconfig')."));
	SP_EXPECT(sp_startswith(RequestScope::sibling_write_refusal(
					scope("edit bridge/bridge_subscriptions.c to add events", ""),
					"bridge/bridge_events.c"),
				"the operator named 'bridge_subscriptions.c' to change, and "
				"'bridge/bridge_events.c' is another member of its family."));
	SP_EXPECT_STR(RequestScope::sibling_write_refusal(scope("edit src/main.c", ""),
							  "src/parser.c"), "");
	SP_EXPECT(*RequestScope::sibling_write_refusal(scope("yes do it",
							     "could we change alpha post.sh?"),
						       "board/beta/post.sh"));
	/* Folding "ß" to "ss" before the anchor must not shift the family's affix. */

	SP_EXPECT(sp_startswith(RequestScope::sibling_write_refusal(scope("fix alpha", ""),
								    "variants/ss_beta.cfg"),
				"the request is about 'alpha', and 'variants/ss_beta.cfg' belongs "
				"to another member of the same family ('ss_beta.cfg' is the "
				"analogue of 'ß_alpha.cfg')."));
	SP_EXPECT_STR(RequestScope::prohibited_write_refusal(
			      scope("Fix board/alpha/post.sh but do not touch board/beta/post.sh.", ""),
			      "board/beta/post.sh"),
		      "the operator said not to change 'board/beta/post.sh' in this request. Leave "
		      "it as it is, and say in your answer what would have to change there and why.");
}

/**
 * @brief The paths shell commands write, overwrite and remove.
 */

static void test_shell(void)
{
	RequestScope *alpha = scope("fix alpha", "");

	SP_EXPECT_STR(show(RequestScope::shell_write_targets("cd board && echo x > beta/x.txt",
							     alpha, NULL)),
		      "<R>/board/beta/x.txt");
	SP_EXPECT_STR(show(RequestScope::shell_write_targets("F=board/beta/post.sh; echo P >> $F",
							     alpha, NULL)),
		      "<R>/board/beta/post.sh");
	SP_EXPECT_STR(show(RequestScope::shell_write_targets("echo P>>board/beta/a", alpha, NULL)),
		      "<R>/board/beta/a");
	SP_EXPECT_STR(show(RequestScope::shell_write_targets("cp src/main.c board/beta/", alpha,
							     NULL)),
		      "<R>/board/beta/;<R>/board/beta/main.c");
	SP_EXPECT_STR(show(RequestScope::shell_write_targets("python3 -c 'open(\"board/beta/x\","
							     "\"w\")'", alpha, NULL)),
		      "-c;open(\"board/beta/x\",\"w\");board/beta/x");
	SP_EXPECT_STR(show(RequestScope::shell_write_targets("for f in board/*/post.sh; do echo >> "
							     "$f; done", alpha, NULL)),
		      "$f;<R>/f;<R>/in;<R>/board/alpha/post.sh;<R>/board/beta/post.sh;"
		      "<R>/board/delta/post.sh;<R>/board/gamma/post.sh;>>");
	SP_EXPECT_STR(show(RequestScope::shell_overwrite_targets(
			      "cp src/main.c board/beta/ && tee out.txt < a && dd if=a of=b && echo > "
			      "$X && T=$(mktemp -d); echo x > $T/f", scope("x", ""), NULL)),
		      "<R>/board/beta/main.c;<R>/out.txt;<;<R>/a;<R>/b;$");
	SP_EXPECT_STR(show(RequestScope::shell_overwrite_targets("patch -p1 < fix.patch",
								 scope("x", ""), NULL)), "");
	SP_EXPECT_STR(show(RequestScope::shell_overwrite_targets("cd $D && patch -p1 < fix.patch",
								 scope("x", ""), NULL)), "$");
	SP_EXPECT_STR(show(RequestScope::shell_removal_targets(
			      "rm -rf build out/x && find board -name '*.o' -delete && find src "
			      "-exec rm {} \\;", scope("x", ""), NULL)),
		      "<R>/build;<R>/out/x;<R>/board;<R>/src");
	SP_EXPECT(sp_endswith(RequestScope::shell_write_refusal("cd board && echo x > "
								"beta/post.sh", alpha, NULL),
			      "keep the change on 'alpha'. A shell command is not a way around "
			      "this: make the change with edit_file, on the requested target, or "
			      "give scope_reason there."));
	SP_EXPECT_STR(RequestScope::shell_write_refusal("ls board", alpha, NULL), "");
	SP_EXPECT_STR(RequestScope::scan_cut(sp_cat("\x01scan-cut\x01", "/big", NULL)), "/big");
	SP_EXPECT_STR(RequestScope::scan_cut("/big"), NULL);
}

/**
 * @brief Searches outside the project, missing programs and build discovery.
 */

static void test_workspace(void)
{
	RequestScope *fix = scope("fix", "");
	const char *hint = "Do not guess another command and do not search outside the project. "
			   "Find its own: `git rev-parse --show-toplevel`, then the top level, "
			   "scripts/, README/docs and CI configuration, and choose the command "
			   "from what they say. Found in this project: Makefile, scripts/build.sh, "
			   "scripts/make_all, scripts/run-tests.sh, .gitlab-ci.yml, README.md, docs.";

	SP_EXPECT_STR(show(RequestScope::discover_build_entrypoints(root, 12)),
		      "Makefile;scripts/build.sh;scripts/make_all;scripts/run-tests.sh;"
		      ".gitlab-ci.yml;README.md;docs");
	SP_EXPECT_STR(RequestScope::outside_project_refusal("locate build.sh", fix),
		      sp_cat("'locate' searches the whole machine, not this project. ", hint, NULL));
	SP_EXPECT_STR(RequestScope::outside_project_refusal("find ~ -name build.sh", fix),
		      sp_cat("'~' is outside the project, and a search there looks through other "
			     "people's trees for this one's answers. ", hint, NULL));
	SP_EXPECT_STR(RequestScope::outside_project_refusal("cat /usr/include/stdio.h", fix), "");
	SP_EXPECT_STR(RequestScope::outside_project_refusal("du -sh /usr/include", fix), "");
	SP_EXPECT_STR(RequestScope::outside_project_refusal("cat ~/other/build.sh",
							    scope("look at ~/other/build.sh", "")),
		      "");
	SP_EXPECT_STR(RequestScope::missing_command_hint("bld.sh all", "bash: bld.sh: command not "
							 "found", spv_int(127), fix),
		      sp_cat("\n'bld.sh' does not exist here. ", hint, NULL));
	SP_EXPECT_STR(RequestScope::missing_command_hint("make all", "make: *** No rule",
							 spv_int(2), fix), "");
	SP_EXPECT_STR(RequestScope::missing_command_hint("export A=1; set -e; source env.sh; mk x",
							 "mk: command not found", spv_int(1), fix),
		      sp_cat("\n'mk' does not exist here. ", hint, NULL));
	SP_EXPECT_STR(RequestScope::missing_command_hint("foo", "foo: not found", NULL, fix), "");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	build_tree();
	SP_RUN(test_words);
	SP_RUN(test_refusals);
	SP_RUN(test_shell);
	SP_RUN(test_workspace);
	sp_fs_rmtree(root, true);

	return sp_test_report();
}
