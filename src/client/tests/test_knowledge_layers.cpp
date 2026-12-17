/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the knowledge layers: the project layer found upward, precedence
 * by file name, the layers' corpus declarations, and the removed variables.
 */

#include <client/cli/knowledge_layers.h>
#include <client/context/skill_library.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Writes a file, creating its directory.
 *
 * @param path  The file.
 * @param text  Its content.
 */

static void put(const char *path, const char *text)
{
	sp_fs_makedirs(sp_path_dirname(path), 0777, true);
	sp_fs_write_text(path, text);
}

/**
 * @brief The nearest spear-private/client/knowledge above a directory, and none.
 */

static void test_find_project(void)
{
	const char *d = sp_path_realpath(sp_fs_mkdtemp(NULL, NULL, NULL));
	const char *outer = sp_path_join(d, "spear-private", "client", "knowledge", NULL);
	const char *inner = sp_path_join(d, "p", "spear-private", "client", "knowledge", NULL);
	const char *deep = sp_path_join(d, "p", "src", "x", NULL);

	sp_fs_makedirs(deep, 0777, true);
	sp_fs_makedirs(outer, 0777, true);
	SP_EXPECT_STR(knowledge_layers_find_project(deep), outer);
	sp_fs_makedirs(inner, 0777, true);
	SP_EXPECT_STR(knowledge_layers_find_project(deep), inner);
	SP_EXPECT_STR(knowledge_layers_find_project(sp_path_join(d, "p", NULL)), inner);
	SP_EXPECT_STR(knowledge_layers_find_project(d), outer);
	SP_EXPECT(!knowledge_layers_find_project(""));

	/* A spear-private without client/knowledge is not a layer. */

	sp_fs_rmtree(outer, true);
	SP_EXPECT(!knowledge_layers_find_project(d));
	sp_fs_rmtree(d, true);
}

/**
 * @brief The harness first, the project of the first start that finds one, never twice.
 */

static void test_roots(void)
{
	const char *d = sp_path_realpath(sp_fs_mkdtemp(NULL, NULL, NULL));
	const char *harness = sp_path_join(d, "spear", "client", "knowledge", NULL);
	const char *project = sp_path_join(d, "p", "spear-private", "client", "knowledge", NULL);
	Strv *roots;

	sp_fs_makedirs(harness, 0777, true);
	sp_fs_makedirs(project, 0777, true);
	sp_fs_makedirs(sp_path_join(d, "lone", NULL), 0777, true);

	roots = knowledge_layers_roots_from(harness, NULL);
	SP_EXPECT_INT(roots->len, 1);
	SP_EXPECT_STR(roots->items[0], harness);

	roots = knowledge_layers_roots_from(
		harness, Strv::of(sp_path_join(d, "lone", NULL), sp_path_join(d, "p", NULL), NULL));
	SP_EXPECT_INT(roots->len, 2);
	SP_EXPECT_STR(roots->items[1], project);

	/* The harness's own layer, met again upward, is not a second layer. */

	roots = knowledge_layers_roots_from(project, Strv::of(sp_path_join(d, "p", NULL), NULL));
	SP_EXPECT_INT(roots->len, 1);
	sp_fs_rmtree(d, true);
}

/**
 * @brief A higher layer's file replaces the lower one of the same name; the others add up.
 */

static void test_precedence(void)
{
	const char *d = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *low = sp_path_join(d, "low", NULL);
	const char *high = sp_path_join(d, "high", NULL);
	Strv *roots = Strv::of(low, high, NULL);
	Strv *files;

	put(sp_path_join(low, "rules.d", "10-style.md", NULL), "harness style");
	put(sp_path_join(low, "rules.d", "20-build.md", NULL), "harness build");
	put(sp_path_join(low, "rules.d", "README.md", NULL), "about");
	put(sp_path_join(low, "rules.d", "notes.txt", NULL), "not a rule");
	put(sp_path_join(high, "rules.d", "10-style.md", NULL), "project style");
	put(sp_path_join(high, "rules.d", "30-local.md", NULL), "project only");
	put(sp_path_join(low, "rules.d", "corpora", "a.md", NULL), "low map");
	put(sp_path_join(high, "rules.d", "corpora", "a.md", NULL), "high map");
	put(sp_path_join(low, "rules.d", "corpora", "b.md", NULL), "low map b");

	files = knowledge_layers_files(roots, "rules.d", ".md");
	SP_EXPECT_INT(files->len, 3);
	SP_EXPECT_STR(files->items[0], sp_path_join(high, "rules.d", "10-style.md", NULL));
	SP_EXPECT_STR(files->items[1], sp_path_join(low, "rules.d", "20-build.md", NULL));
	SP_EXPECT_STR(files->items[2], sp_path_join(high, "rules.d", "30-local.md", NULL));
	SP_EXPECT_INT(knowledge_layers_files(roots, "rules.d", NULL)->len, 4);
	SP_EXPECT_INT(knowledge_layers_files(roots, "skills", ".md")->len, 0);

	SP_EXPECT_STR(knowledge_layers_find(roots, "rules.d/corpora/a.md"),
		      sp_path_join(high, "rules.d", "corpora", "a.md", NULL));
	SP_EXPECT_STR(knowledge_layers_find(roots, "rules.d/corpora/b.md"),
		      sp_path_join(low, "rules.d", "corpora", "b.md", NULL));
	SP_EXPECT(!knowledge_layers_find(roots, "rules.d/corpora/c.md"));
	sp_fs_rmtree(d, true);
}

/**
 * @brief Skills are layered by name, the user's own over every layer.
 */

static void test_skills(void)
{
	const char *d = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *low = sp_path_join(d, "low", NULL);
	const char *high = sp_path_join(d, "high", NULL);
	const char *own = sp_path_join(d, "own", NULL);
	Vec *skills;

	put(sp_path_join(low, "a.md", NULL), "---\ndescription: low a\n---\nx");
	put(sp_path_join(low, "b.md", NULL), "---\ndescription: low b\n---\nx");
	put(sp_path_join(high, "a.md", NULL), "---\ndescription: high a\n---\nx");
	put(sp_path_join(own, "b.md", NULL), "---\ndescription: own b\n---\nx");

	skills = Skill::library_load_layered(Strv::of(low, high, NULL), own);
	SP_EXPECT_INT(skills->len, 2);
	SP_EXPECT_STR(static_cast<Skill *>(skills->items[0])->summary(), "high a");
	SP_EXPECT_STR(static_cast<Skill *>(skills->items[1])->summary(), "own b");
	sp_fs_rmtree(d, true);
}

/**
 * @brief Corpus declarations: resolved against the tree's parent, a higher layer winning.
 */

static void test_registry(void)
{
	const char *d = sp_path_realpath(sp_fs_mkdtemp(NULL, NULL, NULL));
	const char *harness = sp_path_join(d, "spear", "client", "knowledge", NULL);
	const char *project = sp_path_join(d, "p", "spear-private", "client", "knowledge", NULL);
	sp_val *merged, *machine;

	put(sp_path_join(harness, "rag", "projects.json", NULL),
	    "{\"tools\": {\"path\": \"spear/tools\"}, \"shared\": \"/abs/shared\", "
	    "\"x\": {\"path\": \"x\", \"bench\": \"low\"}}");
	put(sp_path_join(project, "rag", "projects.json", NULL),
	    "{\"proj\": {\"path\": \".\", \"kind\": \"c\"}, \"x\": {\"path\": \"x\"}}");

	SP_EXPECT_STR(knowledge_layers_registry_base(project), sp_path_join(d, "p", NULL));
	SP_EXPECT_STR(knowledge_layers_registry_base(harness), d);

	merged = knowledge_layers_registry(Strv::of(harness, project, NULL));
	SP_EXPECT_INT(spv_len(merged), 4);
	SP_EXPECT_STR(spv_get_str(spv_get(merged, "tools"), "path"),
		      sp_path_join(d, "spear", "tools", NULL));
	SP_EXPECT_STR(spv_as_str(spv_get(merged, "shared")), "/abs/shared");
	SP_EXPECT_STR(spv_get_str(spv_get(merged, "proj"), "path"), sp_path_join(d, "p", NULL));
	SP_EXPECT_STR(spv_get_str(spv_get(merged, "proj"), "kind"), "c");
	SP_EXPECT_STR(spv_get_str(spv_get(merged, "x"), "path"), sp_path_join(d, "p", "x", NULL));
	SP_EXPECT(!spv_has(spv_get(merged, "x"), "bench"));

	/* An image build's registry: the machine's entries stand, the others join. */

	machine = sp_json_loads("{\"x\": {\"path\": \"/machine/x\"}}");
	SP_EXPECT_STR(sp_join(",", knowledge_layers_add_declared(
					   machine, Strv::of(harness, project, NULL))),
		      "proj,shared,tools");
	SP_EXPECT_STR(spv_get_str(spv_get(machine, "x"), "path"), "/machine/x");
	SP_EXPECT_STR(spv_get_str(spv_get(machine, "proj"), "path"), sp_path_join(d, "p", NULL));

	/* A file that is not a JSON object is ignored, the other layers kept. */

	put(sp_path_join(project, "rag", "projects.json", NULL), "[1]");
	merged = knowledge_layers_registry(Strv::of(harness, project, NULL));
	SP_EXPECT_INT(spv_len(merged), 3);
	SP_EXPECT(!sp_err());
	sp_fs_rmtree(d, true);
}

/**
 * @brief The removed variables are named when set, not otherwise, and change nothing.
 */

static void test_removed(void)
{
	const char *d = sp_fs_mkdtemp(NULL, NULL, NULL);
	Strv *roots;
	Strv *files;

	put(sp_path_join(d, "99-old.md", NULL), "an old relocated rule");
	sp_env_set("SPEAR_RULES_DIR", d);
	roots = knowledge_layers_roots();
	SP_EXPECT_INT(roots->len, 1);
	SP_EXPECT_STR(roots->items[0], knowledge_layers_harness());
	files = knowledge_layers_files(roots, KNOWLEDGE_LAYERS_RULES, ".md");
	SP_EXPECT(files && !files->contains(sp_path_join(d, "99-old.md", NULL)));
	sp_fs_rmtree(d, true);

	sp_env_unset("SPEAR_RULES_DIR");
	sp_env_unset("SPEAR_SKILLS_DIR");
	sp_env_unset("SPEAR_BENCH_DIR");
	sp_env_unset("SPEAR_CONTENT_TREES");
	sp_env_unset("SPEAR_PROJECT_TREES");
	SP_EXPECT_INT(knowledge_layers_removed_set()->len, 0);
	sp_env_set("SPEAR_SKILLS_DIR", "/x");
	sp_env_set("SPEAR_PROJECT_TREES", "/y");
	sp_env_set("SPEAR_BENCH_DIR", "");
	SP_EXPECT_STR(sp_join(",", knowledge_layers_removed_set()),
		      "SPEAR_SKILLS_DIR,SPEAR_PROJECT_TREES");
	sp_env_unset("SPEAR_SKILLS_DIR");
	sp_env_unset("SPEAR_PROJECT_TREES");
	sp_env_unset("SPEAR_BENCH_DIR");
}

/**
 * @brief Runs the tests.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_find_project);
	SP_RUN(test_roots);
	SP_RUN(test_precedence);
	SP_RUN(test_skills);
	SP_RUN(test_registry);
	SP_RUN(test_removed);

	return sp_test_report();
}
