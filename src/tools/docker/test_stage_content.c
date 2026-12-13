/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the image staging tools' pure functions: scope headers and
 * verdicts, registry path and collection rewriting, corpus exclusions and
 * size formatting. The expected values are the reference output.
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
	struct sp_strv *names;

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
	struct sp_set *corpora = sp_set_of("so3", "u", NULL), *families = sp_set_of("linux", "rtos", NULL);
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
 * @brief Container paths and explicit collections of the image registry.
 */

static void test_registry(void)
{
	SP_EXPECT_STR(gen_registry_container_path("corpora/x"), "spear/corpora/x");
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
	struct stage_corpora_excluder *e;

	SP_EXPECT_STR(stage_corpora_human(0), "0 MB");
	SP_EXPECT_STR(stage_corpora_human(524288), "0 MB");
	SP_EXPECT_STR(stage_corpora_human(1572864), "2 MB");
	SP_EXPECT_STR(stage_corpora_human(2621440), "2 MB");
	SP_EXPECT_STR(stage_corpora_human(1000000000), "954 MB");
	e = stage_corpora_excluder_new(sp_json_loads("[\"vendor\", \"a/b/\", \"./x//y\"]"));
	SP_EXPECT(stage_corpora_excluder_skips(e, "src/vendor/x.c"));
	SP_EXPECT(stage_corpora_excluder_skips(e, "a/b"));
	SP_EXPECT(stage_corpora_excluder_skips(e, "a/b/c.c"));
	SP_EXPECT(!stage_corpora_excluder_skips(e, "a/bc"));
	SP_EXPECT(stage_corpora_excluder_skips(e, "x/y/z"));
	SP_EXPECT(!stage_corpora_excluder_skips(e, "q/x/y"));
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
	SP_RUN(test_registry);
	SP_RUN(test_corpora);

	return sp_test_report();
}
