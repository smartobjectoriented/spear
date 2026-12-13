/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the canonical segmentation of a standard: headings, furniture,
 * front matter, annexes and lettered numbering. The expected values are the
 * reference output for the same pages.
 */

#include <common/sp_test.h>
#include <client/standard/standard_ingest.h>
#include <client/standard/standard_schema.h>

/** Pages of a small digits-numbered document. */

static const char *const numbered_pages[] = {
	"ACME Standard 100-2020\n"
	"\n"
	"Contents\n"
	"\n"
	"1  Scope ........................ 2\n"
	"2  Requirements ................. 2\n"
	"2.1  General .................... 3\n"
	"3  Tests ...................... 3\n"
	"\n"
	"Page 1\n",
	"ACME Standard 100-2020\n"
	"\n"
	"1  Scope\n"
	"\n"
	"This standard shall apply to widgets. See 2.1 for details.\n"
	"It covers \"may\" words too.\n"
	"\n"
	"2  Requirements\n"
	"The device should be blue.\n"
	"\n"
	"Table 1 - Values\n"
	"Name       Value       Unit\n"
	"Speed      10          m/s\n"
	"Mass       20          kg\n"
	"\n"
	"Page 2\n",
	"ACME Standard 100-2020\n"
	"\n"
	"2.1  General\n"
	"\n"
	"Requirement R1: The widget must be red. Rule R2: no.\n"
	"\n"
	"A widget means a small device.\n"
	"\n"
	"7  Bogus heading far away\n"
	"\n"
	"3  Tests\n"
	"\n"
	"Figure 2: Layout\n"
	"The example is informative.\n"
	"\n"
	"Page 3\n",
	"ACME Standard 100-2020\n"
	"\n"
	"Annex A  Extra material\n"
	"\n"
	"1  Inside annex\n"
	"The formula is x.\n"
	"\n"
	"2.5   Columns    here\n"
	"\n"
	"Page 4\n",
};

/** Pages of a document whose clauses carry a part letter. */

static const char *const lettered_pages[] = {
	"A1.1 Introduction to things\n"
	"\n"
	"A1.1      Section number 1\n"
	"\n"
	"Body text of section 1 is here.\n"
	"\n"
	"A1.2      Section number 2\n"
	"\n"
	"Body text of section 2 is here.\n"
	"\n"
	"A1.3      Section number 3\n"
	"\n"
	"Body text of section 3 is here.\n"
	"\n"
	"A1.4      Section number 4\n"
	"\n"
	"Body text of section 4 is here.\n"
	"\n"
	"A1.5      Section number 5\n"
	"\n"
	"Body text of section 5 is here.\n"
	"\n"
	"A1.6      Section number 6\n"
	"\n"
	"Body text of section 6 is here.\n"
	"\n"
	"A1.7      Section number 7\n"
	"\n"
	"Body text of section 7 is here.\n"
	"\n"
	"A1.8      Section number 8\n"
	"\n"
	"Body text of section 8 is here.\n"
	"\n"
	"Page 1\n",
	"A1.1 Introduction to things\n"
	"\n"
	"A1.9      Section number 9\n"
	"\n"
	"Body text of section 9 is here.\n"
	"\n"
	"A1.10      Section number 10\n"
	"\n"
	"Body text of section 10 is here.\n"
	"\n"
	"A1.11      Section number 11\n"
	"\n"
	"Body text of section 11 is here.\n"
	"\n"
	"A1.12      Section number 12\n"
	"\n"
	"Body text of section 12 is here.\n"
	"\n"
	"A1.13      Section number 13\n"
	"\n"
	"Body text of section 13 is here.\n"
	"\n"
	"A1.14      Section number 14\n"
	"\n"
	"Body text of section 14 is here.\n"
	"\n"
	"A1.15      Section number 15\n"
	"\n"
	"Body text of section 15 is here.\n"
	"\n"
	"A1.16      Section number 16\n"
	"\n"
	"Body text of section 16 is here.\n"
	"\n"
	"Page 2\n",
	"A1.1 Introduction to things\n"
	"\n"
	"A1.17      Section number 17\n"
	"\n"
	"Body text of section 17 is here.\n"
	"\n"
	"A1.18      Section number 18\n"
	"\n"
	"Body text of section 18 is here.\n"
	"\n"
	"A1.19      Section number 19\n"
	"\n"
	"Body text of section 19 is here.\n"
	"\n"
	"A1.20      Section number 20\n"
	"\n"
	"Body text of section 20 is here.\n"
	"\n"
	"A1.21      Section number 21\n"
	"\n"
	"Body text of section 21 is here.\n"
	"\n"
	"A1.22      Section number 22\n"
	"\n"
	"Body text of section 22 is here.\n"
	"\n"
	"A1.23      Section number 23\n"
	"\n"
	"Body text of section 23 is here.\n"
	"\n"
	"A1.24      Section number 24\n"
	"\n"
	"Body text of section 24 is here.\n"
	"\n"
	"Page 3\n",
};

/**
 * @brief Fingerprints the serialization of every unit, in order.
 *
 * @param units  Units (struct standard_document_unit *).
 * @return The fingerprint.
 */

static char *units_fingerprint(const struct sp_vec *units)
{
	sp_val *list = spv_list();

	for (size_t i = 0; i < units->len; i++)
		spv_append(list, standard_document_unit_to_val(static_cast<const struct standard_document_unit*>(units->items[i])));

	return standard_schema_sha256_json(list);
}

/**
 * @brief Builds a page list from an array of texts.
 *
 * @param pages  Texts.
 * @param n      How many.
 * @return The list.
 */

static struct sp_strv *page_list(const char *const *pages, size_t n)
{
	struct sp_strv *out = sp_strv_new();

	for (size_t i = 0; i < n; i++)
		sp_strv_push(out, pages[i]);

	return out;
}

/**
 * @brief Segments the digits-numbered document and checks units and reports.
 */

static void test_numbered(void)
{
	struct sp_vec *units = standard_ingest_canonical_units(
		page_list(numbered_pages, SP_ARRAY_LEN(numbered_pages)), "acme", "2020",
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", NULL, NULL, NULL);
	const struct standard_document_unit *unit;
	struct sp_bytes diag, verify;

	SP_EXPECT(units != NULL);
	if (!units)
		return;

	SP_EXPECT_INT(units->len, 28);
	SP_EXPECT_STR(units_fingerprint(units),
		      "7562951a1b5d34e0cc07c8983317f716c4a217548f69579bb36500d1bf3191eb");
	unit = static_cast<const struct standard_document_unit*>(units->items[8]);
	SP_EXPECT_STR(unit->section, "1");
	SP_EXPECT_INT(unit->layout_kind, STANDARD_LAYOUT_KIND_HEADING);
	unit = static_cast<const struct standard_document_unit*>(units->items[24]);
	SP_EXPECT(unit->section == NULL);
	SP_EXPECT_STR(sp_strv_at(unit->warnings, 1), "clause number was already opened earlier");
	diag = standard_schema_canonical_json(standard_ingest_extraction_diagnostics(units));
	SP_EXPECT_STR((const char *)diag.data,
		      "{\"backwards_transitions\":1,\"columnar_units\":1,\"content_type_coun"
		      "ts\":{\"DEFINITION\":1,\"FIGURE\":1,\"FORMULA\":1,\"FRONT_MATTER\":5,"
		      "\"PAGE_FURNITURE\":8,\"RECOMMENDATION\":1,\"REQUIREMENT\":2,\"TABLE\""
		      ":1,\"UNKNOWN\":8},\"corpus_schema_version\":3,\"distinct_sections\":5"
		      ",\"duplicate_section_anchors\":0,\"extractor_version\":\"poppler-stru"
		      "cture-v3\",\"figure_caption_units\":1,\"front_matter_units\":7,\"head"
		      "ing_units\":5,\"invalid_section_ids\":0,\"modality_counts\":{\"MUST\""
		      ":1,\"NONE\":25,\"SHALL\":1,\"SHOULD\":1},\"page_count\":4,\"page_furn"
		      "iture_units\":8,\"reading_order_recoverable\":true,\"retrievable_unit"
		      "s\":16,\"section_anchors\":5,\"section_transitions\":5,\"structured_r"
		      "eview_units\":4,\"table_caption_units\":1,\"table_continuation_units\""
		      ":0,\"toc_entry_units\":4,\"unit_count\":28,\"units_on_invalid_section"
		      "s\":0,\"units_without_section\":17}");
	verify = standard_schema_canonical_json(standard_ingest_verify_against_contents(units));
	SP_EXPECT_STR((const char *)verify.data,
		      "{\"advertised_not_detected\":[],\"agreement_rate\":1.0,\"clauses_in_b"
		      "oth\":4,\"contents_entries_with_a_page\":4,\"detected_not_advertised\""
		      ":1,\"disagreements\":[],\"headings_detected\":5,\"page_agreement\":4,"
		      "\"page_disagreement\":0,\"printed_page_offset\":0}");
}

/**
 * @brief Segments the lettered document: running headers are furniture and
 *        every lettered section is a heading.
 */

static void test_lettered(void)
{
	struct sp_vec *units = standard_ingest_canonical_units(
		page_list(lettered_pages, SP_ARRAY_LEN(lettered_pages)), "arm", "a",
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", NULL, NULL, NULL);

	SP_EXPECT(units != NULL);
	if (!units)
		return;

	SP_EXPECT_INT(units->len, 54);
	SP_EXPECT_STR(units_fingerprint(units),
		      "80da4c48ff5c7166301945e2797b25e754f600230ebd2f12a2f6ff9402abafe8");
}

/**
 * @brief Runs the segmentation tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_numbered);
	SP_RUN(test_lettered);

	return sp_test_report();
}
