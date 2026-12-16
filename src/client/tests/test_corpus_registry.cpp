/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the corpus registry's discovery: which corpus a directory is in,
 * which sit below it, what an exclusion covers, the session spec of a
 * directory, and the ad hoc spec of the root directory. The expected values
 * are the reference output for the same registry.
 */

#include <unistd.h>

#include <client/cli/corpus_registry.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief The registry the tests read; its paths need not exist.
 *
 * @return {"a": /w/a, "ab": /w/a/b, "s": /w/s.back, "x": /w/x with exclusions}.
 */

static sp_val *registry(void)
{
	return sp_json_loads("{\"a\": {\"path\": \"/w/a\"}, \"ab\": {\"path\": \"/w/a/b\"}, "
			     "\"s\": {\"path\": \"/w/s.back\"}, \"x\": {\"path\": \"/w/x\", "
			     "\"exclude\": [\"build\", \"./sub/dir\"]}}");
}

/**
 * @brief The deepest corpus containing a directory, and the corpora below one.
 */

static void test_discovery(void)
{
	sp_val *p = registry();
	Map *below;
	Strv *candidates;

	SP_EXPECT_STR(corpus_registry_detect_project(p, "/w/a/b/c"), "ab");
	SP_EXPECT_STR(corpus_registry_detect_project(p, "/w/a/z"), "a");
	SP_EXPECT(corpus_registry_detect_project(p, "/q") == NULL);

	below = corpus_registry_corpora_below(p, "/w");
	SP_EXPECT_STR(sp_join(",", Map::keys(below)), "a,ab,x");
	SP_EXPECT_STR(below->get("ab"), "/w/a/b");

	SP_EXPECT(corpus_registry_enclosing_corpus(p, "/w", &candidates) == NULL);
	SP_EXPECT_STR(sp_join(",", candidates), "a,s,x");
	SP_EXPECT_STR(corpus_registry_enclosing_corpus(
			      sp_json_loads("{\"a\": {\"path\": \"/w/a/a\"}, "
					    "\"b\": {\"path\": \"/w/a/b\"}}"),
			      "/w/a", &candidates),
		      "a");
	SP_EXPECT_STR(sp_join(",", candidates), "a,b");
}

/**
 * @brief Path exclusions and bare names, and the spec /cd lands on.
 */

static void test_exclusions_and_specs(void)
{
	sp_val *p = registry();
	sp_val *x = spv_get(p, "x");
	Map *below = Map::create();

	SP_EXPECT(corpus_registry_excludes_path(x, "/w/x/build/y"));
	SP_EXPECT(corpus_registry_excludes_path(x, "/w/x/sub/dir/k"));
	SP_EXPECT(!corpus_registry_excludes_path(x, "/w/x/sub"));

	below->set("b", (void*)("/w/b"));
	below->set("a", (void*)("/w/a"));
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_umbrella_spec("/w", below)),
		      "{\"name\": \"workspace:w\", \"path\": \"/w\", \"kind\": \"generic\", "
		      "\"corpora\": [\"a\", \"b\"], \"auto_corpora\": [\"a\", \"b\"]}");

	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w/x/build", p)),
		      "{\"name\": \"adhoc:build\", \"path\": \"/w/x/build\", \"kind\": "
		      "\"generic\"}");
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w/a", p)),
		      "{\"name\": \"a\", \"path\": \"/w/a\"}");
	SP_EXPECT_STR(sp_json_dumps(corpus_registry_corpus_at("/w", spv_dict())),
		      "{\"name\": \"adhoc:w\", \"path\": \"/w\", \"kind\": \"generic\"}");
}

/**
 * @brief Launched in the root directory, outside any corpus, the session is "adhoc:cwd".
 */

static void test_startup_at_root(void)
{
	const char *dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *registry_file = sp_path_join(dir, "projects.json", NULL);
	const char *here = sp_fs_getcwd();
	sp_val *spec;

	sp_fs_write_text(registry_file, "{}");
	corpus_registry_set_projects_file(registry_file);
	sp_env_set("SPEAR_STATE_DIR", dir);
	SP_EXPECT(chdir("/") == 0);

	spec = corpus_registry_resolve_project_at_startup();
	SP_EXPECT_STR(spv_get_str(spec, "name"), "adhoc:cwd");
	SP_EXPECT_STR(spv_get_str(spec, "path"), "/");

	SP_EXPECT(chdir(here) == 0);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_discovery);
	SP_RUN(test_exclusions_and_specs);
	SP_RUN(test_startup_at_root);

	return sp_test_report();
}
