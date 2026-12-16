/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the deterministic planning policy. */

#include <client/runtime/planning.h>
#include <common/sp_test.h>

/**
 * @brief Wording, criteria, exploration and named files decide the plan.
 */

static void test_decide(void)
{
	static const char *const cases[][2] = {
		{ "Refactor the parser", "ordered multi-step task" },
		{ "fix bug in src/main.c please", "simple known-location task" },
		{ "Explain this", "no deterministic planning trigger" },
		{ "build it and then test", "ordered multi-step task" },
		{ "Implement X and add a test", "ordered multi-step task" },
		{ "MULTI-FILE change", "ordered multi-step task" },
		{ "multifile", "ordered multi-step task" },
		{ "look at \xC3\xA9moji.txt:", "simple known-location task" },
	};
	PlanningPolicy *p = PlanningPolicy::create();
	struct planning_decision *d;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		d = p->decide(cases[i][0], NULL, false, NULL);
		SP_EXPECT_STR(d->reason, cases[i][1]);
		SP_EXPECT(d->should_plan == sp_startswith(cases[i][1], "ordered"));
	}

	d = p->decide("x", Strv::of("a", "b", NULL), false, NULL);
	SP_EXPECT_STR(d->reason, "multiple acceptance criteria");
	d = p->decide("x", NULL, true, NULL);
	SP_EXPECT_STR(d->reason, "exploration-dependent task");
	d = p->decide("x", NULL, false, Strv::of("a", NULL));
	SP_EXPECT_STR(d->reason, "simple known-location task");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_decide);

	return sp_test_report();
}
