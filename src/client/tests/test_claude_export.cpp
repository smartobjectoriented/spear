/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the Claude Code export: which rules and skills are kept and how
 * they are laid out, and the tar archive. The expected texts are the
 * reference output for the same inputs.
 */

#include <client/cli/claude_export.h>
#include <client/context/skill_library.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_test.h>

/**
 * @brief The rules kept for a corpus, with their headers.
 */

static void test_export_rules(void)
{
	struct sp_map *rules = sp_map_new();
	struct sp_map *files;

	sp_map_set(rules, "10-a.md", (void*)("---\nscope: global\n---\nBody A\n"));
	sp_map_set(rules, "20-b.md", (void*)("---\nscope: corpus so3\npaths: src/x, y\n---\nBody B"));
	sp_map_set(rules, "30-c.md", (void*)("---\nscope: corpus other\n---\nC"));
	sp_map_set(rules, "x.txt", (void*)("---\nscope: global\n---\nno"));
	sp_map_set(rules, "40-e.md", (void*)("---\nscope: global\n---\n"));
	sp_map_set(rules, "fam.md", (void*)("---\nscope: family Fx\n---\nF"));

	files = claude_export_export_rules(rules, sp_set_of("so3", "family:fx", NULL));

	SP_EXPECT_INT(sp_map_len(files), 3);
	SP_EXPECT_STR(sp_map_get(files, ".claude/rules/spear-a.md"), "# a\n\nBody A\n");
	SP_EXPECT_STR(sp_map_get(files, ".claude/rules/spear-b.md"),
		      "---\npaths:\n  - \"src/x\"\n  - \"y\"\n---\n\n# b\n\nBody B\n");
	SP_EXPECT_STR(sp_map_get(files, ".claude/rules/spear-fam.md"), "# fam\n\nF\n");
}

/**
 * @brief A skill's description is folded, cut and quoted.
 */

static void test_export_skills(void)
{
	struct skill *skill = skill_new();
	struct sp_vec *skills = sp_vec_new();
	struct sp_map *files;
	const char *want;

	skill->name = "sk";
	skill->scope = sp_strv_of("so3", NULL);
	skill->description = sp_cat("a  b\n c: \"q\" \\ ", sp_repeat("x", 400), NULL);
	skill->body = "\n body \n";
	sp_vec_push(skills, skill);

	files = claude_export_export_skills(skills, sp_set_of("so3", NULL));
	want = sp_cat("---\nname: sk\ndescription: \"a b c: \\\"q\\\" \\\\ ", sp_repeat("x", 286),
		      "…\"\n---\n\nbody\n", NULL);
	SP_EXPECT_STR(sp_map_get(files, ".claude/skills/sk/SKILL.md"), want);

	files = claude_export_export_skills(skills, sp_set_of("other", NULL));
	SP_EXPECT_INT(sp_map_len(files), 0);
}

/**
 * @brief The corpus, its federation and its families.
 */

static void test_corpus_names(void)
{
	sp_val *projects = sp_json_loads("{\"m\": {\"corpora\": [\"a\", \"b\"]}}");
	struct sp_set *names = claude_export_corpus_names(projects, "m",
							  sp_strv_of("f1", NULL));

	SP_EXPECT(sp_set_eq(names, sp_set_of("m", "a", "b", "family:f1", NULL)));
}

/**
 * @brief The archive lists back with tar, in path order, long names included.
 */

static void test_write_tar(void)
{
	struct sp_map *files = sp_map_new();
	const char *dir = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *tar = sp_path_join(dir, "x.tar", NULL);
	const char *long_name = sp_cat(".claude/skills/", sp_repeat("n", 120), "/SKILL.md", NULL);
	struct sp_proc_opts opts = { .capture_output = true, .text = true };
	struct sp_proc_result *r;
	FILE *out;

	sp_map_set(files, "b/two.md", (void*)("2\n"));
	sp_map_set(files, "a/one.md", (void*)("one\n"));
	sp_map_set(files, long_name, (void*)("long\n"));

	out = fopen(tar, "wb");
	SP_EXPECT(claude_export_write_tar(files, out) == 0);
	fclose(out);

	SP_EXPECT_INT(sp_fs_getsize(tar) % 10240, 0);
	r = sp_proc_run(sp_strv_of("tar", "-tf", tar, NULL), &opts);
	SP_EXPECT(r && r->returncode == 0);
	if (r)
		SP_EXPECT_STR(r->out, sp_fmt("%s\na/one.md\nb/two.md\n", long_name));

	r = sp_proc_run(sp_strv_of("tar", "-xOf", tar, "b/two.md", NULL), &opts);
	SP_EXPECT(r && sp_streq(r->out, "2\n"));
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
	SP_RUN(test_export_rules);
	SP_RUN(test_export_skills);
	SP_RUN(test_corpus_names);
	SP_RUN(test_write_tar);

	return sp_test_report();
}
