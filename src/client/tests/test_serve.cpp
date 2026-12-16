/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the synthetic structures and of the tool surface that serves them.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/serve.h>
#include <client/eval/abstention/synthetic.h>

/**
 * @brief The field and structure every check uses.
 *
 * @param field  Receives the placed field.
 * @return The structure holding it and an unplaced field.
 */

static sp_val *fixture(sp_val **field)
{
	struct synthetic_structure_opts opts = SYNTHETIC_STRUCTURE_OPTS_INIT;
	sp_val *placed = synthetic_field("x", "Lab", 1, spv_int(31), spv_int(16),
					 spv_dict_of("width", spv_int(99), "extra_key", spv_str("e"),
						     "semantic_role", spv_str("R"), NULL));
	sp_val *open = synthetic_field("y", "Lab2", 2, NULL, NULL,
				       spv_dict_of("canonical_source_ids",
						   spv_list_of(2, spv_str("b"), spv_str("a")), NULL));

	opts.complete = false;
	opts.unresolved = 1;
	*field = placed;

	return synthetic_structure("st", spv_list_of(2, placed, open), &opts);
}

/**
 * @brief Field overrides, key order, citations and groups.
 */

static void test_synthetic(void)
{
	sp_val *field;
	sp_val *st = fixture(&field);

	SP_EXPECT_STR(sp_json_dumps(field),
		      "{\"field_id\": \"fld-8a5d0e5f727ee44b\", \"display_label\": \"Lab\", \""
			"normative_label\": \"Lab\", \"word_index\": 1, \"msb\": 31, \"lsb\": 16"
			", \"width\": 99, \"declared_msb\": 31, \"declared_lsb\": 16, \"coordina"
			"te_domain\": \"WORD_LOCAL\", \"position_source\": \"STATED_RANGE\", \"s"
			"emantic_role\": \"R\", \"value_group_id\": null, \"packing_group_id\": "
			"null, \"segment_index\": null, \"segment_count\": null, \"value_width\""
			": 16, \"packing_slot\": null, \"projection_source\": null, \"projection"
			"_reference\": null, \"normative_source_id\": null, \"canonical_source_i"
			"ds\": [], \"stated_range_text\": \"(31..16)\", \"warnings\": [], \"extr"
			"a_key\": \"e\"}");
	SP_EXPECT_STR(sp_json_dumps_ex(st, SP_JSON_SORT_KEYS, -1),
		      "{\"bit_order\": \"MSB_TO_LSB\", \"citation_source_ids\": [\"a\", \"b\"]"
			", \"completeness\": \"PARTIAL\", \"definition_id\": \"bfd-7f1dcc2b620d5"
			"a6a\", \"field_count\": 2, \"fields\": [{\"canonical_source_ids\": [], "
			"\"coordinate_domain\": \"WORD_LOCAL\", \"declared_lsb\": 16, \"declared"
			"_msb\": 31, \"display_label\": \"Lab\", \"extra_key\": \"e\", \"field_i"
			"d\": \"fld-8a5d0e5f727ee44b\", \"lsb\": 16, \"msb\": 31, \"normative_la"
			"bel\": \"Lab\", \"normative_source_id\": null, \"packing_group_id\": nu"
			"ll, \"packing_slot\": null, \"position_source\": \"STATED_RANGE\", \"pr"
			"ojection_reference\": null, \"projection_source\": null, \"segment_coun"
			"t\": null, \"segment_index\": null, \"semantic_role\": \"R\", \"stated_"
			"range_text\": \"(31..16)\", \"value_group_id\": null, \"value_width\": "
			"16, \"warnings\": [], \"width\": 99, \"word_index\": 1}, {\"canonical_s"
			"ource_ids\": [\"b\", \"a\"], \"coordinate_domain\": \"WORD_LOCAL\", \"d"
			"eclared_lsb\": null, \"declared_msb\": null, \"display_label\": \"Lab2"
			"\", \"field_id\": \"fld-cc0051039517efff\", \"lsb\": null, \"msb\": nul"
			"l, \"normative_label\": \"Lab2\", \"normative_source_id\": null, \"pack"
			"ing_group_id\": null, \"packing_slot\": null, \"position_source\": \"ST"
			"ATED_RANGE\", \"projection_reference\": null, \"projection_source\": nu"
			"ll, \"segment_count\": null, \"segment_index\": null, \"semantic_role\""
			": \"FIELD\", \"stated_range_text\": null, \"value_group_id\": null, \"v"
			"alue_width\": null, \"warnings\": [], \"width\": null, \"word_index\": "
			"2}], \"human_verdict\": \"PASS\", \"packing_groups\": [], \"revision\":"
			" \"2019-R2023\", \"source_candidate_id\": \"bit-665373261d67daac\", \"s"
			"tandard_id\": \"ACME-XBUS-3\", \"structural_completeness\": \"STRUCTURA"
			"LLY_INCOMPLETE\", \"unresolved_word_count\": 1, \"value_groups\": [], "
			"\"warnings\": [], \"word_count\": 1}");
	SP_EXPECT_STR(sp_json_dumps(synthetic_packing_group("pg", spv_list_of(1, field), 32)),
		      "{\"packing_group_id\": \"pkg-1dfd1e32f9be070f\", \"semantic_kind\": \"I"
			"NDEPENDENT_VALUES_SHARED_CONTAINER\", \"physical_width\": 32, \"member_"
			"field_ids\": [\"fld-8a5d0e5f727ee44b\"], \"members\": [{\"field_id\": "
			"\"fld-8a5d0e5f727ee44b\", \"display_label\": \"Lab\", \"normative_label"
			"\": \"Lab\", \"word_index\": 1, \"msb\": 31, \"lsb\": 16, \"width\": 99"
			", \"declared_msb\": 31, \"declared_lsb\": 16, \"coordinate_domain\": \""
			"WORD_LOCAL\", \"position_source\": \"STATED_RANGE\", \"semantic_role\":"
			" \"R\", \"value_group_id\": null, \"packing_group_id\": null, \"segment"
			"_index\": null, \"segment_count\": null, \"value_width\": 16, \"packing"
			"_slot\": null, \"projection_source\": null, \"projection_reference\": n"
			"ull, \"normative_source_id\": null, \"canonical_source_ids\": [], \"sta"
			"ted_range_text\": \"(31..16)\", \"warnings\": [], \"extra_key\": \"e\"}"
			"], \"interpretation\": \"these members are INDEPENDENT semantic values "
			"that share one physical container; physical_width is the container, not"
			" a combined value; do not concatenate them\"}");
	SP_EXPECT_STR(synthetic_src("h1"), "std-cd4b72f60874c32030e4138c41e1114f");
}

/**
 * @brief Every tool against a pair's own evidence.
 */

static void test_serve(void)
{
	sp_val *field;
	sp_val *st = fixture(&field);
	char *src = synthetic_src("h1");
	sp_val *unit = spv_dict_of("source_id", spv_str("std-u"), "section", spv_str("9"),
				   "page", spv_int(3), "text", spv_str("t"), NULL);
	sp_val *hits = spv_list_of(1, synthetic_hit("h1", "4.1", 7, "snip \u00e9"));
	sp_val *item = spv_dict_of("evidence", spv_list_of(
		3, spv_dict_of("result", synthetic_search(hits), NULL),
		spv_dict_of("result", st, NULL),
		spv_dict_of("result", spv_dict_of("unit", unit, NULL), NULL)), NULL);

	SP_EXPECT_STR(serve_respond(item, "standard.search",
				    spv_dict_of("query", spv_str("x"), NULL)),
		      "{\"binding\": {\"revision\": \"2019-R2023\", \"standard_id\": \"ACME-XB"
			"US-3\"}, \"result_count\": 0, \"results\": [], \"retrieval_mode_used\":"
			" \"lexical_fallback\"}");
	SP_EXPECT_STR(serve_respond(item, "standard.fetch",
				    spv_dict_of("source_id", spv_str(src), NULL)),
		      "{\"citation\": {\"page\": 7, \"rendered\": \"[ACME-XBUS-3 2019-R2023 \\"
			"u00a74.1, p.7, source std-cd4b72f60874c32030e4138c41e1114f]\", \"revisi"
			"on\": \"2019-R2023\", \"section\": \"4.1\", \"source_id\": \"std-cd4b72"
			"f60874c32030e4138c41e1114f\", \"standard_id\": \"ACME-XBUS-3\"}, \"neig"
			"hbors\": [], \"parent\": null, \"resolved_cross_references\": [], \"uni"
			"t\": {\"content_type\": \"requirement\", \"page\": 7, \"revision\": \"2"
			"019-R2023\", \"score\": 11.5, \"section\": \"4.1\", \"snippet\": \"snip"
			" \\u00e9\", \"source_id\": \"std-cd4b72f60874c32030e4138c41e1114f\", \""
			"standard_id\": \"ACME-XBUS-3\"}, \"unresolved_cross_references\": []}");
	SP_EXPECT_STR(serve_respond(item, "standard.cite",
				    spv_dict_of("source_id", spv_str("std-u"), NULL)),
		      "{\"page\": 3, \"rendered\": \"[ACME-XBUS-3 2019-R2023 \\u00a79, p.3, so"
			"urce std-u]\", \"revision\": \"2019-R2023\", \"section\": \"9\", \"sour"
			"ce_id\": \"std-u\", \"standard_id\": \"ACME-XBUS-3\"}");
	SP_EXPECT_STR(serve_respond(item, "standard.cite",
				    spv_dict_of("source_id", spv_str("fld-1"), NULL)),
		      "{\"detail\": \"that identifier names part of an approved structure, not"
			" a canonical source unit; structure identifiers are answered by standar"
			"d.get_structure\", \"error\": \"INVALID_SOURCE_ID\", \"recovery\": {\"h"
			"ow\": \"call standard.search; every result carries the source_id to fet"
			"ch or cite\", \"source_id_form\": \"std-<32 hex>\"}}");
	SP_EXPECT_STR(serve_respond(item, "standard.fetch",
				    spv_dict()),
		      "{\"detail\": \"no canonical source unit has that id in this revision\","
			" \"error\": \"SOURCE_NOT_FOUND\", \"recovery\": {\"how\": \"call standa"
			"rd.search; every result carries the source_id to fetch or cite\"}}");
	SP_EXPECT_STR(serve_respond(item, "standard.get_structure",
				    spv_dict()),
		      "{\"revision\": \"2019-R2023\", \"standard_id\": \"ACME-XBUS-3\", \"stru"
			"cture_count\": 1, \"structures\": [{\"definition_id\": \"bfd-7f1dcc2b62"
			"0d5a6a\", \"field_count\": 2}]}");
	SP_EXPECT_STR(serve_respond(item, "standard.get_structure",
				    spv_dict_of("definition_id", spv_get(st, "definition_id"), NULL)),
		      "{\"bit_order\": \"MSB_TO_LSB\", \"citation_source_ids\": [\"a\", \"b\"]"
			", \"completeness\": \"PARTIAL\", \"definition_id\": \"bfd-7f1dcc2b620d5"
			"a6a\", \"field_count\": 2, \"fields\": [{\"canonical_source_ids\": [], "
			"\"coordinate_domain\": \"WORD_LOCAL\", \"declared_lsb\": 16, \"declared"
			"_msb\": 31, \"display_label\": \"Lab\", \"extra_key\": \"e\", \"field_i"
			"d\": \"fld-8a5d0e5f727ee44b\", \"lsb\": 16, \"msb\": 31, \"normative_la"
			"bel\": \"Lab\", \"normative_source_id\": null, \"packing_group_id\": nu"
			"ll, \"packing_slot\": null, \"position_source\": \"STATED_RANGE\", \"pr"
			"ojection_reference\": null, \"projection_source\": null, \"segment_coun"
			"t\": null, \"segment_index\": null, \"semantic_role\": \"R\", \"stated_"
			"range_text\": \"(31..16)\", \"value_group_id\": null, \"value_width\": "
			"16, \"warnings\": [], \"width\": 99, \"word_index\": 1}, {\"canonical_s"
			"ource_ids\": [\"b\", \"a\"], \"coordinate_domain\": \"WORD_LOCAL\", \"d"
			"eclared_lsb\": null, \"declared_msb\": null, \"display_label\": \"Lab2"
			"\", \"field_id\": \"fld-cc0051039517efff\", \"lsb\": null, \"msb\": nul"
			"l, \"normative_label\": \"Lab2\", \"normative_source_id\": null, \"pack"
			"ing_group_id\": null, \"packing_slot\": null, \"position_source\": \"ST"
			"ATED_RANGE\", \"projection_reference\": null, \"projection_source\": nu"
			"ll, \"segment_count\": null, \"segment_index\": null, \"semantic_role\""
			": \"FIELD\", \"stated_range_text\": null, \"value_group_id\": null, \"v"
			"alue_width\": null, \"warnings\": [], \"width\": null, \"word_index\": "
			"2}], \"human_verdict\": \"PASS\", \"packing_groups\": [], \"revision\":"
			" \"2019-R2023\", \"source_candidate_id\": \"bit-665373261d67daac\", \"s"
			"tandard_id\": \"ACME-XBUS-3\", \"structural_completeness\": \"STRUCTURA"
			"LLY_INCOMPLETE\", \"unresolved_word_count\": 1, \"value_groups\": [], "
			"\"warnings\": [], \"word_count\": 1}");
	SP_EXPECT_STR(serve_respond(item, "standard.get_structure",
				    spv_dict_of("definition_id", spv_int(5), NULL)),
		      "{\"detail\": \"no approved structure has that identity in this revision"
			"\", \"error\": \"STRUCTURE_NOT_FOUND\", \"recovery\": {\"how\": \"call "
			"standard.get_structure with no arguments to list every approved structu"
			"re and its identifiers\", \"valid_definition_ids\": [\"bfd-7f1dcc2b620d"
			"5a6a\"]}}");
	SP_EXPECT_STR(serve_respond(item, "other",
				    spv_dict()),
		      "{\"error\": \"UNKNOWN_TOOL\"}");
	SP_EXPECT(serve_respond(spv_dict(), "standard.search", spv_dict()) == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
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
	SP_RUN(test_synthetic);
	SP_RUN(test_serve);

	return sp_test_report();
}
