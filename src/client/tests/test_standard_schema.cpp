/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the standard records: canonical serialization, identities, the
 * validation and versioned serialization of units, and progress throttling.
 * The expected values are the reference output for the same inputs.
 */

#include <math.h>

#include <common/sp_test.h>
#include <client/standard/standard_progress.h>
#include <client/standard/standard_schema.h>

/**
 * @brief Canonical serialization, source ids and citations.
 */

static void test_identities(void)
{
	sp_val *value = spv_dict_of(
		"b", spv_float(1.5),
		"a", spv_list_of(6, spv_float(1e20), spv_float(1e-7), spv_float(0.1),
				 spv_str("\xc3\xa9\xe2\x80\xa8"), NULL, spv_bool(true)),
		"c", spv_float(12.0), NULL);
	StandardCitation *citation = StandardCitation::create();

	SP_EXPECT_STR((const char *)standard_schema_canonical_json(value).data,
		      "{\"a\":[1e+20,1e-07,0.1,\"\xc3\xa9\xe2\x80\xa8\",null,true],"
		      "\"b\":1.5,\"c\":12.0}");
	SP_EXPECT_STR(standard_schema_make_source_id("s", "r", 1, "4.2", 7, "h\xc3\xa9"),
		      "std-d75a8f9e364bff85cbf04431bfd1a080");
	citation->standard_id = "s";
	citation->revision = "r";
	citation->section = "1.2";
	citation->page = 3;
	citation->source_id = "std-00000000000000000000000000000000";
	SP_EXPECT_INT(citation->post_init(), 0);
	SP_EXPECT_STR(citation->render(),
		      "[s r \xc2\xa7" "1.2, p.3, source std-00000000000000000000000000000000]");
	SP_EXPECT(standard_schema_canonical_json(spv_float(NAN)).data == NULL);
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief Reading records back: missing fields, versions and hashes.
 */

static void test_records(void)
{
	sp_val *raw = sp_json_loads("{\"source_id\": \"std-11111111111111111111111111111111\", \"standard_"
				      "id\": \"s\", \"revision\": \"r\", \"section\": null, \"page\": 2, \"h"
				      "eading_path\": [\"H\"], \"content_type\": \"TABLE\", \"modality\": \""
				      "NONE\", \"text\": \"Row 1\", \"source_pdf_sha256\": \"aaaaaaaaaaaaaaa"
				      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"source_content"
				      "_sha256\": \"d3e22993bf216eae0308c2b43e18e996e2c2a3507c72b41797ccf821"
				      "985f37a4\", \"extractor_version\": \"x\", \"parent_source_id\": null,"
				      " \"cross_references\": [], \"warnings\": [], \"needs_review\": false,"
				      " \"needs_structured_review\": false, \"schema_version\": 1}");
	StandardDocumentUnit *unit;
	sp_val *v3;

	SP_EXPECT(StandardBinding::from_val(spv_dict_of("standard_id", spv_str("a"),
							"revision", spv_str("b"), NULL)) == NULL);
	SP_EXPECT(sp_err_is(&StandardSchemaError));
	SP_EXPECT_STR(sp_err_msg(), "malformed standard binding: StandardBinding.__init__() missing 4 required positional arguments: 'pdf_sha256', 'corpus_manifest_sha256', 'index_fingerprint', and 'extractor_version'");
	sp_err_clear();

	spv_set_str(raw, "layout_kind", "COLUMNAR");
	spv_del(raw, "schema_version");
	unit = StandardDocumentUnit::from_val(raw);
	SP_EXPECT(unit != NULL);
	if (!unit)
		return;

	SP_EXPECT_STR((const char *)standard_schema_canonical_json(
			      unit->to_val()).data,
		      "{\"content_type\":\"TABLE\",\"cross_references\":[],\"extractor_versi"
		      "on\":\"x\",\"heading_path\":[\"H\"],\"modality\":\"NONE\",\"needs_rev"
		      "iew\":false,\"needs_structured_review\":false,\"page\":2,\"parent_sou"
		      "rce_id\":null,\"revision\":\"r\",\"schema_version\":1,\"section\":nul"
		      "l,\"source_content_sha256\":\"d3e22993bf216eae0308c2b43e18e996e2c2a35"
		      "07c72b41797ccf821985f37a4\",\"source_id\":\"std-111111111111111111111"
		      "11111111111\",\"source_pdf_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
		      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"standard_id\":\"s\",\"text\":\""
		      "Row 1\",\"warnings\":[]}");

	v3 = unit->to_val();
	spv_set_int(v3, "schema_version", 3);
	spv_set_str(v3, "layout_kind", "COLUMNAR");
	spv_set_int(v3, "unit_position", 4);
	spv_set(v3, "table_structure", sp_json_loads(
		"{\"table_id\": \"t1\", \"row_index\": 2, \"columns\": [\"Name\", \"\"], "
		"\"cells\": [{\"column_index\": 0, \"text\": \"Speed\", \"span_ids\": [\"x\"], "
		"\"bbox\": [1, 2, 3, 4]}, {\"column_index\": 1, \"text\": \"10\"}], \"page\": 2}"));
	unit = StandardDocumentUnit::from_val(v3);
	SP_EXPECT(unit != NULL);
	if (!unit)
		return;

	SP_EXPECT_STR(standard_schema_sha256_json(unit->to_val()),
		      "0af1b5be70c4959f5c2743b967b535907e7e5eddc5173a79afffb6fab054da3d");
	SP_EXPECT_STR(unit->table_structure->column_of(
							 static_cast<const StandardSchemaStandardTableCell*>(unit->table_structure->cells->items[0])),
		      "Name");
	SP_EXPECT_STR(unit->table_structure->column_of(
							 static_cast<const StandardSchemaStandardTableCell*>(unit->table_structure->cells->items[1])),
		      "col1");

	spv_set_int(v3, "schema_version", 1);
	spv_set_str(v3, "source_content_sha256", "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
	SP_EXPECT(StandardDocumentUnit::from_val(v3) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "malformed source unit: source content hash mismatch");
	sp_err_clear();
}

/** Number of progress steps forwarded so far. */

static int progress_calls;

/**
 * @brief Counts the progress steps forwarded.
 *
 * @param ctx    Unused.
 * @param label  Unused.
 * @param done   Unused.
 * @param total  Unused.
 */

static void count_step(void *ctx, const char *label, sp_val *done, sp_val *total)
{
	progress_calls++;
}

/**
 * @brief A counted phase is throttled to about two hundred steps.
 */

static void test_progress(void)
{
	standard_progress_report(count_step, NULL, "x", NULL, NULL);
	for (int64_t i = 1; i <= 1000; i++)
		standard_progress_report(count_step, NULL, "x", spv_int(i), spv_int(1000));

	SP_EXPECT_INT(progress_calls, 201);
}

/**
 * @brief Runs the record tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_identities);
	SP_RUN(test_records);
	SP_RUN(test_progress);

	return sp_test_report();
}
