/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the label-based retrieval evaluation's report. */

#include <common/sp_hash.h>
#include <common/sp_test.h>
#include <client/standard/standard_retrieval.h>
#include <client/standard/standard_retrieval_eval.h>

/**
 * @brief Gives a report holding the same metrics in two modes and one category.
 *
 * @return The report.
 */

static StandardRetrievalEvaluationReport *report(void)
{
	StandardRetrievalMetrics *m = SP_NEW(StandardRetrievalMetrics);
	StandardRetrievalEvaluationReport *r =
		SP_NEW(StandardRetrievalEvaluationReport);
	Map *category = Map::create();

	*m = (StandardRetrievalMetrics){ 2, 0.5, 1.0, 1.0, 0.75, 0.0, 1.25, 2.0 };
	r->modes = Map::create();
	r->modes->set("lexical", m);
	r->modes->set("hybrid", m);
	category->set("lexical", m);
	r->by_category = Map::create();
	r->by_category->set("structural", category);
	r->retrieval_policy = (StandardRetrievalPolicy::create())->to_val();

	return r;
}

/**
 * @brief Checks the text and the JSON forms against the reference.
 */

static void test_report(void)
{
	StandardRetrievalEvaluationReport *r = report();
	char *json = r->to_json();

	SP_EXPECT_STR(r->to_text(),
		      "lexical: R@1=0.500 R@3=1.000 R@5=1.000 MRR=0.750 exact-section=0.000\n"
		      "hybrid: R@1=0.500 R@3=1.000 R@5=1.000 MRR=0.750 exact-section=0.000");
	SP_EXPECT_STR(sp_sha256_hex(json),
		      "54779bbeeb4faf277c6a2ca72622bfbc97bffe6ce11b9ffc5bb2e0b0f6d604a0");
}

/**
 * @brief Checks that an evaluation needs labelled items.
 */

static void test_requires_items(void)
{
	SP_EXPECT(!standard_retrieval_eval_evaluate_retrieval(NULL, Vec::create(), NULL));
	SP_EXPECT_STR(sp_err_msg(), "retrieval evaluation requires labeled items");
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
	SP_RUN(test_report);
	SP_RUN(test_requires_items);

	return sp_test_report();
}
