/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks the reading of rule headers and the scopes given to skills. */

#include <common/sp_test.h>

#include <client/context/context_sources.h>

/**
 * @brief Joins a scope for comparison.
 *
 * @param scope  Scope.
 * @return Its items joined by "|".
 */

static char *joined(const Strv *scope)
{
	return sp_join("|", scope);
}

/**
 * @brief Checks the header fields of rule files.
 */

static void test_parse_rule(void)
{
	struct context_sources_parse_rule_result *r = context_sources_parse_rule(
		"---\nscope: family Embedded, Linux\ntasks: Implementation, general\n"
		"paths: doc/**, src/x.c\npriority: 70\nid: doc-build\n---\nBody text\n");

	SP_EXPECT_STR(joined(r->scope), "projects|family:embedded|family:linux");
	SP_EXPECT_INT(Set::len(r->tasks), 2);
	SP_EXPECT(Set::has(r->tasks, "implementation"));
	SP_EXPECT_STR(joined(r->paths), "doc/**|src/x.c");
	SP_EXPECT_INT(spv_as_int(r->priority, -1), 70);
	SP_EXPECT_STR(r->rule_id, "doc-build");
	SP_EXPECT_STR(r->body, "Body text");

	r = context_sources_parse_rule("---\nscope: corpus a b\ntasks: foo, mixed\n---\n");
	SP_EXPECT_STR(joined(r->scope), "nowhere|unknown task classes: foo");
	SP_EXPECT_STR(r->body, "");

	r = context_sources_parse_rule("no header here  ");
	SP_EXPECT_STR(joined(r->scope), "nowhere|" CONTEXT_SOURCES_NO_SCOPE);
	SP_EXPECT(r->tasks == NULL);
	SP_EXPECT_STR(r->body, "no header here");

	r = context_sources_parse_rule("---\nscope: global extra\npriority: x\n---\nB");
	SP_EXPECT_STR(joined(r->scope), "nowhere|its scope header cannot be read");
	SP_EXPECT(r->priority == NULL);
	SP_EXPECT_STR(r->body, "B");
}

/**
 * @brief Checks the scopes given to skills.
 */

static void test_skill_candidates(void)
{
	Vec *skills = Vec::create();
	struct context_sources_skill_entry a = { "a", "A", NULL };
	struct context_sources_skill_entry b = { "b", "B", Strv::of("p", "any", NULL) };
	struct context_sources_skill_entry c = { "c", "C", Strv::of("p", "q", NULL) };
	Vec *found;

	skills->push(&a);
	skills->push(&b);
	skills->push(&c);
	found = context_sources_skill_candidates(skills);
	SP_EXPECT_STR(joined(SP_VEC_AT(struct candidate, found, 0)->scope),
		      "nowhere|" CONTEXT_SOURCES_NO_SCOPE);
	SP_EXPECT_STR(joined(SP_VEC_AT(struct candidate, found, 1)->scope), "generic");
	SP_EXPECT_STR(joined(SP_VEC_AT(struct candidate, found, 2)->scope), "projects|p|q");
	SP_EXPECT_STR(SP_VEC_AT(struct candidate, found, 2)->source_id, "skills/c");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_parse_rule);
	SP_RUN(test_skill_candidates);

	return sp_test_report();
}
