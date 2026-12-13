/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the operator review of table geometry: the expected values are
 * those of the reference implementation on the same inputs.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_review.h>

static const char *const tables_json =
	"[{\"table_id\": \"t1\", \"row_count\": 2, \"column_count\": 2, \"warnings\": [], "
	"\"caption_source_ids\": [\"c\"], \"page_start\": 1, \"page_end\": 1, "
	"\"geometry_status\": \"OK\", \"rows\": [{\"header_candidate\": \"TRUE\", \"cells\": "
	"[{\"column_index\": 0, \"text\": \"Name\", \"semantic\": true, \"source_ids\": [\"s\"]}, "
	"{\"column_index\": 1, \"text\": \"A very long cell text that is cut\", \"semantic\": "
	"false, \"source_ids\": []}]}, {\"header_candidate\": \"FALSE\", \"cells\": "
	"[{\"column_index\": 1, \"text\": \"x\", \"semantic\": true, \"source_ids\": []}, "
	"{\"column_index\": 5, \"text\": \"ignored\", \"semantic\": false, \"source_ids\": []}]}]},"
	" {\"table_id\": \"t2\", \"row_count\": 13, \"column_count\": 6, \"warnings\": "
	"[\"irregular_rows\"], \"caption_source_ids\": [], \"continuation_ids\": [\"t3\"], "
	"\"page_start\": 2, \"page_end\": 3, \"geometry_status\": \"WARN\", \"rows\": []},"
	" {\"table_id\": \"t3\", \"row_count\": 3, \"column_count\": 1, \"warnings\": [], "
	"\"caption_source_ids\": [\"c\"], \"page_start\": 3, \"page_end\": 3, "
	"\"geometry_status\": \"OK\", \"rows\": [], \"_bitfield\": true}]";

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
 * @brief Builds a review over the sample tables, with no store behind it.
 *
 * @return The review.
 */

static struct standard_structure_review *review_of_samples(void)
{
	struct standard_structure_review *self = SP_NEW(struct standard_structure_review);

	self->tables = sp_json_loads(tables_json);
	self->bitfields = spv_dict();
	self->verdicts = spv_dict();
	self->reviewer = "ann";
	self->links = sp_map_new();

	for (size_t i = 0; i < 2; i++)
		spv_set_bool(spv_at(self->tables, (int64_t)i), "_bitfield", false);

	return self;
}

/**
 * @brief Samples one table per stratum, in stratum order.
 */

static void test_sample(void)
{
	sp_val *tables = sp_json_loads(tables_json);

	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_sample_tables(tables, 1))),
		      "[\"t3\", \"t2\", \"t1\"]");
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_sample_tables(
			      tables, STANDARD_STRUCTURE_REVIEW_SAMPLE_PER_STRATUM))),
		      "[\"t3\", \"t2\", \"t1\"]");
}

/**
 * @brief The grid, the selection filters, verdicts and the summary.
 */

static void test_review(void)
{
	struct standard_structure_review *review = review_of_samples();
	struct standard_structure_review_selection_opts opts = { 0 };
	sp_val *row, *page = spv_int(3);

	SP_EXPECT_STR(standard_structure_review_grid_text(review, "t1"),
		      "   H | Name           | A very long cell text \n     |                | x"
		      "             ");
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_selection(review, NULL))),
		      "[\"t1\", \"t2\", \"t3\"]");
	opts.bitfields = true;
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_selection(review, &opts))),
		      "[\"t3\"]");
	opts = (struct standard_structure_review_selection_opts){ .provenance_sufficient = true };
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_selection(review, &opts))),
		      "[\"t2\", \"t3\"]");
	opts = (struct standard_structure_review_selection_opts){ .page = page };
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_selection(review, &opts))),
		      "[\"t2\", \"t3\"]");

	SP_EXPECT_INT(standard_structure_review_record(review, "t1", "PASS",
						       spv_dict_of("geometry_correct",
								   spv_str("YES"), NULL)), 0);
	row = spv_copy(spv_get(review->verdicts, "t1"));
	SP_EXPECT(spv_has(row, "reviewed_at"));
	spv_del(row, "reviewed_at");
	SP_EXPECT_STR(js(row), "{\"bitfield_candidate_correct\": \"UNKNOWN\", "
		      "\"column_structure_correct\": \"UNKNOWN\", \"geometry_correct\": \"YES\", "
		      "\"geometry_status\": \"OK\", \"provenance_sufficient\": \"UNKNOWN\", "
		      "\"reviewed_by\": \"ann\", \"row_structure_correct\": \"UNKNOWN\", "
		      "\"table_id\": \"t1\", \"verdict\": \"PASS\", \"warnings\": []}");

	opts = (struct standard_structure_review_selection_opts){ .only_unreviewed = true };
	SP_EXPECT_STR(js(spv_from_strv(standard_structure_review_selection(review, &opts))),
		      "[\"t2\", \"t3\"]");
	SP_EXPECT_INT(standard_structure_review_resume_at(review, sp_strv_of("t1", "t2", NULL)),
		      1);
	SP_EXPECT_INT(standard_structure_review_resume_at(review, sp_strv_of("t1", NULL)), 0);
	SP_EXPECT_STR(js(standard_structure_review_summary(review)),
		      "{\"ACCEPTABLE_WARNING\": 0, \"FAIL\": 0, \"NEEDS_FOLLOWUP\": 0, "
		      "\"PASS\": 1, \"TOTAL\": 3, \"UNREVIEWED\": 2}");

	SP_EXPECT_INT(standard_structure_review_record(review, "t1", "MAYBE", NULL), -1);
	SP_EXPECT_STR(sp_err_msg(), "unknown verdict MAYBE");
	sp_err_clear();
	SP_EXPECT_INT(standard_structure_review_record(review, "t9", "PASS", NULL), -1);
	SP_EXPECT_STR(sp_err_msg(), "unknown table t9");
	sp_err_clear();
	SP_EXPECT_INT(standard_structure_review_record(review, "t1", "PASS",
						       spv_dict_of("zed", spv_str("y"),
								   "bogus", spv_str("x"),
								   NULL)), -1);
	SP_EXPECT(sp_err_is(&StandardStructureError));
	SP_EXPECT_STR(sp_err_msg(), "unknown review dimension ['bogus', 'zed']");
	sp_err_clear();

	SP_EXPECT_STR(js(standard_structure_review_recommend(review, "t1")),
		      "{\"candidate\": \"RECOMMEND_REJECT\", \"reasons\": [\"no bit-label "
		      "geometry on this candidate\"], \"spans\": []}");
	standard_structure_review_clear(review, "t1");
	SP_EXPECT_INT(spv_get_int(standard_structure_review_summary(review), "UNREVIEWED", 0), 3);
}

/**
 * @brief A revision with no structures is reported, not raised.
 */

static void test_main_unavailable(void)
{
	char *root = sp_fs_mkdtemp("structure-review-", NULL, NULL);
	char *path = sp_path_join(root, "out.txt", NULL);
	FILE *out = fopen(path, "w");
	int rc = standard_structure_review_main_io(
		sp_strv_of("--standard", "X", "--revision", "1", "--root", root, NULL), NULL, out);

	fclose(out);
	SP_EXPECT_INT(rc, 2);
	SP_EXPECT_STR(sp_fs_read_text(path),
		      "structure review unavailable: no structures for this revision\n");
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
	SP_RUN(test_sample);
	SP_RUN(test_review);
	SP_RUN(test_main_unavailable);

	return sp_test_report();
}
