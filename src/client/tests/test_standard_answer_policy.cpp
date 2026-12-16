/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the deterministic lifecycle of one standard-bound turn. */

#include <common/sp_test.h>
#include <client/standard/standard_answer_policy.h>

/**
 * @brief Checks the key a tool call's arguments are deduplicated by.
 */

static void test_canonical_arguments(void)
{
	SP_EXPECT_STR(StandardAnswerPolicy::canonical_arguments(
			      sp_json_loads("{\"b\": 1, \"a\": [1, \"x\"]}")),
		      "{\"a\": [1, \"x\"], \"b\": 1}");
	SP_EXPECT_STR(StandardAnswerPolicy::canonical_arguments(NULL), "{}");
}

/**
 * @brief Checks that only a bound turn gets a policy.
 */

static void test_policy_for(void)
{
	StandardAnswerPolicy *p;

	SP_EXPECT(!standard_answer_policy_policy_for(NULL, "q", NULL, NULL));
	SP_EXPECT(!standard_answer_policy_policy_for(spv_dict(), "q", NULL, NULL));
	p = standard_answer_policy_policy_for(
		sp_json_loads("{\"standard_id\": \"EXAMPLE-STD-1.0\", \"revision\": 2024}"),
		"How is ACK managed?", NULL, NULL);
	SP_EXPECT_STR(p->standard_id, "EXAMPLE-STD-1.0");
	SP_EXPECT_STR(p->revision, "2024");
	SP_EXPECT(!p->conformance_turn);
	p = standard_answer_policy_policy_for(sp_json_loads("{\"standard_id\": \"X\"}"),
					      "does the code conform to rule 5.2-1?", NULL, NULL);
	SP_EXPECT(p->conformance_turn);
}

/**
 * @brief Walks one turn: the opening retrieval, a repeat dropped, a bounded answer.
 */

static void test_turn(void)
{
	StandardAnswerPolicy *p = standard_answer_policy_policy_for(
		sp_json_loads("{\"standard_id\": \"EXAMPLE-STD-1.0\", \"revision\": 2024}"),
		"How is ACK managed?", NULL, NULL);
	Injection *opening = p->opening();
	sp_val *trace;
	char *answer;

	SP_EXPECT_STR(opening->tool, "standard.search");
	SP_EXPECT_STR(sp_json_dumps(opening->arguments), "{\"query\": \"How is ACK managed?\"}");
	SP_EXPECT_STR(opening->origin, "OPENING_RETRIEVAL");
	SP_EXPECT(!p->opening());

	/* The bootstrap would repeat the opening call verbatim, so it is dropped. */

	SP_EXPECT(!p->answer_boundary("It works."));
	SP_EXPECT(p->bootstrap_fired);
	SP_EXPECT_STR(sp_join(",", p->suppressed), "ZERO_TOOL_BOOTSTRAP");

	SP_EXPECT(!p->observe_tool_result("standard.search", "not json",
							      NULL, NULL));
	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(sp_json_dumps(p->calls), "[{\"tool\": \"standard.search\", \"origin\": "
					       "\"MODEL\", \"empty_structure\": false}]");
	p->close_round(1);
	SP_EXPECT(!p->should_stop_for_exhaustion(""));

	answer = p->finalize("", NULL,
						 STANDARD_ANSWER_POLICY_STOPPED_BY_BUDGET);
	SP_EXPECT_STR(answer, "The retrieved normative evidence does not settle the question as "
			      "asked. Navigation stopped after 1 rounds of retrieval; 0 distinct "
			      "pieces of evidence were read in total.\n\nNo position, range or "
			      "width is inferred here beyond what the evidence states. Nothing "
			      "above is a guess.");

	trace = p->trace();
	SP_EXPECT_INT(spv_len(trace), 41);
	SP_EXPECT_INT(spv_get_int(trace, "model_tool_calls", -1), 1);
	SP_EXPECT_STR(spv_get_str(trace, "stopped_by"), "ROUND_BUDGET");
	SP_EXPECT_STR(sp_join(",", spv_keys(trace)),
		      "standard_id,revision,rounds,stopped_by,model_tool_calls,"
		      "opening_retrieval_calls,opening_retrieval_triggered,suppressed_injections,"
		      "zero_tool_bootstrap_calls,empty_structure_recovery_calls,"
		      "bootstrap_triggered,empty_structure_recovery_triggered,"
		      "exhaustion_triggered,pre_bootstrap_answer,pre_recovery_answer,"
		      "guard_replaced,guard_violations,conformance_guard_triggered,"
		      "unentitled_verdicts,clauses_read,conformance_turn,code_read,"
		      "code_tool_calls,code_identifiers,normative_precedence_triggered,"
		      "ungrounded_requirements,provenance_guard_triggered,fabricated_source_ids,"
		      "fabricated_urls,fabricated_paths,removed_spans,claims_guard_triggered,"
		      "claim_findings,repair_attempted,repair_accepted,repair_outcome,"
		      "diagram_cells,evidence_progress_by_round,consecutive_no_progress,"
		      "raw_answer,evidence_guarded_answer");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_canonical_arguments);
	SP_RUN(test_policy_for);
	SP_RUN(test_turn);

	return sp_test_report();
}
