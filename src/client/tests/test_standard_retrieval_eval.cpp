/* SPDX-License-Identifier: Apache-2.0 */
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

static struct standard_retrieval_evaluation_report *report(void)
{
	struct standard_retrieval_metrics *m = SP_NEW(struct standard_retrieval_metrics);
	struct standard_retrieval_evaluation_report *r =
		SP_NEW(struct standard_retrieval_evaluation_report);
	struct sp_map *category = sp_map_new();

	*m = (struct standard_retrieval_metrics){ 2, 0.5, 1.0, 1.0, 0.75, 0.0, 1.25, 2.0 };
	r->modes = sp_map_new();
	sp_map_set(r->modes, "lexical", m);
	sp_map_set(r->modes, "hybrid", m);
	sp_map_set(category, "lexical", m);
	r->by_category = sp_map_new();
	sp_map_set(r->by_category, "structural", category);
	r->retrieval_policy = standard_retrieval_policy_to_val(standard_retrieval_policy_new());

	return r;
}

/**
 * @brief Checks the text and the JSON forms against the reference.
 */

static void test_report(void)
{
	struct standard_retrieval_evaluation_report *r = report();
	char *json = standard_retrieval_evaluation_report_to_json(r);

	SP_EXPECT_STR(standard_retrieval_evaluation_report_to_text(r),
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
	SP_EXPECT(!standard_retrieval_eval_evaluate_retrieval(NULL, sp_vec_new(), NULL));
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
