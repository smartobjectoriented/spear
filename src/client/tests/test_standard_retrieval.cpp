/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the lexical retrieval's tokenizer, policy identity and result records. */

#include <common/sp_test.h>
#include <client/standard/standard_retrieval.h>

/**
 * @brief Checks how text is split into index terms.
 */

static void test_tokenize(void)
{
	SP_EXPECT_STR(sp_join("|", standard_retrieval_tokenize(
					   "Hello World foo.bar-baz_qux/2 x--y CAF\xc3\x89 \xc2\xa7"
					   "3")),
		      "hello|world|foo.bar-baz_qux/2|x|y|caf|3");
	SP_EXPECT_INT(standard_retrieval_tokenize(NULL)->len, 0);
}

/**
 * @brief Checks that the default policy hashes as the reference does.
 */

static void test_policy_fingerprint(void)
{
	SP_EXPECT_STR(standard_retrieval_policy_fingerprint(standard_retrieval_policy_new()),
		      "70694ee86bddc80df2c549c0f6ad0a5b12bec10aaa3003ff39fd7aebd27418f2");
}

/**
 * @brief Checks the record of one hit, key order included.
 */

static void test_result_to_val(void)
{
	struct standard_search_result *r = standard_search_result_new();

	r->source_id = "s";
	r->standard_id = "S";
	r->revision = "R";
	r->page = 3;
	sp_strv_push(r->heading_path, "a");
	r->content_type = "TABLE";
	r->modality = "NONE";
	r->snippet = "snip";
	r->score = 1.5;
	r->rank = 1;
	SP_EXPECT_STR(sp_json_dumps(standard_search_result_to_val(r)),
		      "{\"source_id\": \"s\", \"standard_id\": \"S\", \"revision\": \"R\", "
		      "\"section\": null, \"page\": 3, \"heading_path\": [\"a\"], "
		      "\"content_type\": \"TABLE\", \"modality\": \"NONE\", \"snippet\": \"snip\", "
		      "\"score\": 1.5, \"lexical_score\": null, \"vector_score\": null, "
		      "\"rank\": 1, \"lexical_rank\": null, \"vector_rank\": null, "
		      "\"fused_rank\": null, \"match_reason\": \"lexical\", "
		      "\"exact_section_match\": false, \"exact_term_match\": false, "
		      "\"parent_source_id\": null, \"referenced_from\": null, "
		      "\"cross_reference_relation\": null}");
}

/**
 * @brief Checks that a blank query and a bad limit are refused before any store access.
 */

static void test_refusals(void)
{
	struct standard_retrieval *r = standard_retrieval_new(NULL, NULL, NULL);
	struct standard_retrieval_search_opts opts = { 0 };

	SP_EXPECT(!standard_retrieval_search(r, "S", "R", "  ", NULL));
	SP_EXPECT_STR(sp_err_msg(), "standard search query must not be empty");
	sp_err_clear();
	opts.limit = spv_int(21);
	SP_EXPECT(!standard_retrieval_search(r, "S", "R", "x", &opts));
	SP_EXPECT_STR(sp_err_msg(), "invalid standard retrieval limit or mode");
	sp_err_clear();
	opts.limit = NULL;
	opts.mode = "fuzzy";
	SP_EXPECT(!standard_retrieval_search(r, "S", "R", "x", &opts));
	SP_EXPECT(sp_err_is(&ValueError));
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
	SP_RUN(test_tokenize);
	SP_RUN(test_policy_fingerprint);
	SP_RUN(test_result_to_val);
	SP_RUN(test_refusals);

	return sp_test_report();
}
