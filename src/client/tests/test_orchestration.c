/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the exploration gate and of exploration reports. */

#include <client/context/context_engine.h>
#include <client/runtime/orchestration.h>
#include <common/sp_test.h>

/**
 * @brief Repository-scale wording explores; a named file or a prior report does not.
 */

static void test_policy(void)
{
	static const char *const cases[][2] = {
		{ "Where is the router implemented?", "repository-scale discovery requested" },
		{ "describe the codebase", "repository-scale discovery requested" },
		{ "edit a.rs", "target file already known" },
		{ "hello", "task does not require repository-scale discovery" },
		{ "Find the call-chain", "repository-scale discovery requested" },
	};
	struct exploration_policy *p = exploration_policy_new();
	struct exploration_decision *d;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		d = exploration_policy_decide(p, cases[i][0], NULL, NULL);
		SP_EXPECT_STR(d->reason, cases[i][1]);
	}

	d = exploration_policy_decide(p, "codebase", NULL, spv_list_of(1, spv_dict()));
	SP_EXPECT_STR(d->reason, "completed exploration already available");
}

/**
 * @brief A stored report is refused with the wording of each fault.
 */

static void test_from_val(void)
{
	static const char *const cases[][2] = {
		{ "{}", "'status'" },
		{ "{\"status\": \"nope\"}", "'nope' is not a valid ExplorationStatus" },
		{ "{\"status\": \"partial\", \"x\": 1}",
		  "ExplorationReport.__init__() got an unexpected keyword argument 'x'" },
		{ "{\"status\": \"partial\"}",
		  "ExplorationReport.__init__() missing 6 required positional arguments: "
		  "'exploration_id', 'parent_task_id', 'child_task_id', 'child_session_id', "
		  "'deduplication_key', and 'summary'" },
		{ "{\"status\": \"partial\", \"exploration_id\": \"e\", \"parent_task_id\": \"p\", "
		  "\"child_task_id\": \"c\", \"child_session_id\": null, \"deduplication_key\": \"k\"}",
		  "ExplorationReport.__init__() missing 1 required positional argument: 'summary'" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(exploration_report_from_val(sp_json_loads(cases[i][0])) == NULL);
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}
}

/**
 * @brief The report reaches the parent as sorted JSON labelled as evidence.
 */

static void test_context_item(void)
{
	struct exploration_report *r = exploration_report_new("e", "p", "c", NULL, "k",
							      EXPLORATION_STATUS_PARTIAL, "sum");
	struct context_item *item;

	r->key_findings = sp_strv_of("\xC3\xA9", NULL);
	item = exploration_report_context_item(r);
	SP_EXPECT_STR(item->item_id, "exploration:e");
	SP_EXPECT_STR(item->source, "explorer:e");
	SP_EXPECT_STR(item->content,
		      "Explorer report (structured evidence, not task truth):\n{\"architecture\": "
		      "[], \"call_chains\": [], \"entry_points\": [], \"evidence_references\": [], "
		      "\"files_inspected\": [], \"key_findings\": [\"\xC3\xA9\"], "
		      "\"relevant_files\": [], \"status\": \"partial\", \"summary\": \"sum\", "
		      "\"symbols\": [], \"tests\": [], \"unanswered_questions\": [], "
		      "\"uncertainties\": []}");
	SP_EXPECT(exploration_report_from_val(exploration_report_to_val(r)) != NULL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_policy);
	SP_RUN(test_from_val);
	SP_RUN(test_context_item);

	return sp_test_report();
}
