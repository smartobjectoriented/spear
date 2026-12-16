/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the build discovery: probes, declared commands, and the texts handed to a turn. */

#include <client/evidence/project_build.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Creates a directory holding one file.
 *
 * @param root  Parent directory.
 * @param dir   Name of the directory.
 * @param name  Name of the file; NULL for an empty directory.
 * @param text  Content of the file.
 * @return The directory.
 */

static char *tree(const char *root, const char *dir, const char *name, const char *text)
{
	char *path = sp_path_join(root, dir, NULL);

	sp_fs_makedirs(path, 0777, true);

	if (name)
		sp_fs_write_text(sp_path_join(path, name, NULL), text);

	return path;
}

/**
 * @brief The probes on a CMake tree, a Makefile, a help-only Makefile and nothing.
 */

static void test_probe(void)
{
	const char *root = sp_fs_mkdtemp("pb-", "", NULL);
	char *cmake = tree(root, "cm", "CMakeLists.txt",
			   "project(x)\nif(V492C_SIDE STREQUAL \"target\")\n  # host builds\nendif()\n");
	char *make = tree(root, "mk", "Makefile", "all: x\n\tcc x.c\ncheck:\n\t./t\nFOO := bar\n");
	char *help = tree(root, "help", "Makefile", ".DEFAULT_GOAL := help\nhelp:\n\techo\n");
	char *none = tree(root, "none", NULL, NULL);
	struct project_build_commands_opts opts = { 0 };
	ProjectCommands *found;
	const char *output;

	found = project_build_probe(cmake, false);
	SP_EXPECT_STR(found->build, "cmake -S . -B build/harness -DV492C_SIDE=host && "
		      "cmake --build build/harness");
	SP_EXPECT_STR(found->source, "cmake");
	found = project_build_probe(make, false);
	SP_EXPECT_STR(found->test, "make check");
	SP_EXPECT_STR(project_build_probe(help, false)->source, "none");
	SP_EXPECT_STR(project_build_probe(none, false)->source, "none");

	opts.spec = sp_json_loads("{\"build_commands\": [\"make all\"], "
				  "\"build_requires\": [\"linux\", \"\"]}");
	opts.cache_dir = sp_path_join(root, "cache", NULL);
	found = project_build_commands(make, &opts);
	SP_EXPECT_STR(found->build, "make all");
	SP_EXPECT_STR(found->test, "make check");
	SP_EXPECT_STR(found->build_source, "projects.json");
	SP_EXPECT_STR(found->test_source, "make");
	SP_EXPECT_STR(sp_join(",", found->missing(root)), "linux");
	SP_EXPECT_STR(found->origin("make check"), "probed");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(opts.cache_dir, PROJECT_BUILD_CACHE_NAME, NULL)),
		      "{\n  \"build\": \"make\",\n  \"schema_version\": 1,\n  \"source\": \"make\",\n"
		      "  \"test\": \"make check\"\n}");

	SP_EXPECT(!project_build_run("echo hi; echo error here >&2; exit 3", root, 900, &output));
	SP_EXPECT_STR(output, "error here");
	sp_fs_rmtree(root, true);
}

/**
 * @brief The texts a failed command turns into.
 */

static void test_texts(void)
{
	bool filtered;

	SP_EXPECT_STR(project_build_summarize("ok\n\nfoo error: x\nall good\nFAILED test\n"),
		      "foo error: x\nFAILED test");
	SP_EXPECT_STR(project_build_new_errors("a\nb\n c\n", "a\nc\n", &filtered), "b");
	SP_EXPECT(filtered);
	SP_EXPECT_STR(project_build_new_errors("a\n", "a", &filtered), "a\n");
	SP_EXPECT(!filtered);
	SP_EXPECT_STR(project_build_demand("ctest x", "e1", ""),
		      "The tree compiles, but the project's tests no longer pass. `ctest x` failed:"
		      "\n\ne1\n\nFix it now, in the code you changed. Read the failure, make the "
		      "smallest edit that answers it, and do not start anything else until this "
		      "command passes. If a test fails for a reason that has nothing to do with "
		      "your change, say which and why -- do not edit the test to make it pass.");
	SP_EXPECT(sp_startswith(project_build_demand("make", "e1\ne2", "e1"),
				"What your last edit broke that was not broken before:\n\ne2\n\nFix"));
	SP_EXPECT_STR(project_build_note("pytest -q", "first line\nsecond"),
		      "\n\n\xE2\x9A\xA0 The project does not pass its own tests after this turn: "
		      "`pytest -q` fails.\nfirst line");
	SP_EXPECT_STR(project_build_note("make", ""),
		      "\n\n\xE2\x9A\xA0 The project does not build after this turn: `make` fails.");
	SP_EXPECT_STR(project_build_kind("make check"), "tests");
	SP_EXPECT_STR(project_build_kind("cmake --build"), "build");
	SP_EXPECT(!project_build_shlex_ok("a \"b"));
	SP_EXPECT(!project_build_shlex_ok("  "));
	SP_EXPECT(project_build_shlex_ok("ls -l"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_probe);
	SP_RUN(test_texts);

	return sp_test_report();
}
