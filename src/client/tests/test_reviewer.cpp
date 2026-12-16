/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of review findings, stored review results, the review policy and requests. */

#include <client/context/context_engine.h>
#include <client/evidence/diff_evidence.h>
#include <client/runtime/reviewer.h>
#include <common/sp_test.h>
#include <client/task/working_state.h>

/**
 * @brief A finding needs a description and a confidence in [0, 1].
 */

static void test_finding(void)
{
	SP_EXPECT(ReviewFinding::create(FINDING_SEVERITY_LOW, FINDING_CATEGORY_TEST_GAP, "  ", NULL,
				     NULL, NULL, NULL, 0.5, false, NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "review finding description cannot be empty");
	sp_err_clear();

	SP_EXPECT(ReviewFinding::create(FINDING_SEVERITY_LOW, FINDING_CATEGORY_TEST_GAP, "d", NULL,
				     NULL, NULL, NULL, 1.5, false, NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "review finding confidence must be between zero and one");
	sp_err_clear();
}

/**
 * @brief A stored result is refused with the wording of each fault.
 */

static void test_from_val(void)
{
	static const char base[] =
		"\"review_id\": \"r\", \"parent_task_id\": \"p\", \"child_task_id\": \"c\", "
		"\"child_session_id\": null, \"deduplication_key\": \"k\", "
		"\"mutation_generation\": 1, \"verdict\": \"accept\"";
	const char *cases[][2] = {
		{ "{}", "'status'" },
		{ "{\"status\": \"x\"}", "'x' is not a valid ReviewExecutionStatus" },
		{ "{\"status\": \"completed\", \"verdict\": \"maybe\"}",
		  "'maybe' is not a valid ReviewVerdict" },
		{ "{\"status\": \"completed\", \"verdict\": \"accept\", \"blocking_findings\": "
		  "[{\"category\": \"test_gap\"}]}", "'description'" },
		{ "{\"status\": \"completed\", \"verdict\": \"accept\", \"blocking_findings\": "
		  "[{\"category\": \"nah\", \"description\": \"d\"}]}",
		  "'nah' is not a valid FindingCategory" },
		{ "{\"status\": \"completed\", \"verdict\": \"accept\", \"blocking_findings\": "
		  "[{\"category\": \"test_gap\", \"description\": \"d\", \"confidence\": \"hi\"}]}",
		  "could not convert string to float: 'hi'" },
		{ "{\"status\": \"completed\", \"verdict\": \"accept\", \"blocking_findings\": \"ab\"}",
		  "review finding must be an object" },
		{ sp_fmt("{%s, \"status\": \"completed\", \"confidence\": 0.5, \"extra\": 1}", base),
		  "ReviewResult.__init__() got an unexpected keyword argument 'extra'" },
		{ sp_fmt("{%s, \"status\": \"completed\"}", base),
		  "ReviewResult.__init__() missing 1 required positional argument: 'confidence'" },
	};
	ReviewResult *r;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT(ReviewResult::from_val(sp_json_loads(cases[i][0])) == NULL);
		SP_EXPECT_STR(sp_err_msg(), cases[i][1]);
		sp_err_clear();
	}

	r = ReviewResult::from_val(sp_json_loads(sp_fmt(
		"{%s, \"status\": \"completed\", \"confidence\": 0.5, \"blocking_findings\": "
		"[{\"severity\": \"HIGH\", \"category\": \"Test_Gap\", \"description\": \"d\", "
		"\"blocking\": false, \"affected_path\": \"\", \"confidence\": 1}], "
		"\"recommended_repairs\": [\"fix\", \" \"]}", base)));
	SP_EXPECT(r != NULL);
	SP_EXPECT_STR(r->repair_context_item()->content,
		      "Independent review feedback (structured; no reviewer transcript):\n"
		      "{\"blocking_findings\": [{\"affected_path\": null, \"blocking\": true, "
		      "\"category\": \"test_gap\", \"confidence\": 1.0, \"description\": \"d\", "
		      "\"evidence_reference\": null, \"requirement_reference\": null, "
		      "\"severity\": \"high\", \"suggested_remediation\": null, \"symbol\": null}], "
		      "\"evidence_references\": [], \"mutation_generation\": 1, "
		      "\"recommended_repairs\": [\"fix\"], \"review_id\": \"r\", "
		      "\"verdict\": \"accept\"}");
}

/**
 * @brief Only a consequential mutation is reviewed.
 */

static void test_policy(void)
{
	WorkingState *state = WorkingState::start("t", "o", NULL, NULL);
	ReviewPolicy *p = ReviewPolicy::create();

	SP_EXPECT_STR(p->decide(state)->reason, "no grounded mutation");
	state->mutation_generation = 1;
	Set::add(state->modified_files, "README.md");
	SP_EXPECT_STR(p->decide(state)->reason,
		      "trivial non-code single-file mutation");
	state->modified_files = Set::of("src/X.RS", NULL);
	SP_EXPECT_STR(p->decide(state)->reason, "mutating coding/risk-bearing task");
}

/**
 * @brief Requests list each changed file once and refuse what cannot be reviewed.
 */

static void test_request(void)
{
	struct review_request_opts opts = REVIEW_REQUEST_OPTS_DEFAULT;
	DiffEvidence *diff = DiffEvidence::create("git", NULL, "", 0, false);
	ReviewRequest *req;

	opts.modified_files = Strv::of("a", "b", NULL);
	opts.created_files = Strv::of("b", "c", NULL);
	req = ReviewRequest::create("p", "o", 2, diff, &opts);
	SP_EXPECT_STR(sp_join(",", req->changed_files()), "a,b,c");
	SP_EXPECT_STR(req->deduplication_key, "review_generation_2");
	SP_EXPECT_STR(req->verification_status, "unverified");

	SP_EXPECT(ReviewRequest::create("", "o", 0, diff, NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "review requires parent task and objective");
	sp_err_clear();
	SP_EXPECT(ReviewRequest::create("p", "o", -1, diff, NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "review mutation generation cannot be negative");
	sp_err_clear();
	opts = (struct review_request_opts)REVIEW_REQUEST_OPTS_DEFAULT;
	opts.max_tool_calls = 0;
	SP_EXPECT(ReviewRequest::create("p", "o", 0, diff, &opts) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "review budgets must be positive");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_finding);
	SP_RUN(test_from_val);
	SP_RUN(test_policy);
	SP_RUN(test_request);

	return sp_test_report();
}
