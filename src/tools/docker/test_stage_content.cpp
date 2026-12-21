/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the image staging tools: scope headers and verdicts, knowledge
 * layers staged into one directory, registry path and collection rewriting,
 * corpus exclusions and size formatting. The expected values are the
 * reference output.
 */

#include <common/sp_test.h>
#include <common/sp_fs.h>

#include <tools/docker/gen_registry.h>
#include <tools/docker/stage_content.h>
#include <tools/docker/stage_corpora.h>

/**
 * @brief Front-matter headers: a later key wins, values are trimmed.
 */

static void test_header(void)
{
	sp_val *fields = stage_content_header("---\nscope: corpus a\nk:  v  \nscope: global\n---\nbody");
	Strv *names;

	SP_EXPECT_STR(spv_get_str(fields, "scope"), "global");
	SP_EXPECT_STR(spv_get_str(fields, "k"), "v");
	SP_EXPECT_INT(spv_len(fields), 2);
	SP_EXPECT_STR(spv_get_str(stage_content_header("---\nscope: x\n---"), "scope"), "x");
	SP_EXPECT_STR(spv_get_str(stage_content_header("--- \nscope: x\n---\n"), "scope"), "x");
	SP_EXPECT(!stage_content_header("x\n---\nscope: x\n---\n"));
	names = stage_content_values("[a, b]  c,,d");
	SP_EXPECT_STR(sp_join("|", names), "a|b|c|d");
	SP_EXPECT_INT(stage_content_values(NULL)->len, 0);
}

/**
 * @brief Rule and skill verdicts with their logged reasons.
 */

static void test_verdicts(void)
{
	Set *corpora = Set::of("so3", "u", NULL), *families = Set::of("linux", "rtos", NULL);
	char *why = NULL;

	SP_EXPECT(stage_content_rule_verdict(NULL, "---\nscope: corpus u so3 zz\n---\n", corpora,
					     families, &why));
	SP_EXPECT_STR(why, "corpus so3, u");
	SP_EXPECT(!stage_content_rule_verdict(NULL, "---\nscope: corpus zz yy\n---\n", corpora,
					      families, &why));
	SP_EXPECT_STR(why, "corpus zz, yy");
	SP_EXPECT(stage_content_rule_verdict(NULL, "---\nscope: family Linux RTOS\n---\n", corpora,
					     families, &why));
	SP_EXPECT_STR(why, "family linux, rtos");
	SP_EXPECT(stage_content_rule_verdict(NULL, "---\nscope: global\n---\n", corpora, families,
					     &why));
	SP_EXPECT_STR(why, "global");
	SP_EXPECT(!stage_content_rule_verdict(NULL, "---\nscope: path /x\n---\n", corpora,
					      families, &why));
	SP_EXPECT_STR(why, "scoped to a host path");
	SP_EXPECT(!stage_content_rule_verdict(NULL, "---\nscope: weird\n---\n", corpora, families,
					      &why));
	SP_EXPECT_STR(why, "its scope header cannot be read");
	SP_EXPECT(!stage_content_rule_verdict(NULL, "---\ntitle: t\n---\n", corpora, families,
					      &why));
	SP_EXPECT_STR(why, "declares no scope");
	SP_EXPECT(stage_content_skill_verdict(NULL, "---\nscope: [family:RTOS, family:x, u, so3]\n---\n",
					      corpora, families, &why));
	SP_EXPECT_STR(why, "so3, u, family:rtos");
	SP_EXPECT(!stage_content_skill_verdict(NULL, "---\nscope: a b\n---\n", corpora, families,
					       &why));
	SP_EXPECT_STR(why, "a, b");
	SP_EXPECT(stage_content_skill_verdict(NULL, "---\nscope: any\n---\n", corpora, families,
					      &why));
	SP_EXPECT(!stage_content_skill_verdict(NULL, "none", corpora, families, &why));
	SP_EXPECT_STR(why, "declares no scope");
}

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
 * @brief Harness, base and project layers staged into one knowledge directory.
 */

static void test_stage_layers(void)
{
	const char *d = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *harness = sp_path_join(d, "spearka", "client", "knowledge", NULL);
	const char *base = sp_path_join(d, "base", "spearka-private", "client", "knowledge", NULL);
	const char *project = sp_path_join(d, "p", "spearka-private", "client", "knowledge", NULL);
	const char *out = sp_path_join(d, "out", NULL);
	Map *named = Map::create();

	put(sp_path_join(harness, "README.md", NULL), "harness readme");
	put(sp_path_join(harness, "rules.d", "README.md", NULL), "rules readme");
	put(sp_path_join(harness, "index", "README.md", NULL), "index readme");
	put(sp_path_join(base, "README.md", NULL), "base readme");
	put(sp_path_join(base, "rules.d", "README.md", NULL), "base rules readme");
	put(sp_path_join(base, "rules.d", "10-style.md", NULL), "---\nscope: global\n---\nbase");
	put(sp_path_join(base, "rules.d", "20-other.md", NULL), "---\nscope: corpus zz\n---\nx");
	put(sp_path_join(base, "rules.d", "30-none.md", NULL), "no scope");
	put(sp_path_join(base, "rules.d", "corpora", "so3.md", NULL), "map");
	put(sp_path_join(base, "rules.d", "corpora", "zz.md", NULL), "other map");
	put(sp_path_join(base, "skills", "s.md", NULL), "---\nscope: any\n---\nbase skill");
	put(sp_path_join(base, "benches", "run.sh", NULL), "#!/bin/sh\n");
	put(sp_path_join(base, "benches", "other.sh", NULL), "#!/bin/sh\n");
	put(sp_path_join(base, "rag", "knowledge.sqlite3", NULL), "db");
	put(sp_path_join(base, "rag", "projects.json", NULL), "{}");
	put(sp_path_join(base, "index", "x", "data", NULL), "vectors");
	put(sp_path_join(project, "rules.d", "10-style.md", NULL),
	    "---\nscope: corpus so3\n---\nproject");
	put(sp_path_join(project, "skills", "t.md", NULL), "---\nscope: [family:rtos]\n---\nt");

	named->set("run.sh", (void *)"so3");
	SP_EXPECT_INT(stage_content_stage_layers(Strv::of(harness, base, project, NULL), out,
						 Set::of("so3", NULL), Set::of("rtos", NULL), named),
		      0);
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(out, "README.md", NULL)), "harness readme");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(out, "rules.d", "README.md", NULL)),
		      "rules readme");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(out, "rules.d", "10-style.md", NULL)),
		      "---\nscope: corpus so3\n---\nproject");
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rules.d", "20-other.md", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rules.d", "30-none.md", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "rules.d", "corpora", "so3.md", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rules.d", "corpora", "zz.md", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "skills", "s.md", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "skills", "t.md", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "benches", "run.sh", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "benches", "other.sh", NULL)));
	SP_EXPECT(sp_fs_is_dir(sp_path_join(out, "rag", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rag", "knowledge.sqlite3", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rag", "projects.json", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "index", "README.md", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "index", "x", NULL)));

	/* A project staged alone, to be laid over a base image, brings no README. */

	out = sp_path_join(d, "out-project", NULL);
	SP_EXPECT_INT(stage_content_stage_layers(Strv::of(base, NULL), out, Set::of("so3", NULL),
						 Set::create(), named),
		      0);
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "README.md", NULL)));
	SP_EXPECT(!sp_fs_exists(sp_path_join(out, "rules.d", "README.md", NULL)));
	SP_EXPECT(sp_fs_is_file(sp_path_join(out, "rules.d", "10-style.md", NULL)));
	sp_fs_rmtree(d, true);
}

/**
 * @brief Container paths and explicit collections of the image registry.
 */

static void test_registry(void)
{
	SP_EXPECT_STR(gen_registry_container_path("corpora/x"), "spearka/corpora/x");
	SP_EXPECT_STR(gen_registry_container_path("/opt/llm/a/b"), "a/b");
	SP_EXPECT(!gen_registry_container_path("/srv/x"));
	SP_EXPECT_STR(gen_registry_container_path(sp_cat(sp_path_expanduser("~"), "/q", NULL)), "q");
	SP_EXPECT_STR(spv_as_str(gen_registry_collection_of(spv_dict(), "/opt/llm/spear/corpora/x")),
		      "adhoc_f3c9c25f");
	SP_EXPECT_STR(spv_as_str(gen_registry_collection_of(spv_dict_of("collection", spv_str("n"),
									NULL), "/x")), "n");
	SP_EXPECT_STR(spv_as_str(gen_registry_collection_of(spv_dict_of("collection", spv_str(""),
									NULL), "/x")),
		      "adhoc_cc875560");
}

/**
 * @brief Sizes round half to even; exclusions by name and by leading path.
 */

static void test_corpora(void)
{
	StageCorporaExcluder *e;

	SP_EXPECT_STR(stage_corpora_human(0), "0 MB");
	SP_EXPECT_STR(stage_corpora_human(524288), "0 MB");
	SP_EXPECT_STR(stage_corpora_human(1572864), "2 MB");
	SP_EXPECT_STR(stage_corpora_human(2621440), "2 MB");
	SP_EXPECT_STR(stage_corpora_human(1000000000), "954 MB");
	e = StageCorporaExcluder::create(sp_json_loads("[\"vendor\", \"a/b/\", \"./x//y\"]"));
	SP_EXPECT(e->skips("src/vendor/x.c"));
	SP_EXPECT(e->skips("a/b"));
	SP_EXPECT(e->skips("a/b/c.c"));
	SP_EXPECT(!e->skips("a/bc"));
	SP_EXPECT(e->skips("x/y/z"));
	SP_EXPECT(!e->skips("q/x/y"));
}

/**
 * @brief Runs the tests.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_header);
	SP_RUN(test_verdicts);
	SP_RUN(test_stage_layers);
	SP_RUN(test_registry);
	SP_RUN(test_corpora);

	return sp_test_report();
}
