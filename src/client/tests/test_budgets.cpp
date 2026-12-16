/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the hierarchical budget accounting. */

#include <client/runtime/budgets.h>
#include <common/sp_test.h>

/**
 * @brief Charges, refusals, child allocations and the snapshot they leave.
 */

static void test_ledger(void)
{
	BudgetManager *m = BudgetManager::from_legacy("main", 2, 3, 100);
	Map *limits = Map::create();
	BudgetManager *child;

	SP_EXPECT_INT(m->consume(BUDGET_KIND_TOOL_CALLS, 2, false), 0);
	SP_EXPECT_INT(m->consume(BUDGET_KIND_TOOL_CALLS, 2, false), -1);
	SP_EXPECT(sp_err_is(&BudgetExceeded));
	SP_EXPECT_STR(sp_err_msg(), "main tool_calls budget exhausted");
	sp_err_clear();

	limits->set("model_turns", BudgetLimit::create(1, false));
	child = m->allocate_child("c1", "explorer", limits);
	SP_EXPECT(child != NULL);

	limits = Map::create();
	limits->set("tool_calls", BudgetLimit::create(5, false));
	SP_EXPECT(m->allocate_child("c2", "x", limits) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "main tool_calls budget exhausted");
	sp_err_clear();

	SP_EXPECT_INT(child->consume(BUDGET_KIND_MODEL_TURNS, 1, false), 0);
	SP_EXPECT_STR(sp_json_dumps_ex(m->to_val(), SP_JSON_SORT_KEYS, -1),
		      "{\"approximate\": [], \"children\": {\"c1\": {\"approximate\": [], "
		      "\"children\": {}, \"component\": \"explorer\", \"consumed\": "
		      "{\"model_turns\": 1}, \"limits\": {\"model_turns\": {\"amount\": 1, "
		      "\"approximate\": false}}, \"schema_version\": 1}}, \"component\": \"main\", "
		      "\"consumed\": {\"child_agent_calls\": 2, \"child_model_turns\": 1, "
		      "\"tool_calls\": 2}, \"limits\": {\"input_tokens\": {\"amount\": 100, "
		      "\"approximate\": true}, \"model_turns\": {\"amount\": 6, \"approximate\": "
		      "false}, \"primary_model_calls\": {\"amount\": 6, \"approximate\": false}, "
		      "\"tool_calls\": {\"amount\": 3, \"approximate\": false}}, "
		      "\"schema_version\": 1}");
	SP_EXPECT_INT(spv_as_int(m->remaining(BUDGET_KIND_TOOL_CALLS), -1), 1);
	SP_EXPECT(m->remaining(BUDGET_KIND_OUTPUT_TOKENS) == NULL);

	m->refund(BUDGET_KIND_TOOL_CALLS, 5);
	SP_EXPECT_INT(spv_get_int(m->consumed, "tool_calls", -1), 0);
}

/**
 * @brief A malformed snapshot is refused with the wording of each fault.
 */

static void test_from_val(void)
{
	static const char *const cases[][2] = {
		{ "{\"schema_version\": 2}", "unsupported or malformed budget snapshot" },
		{ "{\"schema_version\": 1}", "malformed budget snapshot: 'component'" },
		{ "{\"schema_version\": 1, \"component\": \"a\", \"limits\": "
		  "{\"bogus\": {\"amount\": 1}}}",
		  "malformed budget snapshot: 'bogus' is not a valid BudgetKind" },
		{ "{\"schema_version\": 1, \"component\": \"a\", \"limits\": {\"tool_calls\": {}}}",
		  "malformed budget snapshot: 'amount'" },
		{ "{\"schema_version\": 1, \"component\": \"a\", \"consumed\": {\"tool_calls\": \"x\"}}",
		  "malformed budget snapshot: invalid literal for int() with base 10: 'x'" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(BudgetManager::from_val(sp_json_loads(cases[i][0])) == NULL);
		SP_EXPECT(sp_err_is(&BudgetError));
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_ledger);
	SP_RUN(test_from_val);

	return sp_test_report();
}
