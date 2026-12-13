/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the skill gate bench's policies. The expected values are the
 * reference output on the same skills and rows.
 */

#include <common/sp_test.h>

#include <client/context/skill_library.h>
#include <client/eval/skill_gate/skill_gate_bench.h>

/**
 * @brief Builds a skill with an optional triggers line.
 *
 * @param name      Skill name.
 * @param triggers  Value of its "triggers" key; NULL for none.
 * @return The skill.
 */

static struct skill *make_skill(const char *name, const char *triggers)
{
	struct skill *skill = SP_NEW(struct skill);

	skill->name = name;
	skill->extra = sp_map_new();

	if (triggers)
		sp_map_set(skill->extra, "triggers", (void *)triggers);

	return skill;
}

/**
 * @brief Gives the three skills of the tests.
 *
 * @return struct skill *: a with two triggers, b with none, c with one.
 */

static struct sp_vec *library(void)
{
	struct sp_vec *skills = sp_vec_new();

	sp_vec_push(skills, make_skill("a", "[ 'make-test', \"ctest\" , ]"));
	sp_vec_push(skills, make_skill("b", NULL));
	sp_vec_push(skills, make_skill("c", "yocto"));

	return skills;
}

/**
 * @brief Gives one selection row over the three skills.
 *
 * @param phase     Phase of the row.
 * @param eligible  Eligible skill ids.
 * @return The row.
 */

static sp_val *make_row(const char *phase, sp_val *eligible)
{
	return spv_dict_of(
		"case",
		spv_dict_of("id", spv_str("k1"), "request", spv_str("use ctest please"), "relevant",
			    spv_list_of(2, spv_str("skill:a"), spv_str("skill:x")), "irrelevant",
			    spv_list_of(1, spv_str("skill:b")), NULL),
		"phase", spv_str(phase), "eligible", eligible, "distance",
		spv_dict_of("skill:a", spv_float(0.7), "skill:b", spv_float(0.5), "skill:c",
			    spv_float(0.6), NULL),
		"nearest", spv_list_of(3, spv_str("skill:b"), spv_str("skill:c"), spv_str("skill:a")),
		NULL);
}

/**
 * @brief Triggers are read from the unknown key and matched as whole terms.
 */

static void test_triggers(void)
{
	struct sp_vec *skills = library();

	SP_EXPECT_STR(sp_join(",", skill_gate_bench_triggers(static_cast<const struct skill*>(skills->items[0]))), "make-test,ctest");
	SP_EXPECT_INT((int64_t)skill_gate_bench_triggers(static_cast<const struct skill*>(skills->items[1]))->len, 0);
	SP_EXPECT_STR(sp_join(",", skill_gate_bench_triggers(static_cast<const struct skill*>(skills->items[2]))), "yocto");
	SP_EXPECT(skill_gate_bench_triggered(static_cast<const struct skill*>(skills->items[0]), "Run make-test now"));
	SP_EXPECT(!skill_gate_bench_triggered(static_cast<const struct skill*>(skills->items[0]), "run make-tests"));
	SP_EXPECT(skill_gate_bench_triggered(static_cast<const struct skill*>(skills->items[0]), "use CTest"));
	SP_EXPECT(!skill_gate_bench_triggered(static_cast<const struct skill*>(skills->items[2]), "non-yocto build"));
}

/**
 * @brief Each policy chooses among the eligible skills, nearest first.
 */

static void test_choose(void)
{
	struct sp_vec *skills = library();
	sp_val *row = make_row("plan", spv_list_of(3, spv_str("skill:b"), spv_str("skill:a"),
						   spv_str("skill:c")));

	SP_EXPECT_STR(sp_join(",", skill_gate_bench_choose(row, "all", skills, NULL, spv_int(2))),
		      "skill:b,skill:c");
	SP_EXPECT_STR(sp_join(",", skill_gate_bench_choose(row, "all", skills, NULL, NULL)),
		      "skill:b,skill:c,skill:a");
	SP_EXPECT_STR(sp_join(",", skill_gate_bench_choose(row, "metadata", skills,
							   spv_float(0.55), NULL)),
		      "skill:b,skill:a");
	SP_EXPECT_STR(sp_join(",", skill_gate_bench_choose(row, "current", skills,
							   spv_float(0.65), NULL)),
		      "skill:b,skill:c");
	SP_EXPECT_STR(sp_join(",", skill_gate_bench_choose(row, "current", skills,
							   spv_float(0.65), spv_int(1))),
		      "skill:b");
}

/**
 * @brief The tally counts only eligible labels and reports each mistake.
 */

static void test_tally(void)
{
	struct sp_vec *skills = library(), *picks = sp_vec_new();
	sp_val *first = make_row("plan", spv_list_of(3, spv_str("skill:b"), spv_str("skill:a"),
						     spv_str("skill:c")));
	sp_val *second = make_row("act", spv_list_of(1, spv_str("skill:a")));

	sp_vec_push(picks, skill_gate_bench_choose(first, "current", skills, spv_float(0.65), NULL));
	sp_vec_push(picks, sp_strv_of("skill:a", NULL));
	SP_EXPECT_STR(
		sp_json_dumps_ex(skill_gate_bench_tally(
					 spv_list_of(2, first, second), picks,
					 spv_dict_of("skill:a", spv_int(10), "skill:b", spv_int(4),
						     "skill:c", spv_int(7), NULL)),
				 SP_JSON_SORT_KEYS, -1),
		"{\"average\": 1.5, \"false_exclusions\": 1, \"false_inclusions\": 1, \"maximum\": 2, "
		"\"mistakes\": [\"k1/plan: included skill:b\", \"k1/plan: missed skill:a\"], "
		"\"precision\": 0.5, \"recall\": 0.5, \"tokens\": 10.5}");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_triggers);
	SP_RUN(test_choose);
	SP_RUN(test_tally);

	return sp_test_report();
}
