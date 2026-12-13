/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the operator review of extracted units: the expected values are
 * those of the reference implementation on the same inputs.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/standard/standard_review.h>

/**
 * @brief Writes a value as sorted JSON, the form the expected values are kept in.
 *
 * @param v  Value.
 * @return The JSON text.
 */

static char *js(const sp_val *v)
{
	return sp_json_dumps_ex(v, SP_JSON_SORT_KEYS | SP_JSON_UNICODE, -1);
}

/**
 * @brief Builds a review of three rows, with no store behind it.
 *
 * @return The review.
 */

static struct standard_review *sample_review(void)
{
	sp_val *document = sp_json_loads(
		"{\"rows\": [{\"source_id\": \"u1\", \"page\": 3, \"candidate_section\": \"4.1\", "
		"\"content_type\": \"PROSE\", \"layout_kind\": \"PROSE\", \"reason\": \"heading\", "
		"\"warnings\": [\"w1\"], \"review_verdict\": \"PASS\", \"review_note\": \"ok\"}, "
		"{\"source_id\": \"u2\", \"candidate_source_id\": \"c2\", \"reason\": \"table\", "
		"\"automated_verdict\": \"ACCEPTABLE_WARNING\", \"human_verdict\": \"FAIL\", "
		"\"review_status\": \"FAIL\", \"reviewed_at\": \"t\", \"reviewed_by\": \"bob\"}, "
		"{\"source_id\": \"u3\", \"reason\": \"heading\"}]}");

	return standard_review_new(NULL, "S", "1", document, "/x/review.json", "ann");
}

/**
 * @brief The verdict sets and the reviewer taken from the environment.
 */

static void test_constants(void)
{
	SP_EXPECT_STR(sp_join(",", standard_review_human_verdicts()),
		      "PASS,ACCEPTABLE_WARNING,FAIL,NEEDS_FOLLOWUP");
	SP_EXPECT_STR(sp_join(",", standard_review_blocking_verdicts()), "FAIL,NEEDS_FOLLOWUP");
	sp_env_set("SPEAR_OPERATOR", "  op  ");
	SP_EXPECT_STR(standard_review_default_reviewer(), "op");
	sp_env_set("SPEAR_OPERATOR", "  ");
	sp_env_set("USER", "u1");
	SP_EXPECT_STR(standard_review_default_reviewer(), "u1");
}

/**
 * @brief Rows, selection, verdicts and the approval gate.
 */

static void test_review(void)
{
	struct standard_review *review = sample_review();
	struct sp_vec *items = standard_review_items(review);
	struct review_item *item;

	SP_EXPECT_INT(items->len, 3);
	SP_EXPECT_STR(((struct review_item *)items->items[1])->source_id, "c2");
	SP_EXPECT(!review_item_reviewed(static_cast<const struct review_item*>(items->items[0])));
	SP_EXPECT(review_item_reviewed(static_cast<const struct review_item*>(items->items[1])));
	SP_EXPECT_STR(js(standard_review_select(review, false, false, NULL)), "[0, 1, 2]");
	SP_EXPECT_STR(js(standard_review_select(review, true, false, NULL)), "[0, 2]");
	SP_EXPECT_STR(js(standard_review_select(review, false, true, NULL)), "[1]");
	SP_EXPECT_STR(js(standard_review_select(review, false, false, "heading")), "[0, 2]");
	SP_EXPECT_STR(sp_join(",", standard_review_strata(review)), "heading,table");
	SP_EXPECT_INT(standard_review_resume_at(review, sp_json_loads("[1, 0, 2]")), 1);
	SP_EXPECT_INT(standard_review_resume_at(review, sp_json_loads("[1]")), 0);
	SP_EXPECT_STR(js(standard_review_summary(review)),
		      "{\"ACCEPTABLE_WARNING\": 0, \"FAIL\": 1, \"NEEDS_FOLLOWUP\": 0, "
		      "\"PASS\": 0, \"TOTAL\": 3, \"UNREVIEWED\": 2}");
	SP_EXPECT(!standard_review_is_complete(review));
	SP_EXPECT_STR(js(standard_review_blocking(review)), "{\"FAIL\": 1}");
	SP_EXPECT_STR(standard_review_approval_state(review), "REVIEW_INCOMPLETE");

	item = standard_review_record(review, 0, "PASS");
	SP_EXPECT_STR(item->automated_verdict, "PASS");
	SP_EXPECT_STR(item->automated_note, "ok");
	SP_EXPECT_STR(item->review_status, "PASS");
	SP_EXPECT_STR(item->reviewed_by, "ann");
	standard_review_record(review, 2, "NEEDS_FOLLOWUP");
	SP_EXPECT_STR(js(standard_review_summary(review)),
		      "{\"ACCEPTABLE_WARNING\": 0, \"FAIL\": 1, \"NEEDS_FOLLOWUP\": 1, "
		      "\"PASS\": 1, \"TOTAL\": 3, \"UNREVIEWED\": 0}");
	SP_EXPECT(standard_review_is_complete(review));
	SP_EXPECT_STR(js(standard_review_blocking(review)),
		      "{\"FAIL\": 1, \"NEEDS_FOLLOWUP\": 1}");
	SP_EXPECT_STR(standard_review_approval_state(review), "APPROVAL_BLOCKED");
	standard_review_record(review, 1, "PASS");
	standard_review_record(review, 2, "PASS");
	SP_EXPECT_STR(standard_review_approval_state(review), "ELIGIBLE_FOR_APPROVAL");

	item = standard_review_clear(review, 0);
	SP_EXPECT_STR(item->review_status, "UNREVIEWED");
	SP_EXPECT(!review_item_reviewed(item));
	SP_EXPECT(item->human_verdict == NULL);
	SP_EXPECT_STR(standard_review_approval_state(review), "REVIEW_INCOMPLETE");

	SP_EXPECT(standard_review_record(review, 0, "MAYBE") == NULL);
	SP_EXPECT_STR(sp_err_msg(), "unknown human verdict: MAYBE");
	sp_err_clear();
}

/**
 * @brief A revision with no review file is reported, not raised.
 */

static void test_main_unavailable(void)
{
	char *root = sp_fs_mkdtemp("standard-review-", NULL, NULL);
	char *path = sp_path_join(root, "out.txt", NULL);
	FILE *out = fopen(path, "w");
	int rc = standard_review_main_io(
		sp_strv_of("--standard", "X", "--revision", "1", "--root", root, NULL), NULL, out);

	fclose(out);
	SP_EXPECT_INT(rc, 2);
	SP_EXPECT_STR(sp_fs_read_text(path),
		      sp_fmt("review unavailable: no review file at %s/X/1/evaluation/"
			     "std1e-operator-review.json\n", root));
}

/**
 * @brief Runs the checks.
 *
 * @param argc  Argument count.
 * @param argv  Arguments.
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_constants);
	SP_RUN(test_review);
	SP_RUN(test_main_unavailable);

	return sp_test_report();
}
