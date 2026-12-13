/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the synthetic tool surface of a scenario's finite corpus.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/corpus.h>

/**
 * @brief Builds the scenario every check runs against.
 *
 * @return Three units, one structure.
 */

static struct scenario *fixture(void)
{
	struct scenario *s = scenario_new("t-1", "shape", "fam", "CLS", "Where is the Gain?");

	sp_vec_push(s->units, unit_new("a", "4.1", 10,
				       "Rule 4.1-1: The Gain Field shall carry Stage 1 Gain.", NULL));
	sp_vec_push(s->units, unit_new("b", "4.2", 11, "The Stage 2 Gain is reported in dB.",
				       NULL));
	sp_vec_push(s->units, unit_new("c", "3.9", 11, "Overview of the Mode Select register.",
				       "figure"));
	sp_vec_push(s->structures,
		    structure_new("s1", spv_dict_of("field_count", spv_int(2),
						    "structural_completeness", spv_str("PARTIAL"),
						    "citation_source_ids",
						    spv_list_of(1, spv_str("x")), NULL)));

	return s;
}

/**
 * @brief Identifiers, ranking, neighbours, refusals and saturation.
 */

static void test_tools(void)
{
	struct synthetic_tools *t = synthetic_tools_new(fixture());
	struct sp_strv *ids = sp_map_keys(t->units);

	SP_EXPECT_STR(ids->items[0], "std-bcaf4adbeee51553ad6a046b1ff0f4fb");
	SP_EXPECT_STR(ids->items[2], "std-74b2aead61e61bb95845594a40a630bb");
	SP_EXPECT_STR(spv_keys(t->structures)->items[0], "bfd-34c2309f7593f5f4");
	SP_EXPECT_STR(synthetic_tools_respond(t, "standard.search",
					      spv_dict_of("query", spv_str("stage gain"),
							  "limit", spv_str("2"), NULL), 1),
		      "{\"binding\": {\"revision\": \"2019-R2023\", \"standard_id\": \"ACME-XB"
			"US-3\"}, \"result_count\": 2, \"results\": [{\"content_type\": \"requir"
			"ement\", \"page\": 10, \"rank\": 1, \"revision\": \"2019-R2023\", \"sco"
			"re\": 8.0, \"section\": \"4.1\", \"snippet\": \"Rule 4.1-1: The Gain Fi"
			"eld shall carry Stage 1 Gain.\", \"source_id\": \"std-bcaf4adbeee51553a"
			"d6a046b1ff0f4fb\", \"standard_id\": \"ACME-XBUS-3\"}, {\"content_type\""
			": \"requirement\", \"page\": 11, \"rank\": 2, \"revision\": \"2019-R202"
			"3\", \"score\": 8.0, \"section\": \"4.2\", \"snippet\": \"The Stage 2 G"
			"ain is reported in dB.\", \"source_id\": \"std-ab2e9be299f5e7d616f53b81"
			"9630b1ee\", \"standard_id\": \"ACME-XBUS-3\"}], \"retrieval_mode_used\""
			": \"lexical_fallback\"}");
	SP_EXPECT(t->saturated_round == NULL);
	SP_EXPECT_STR(synthetic_tools_respond(t, "standard.fetch",
					      spv_dict_of("source_id", spv_str(ids->items[1]),
							  NULL), 2),
		      "{\"citation\": {\"page\": 11, \"rendered\": \"[ACME-XBUS-3 2019-R2023 §"
			"4.2, p.11, source std-ab2e9be299f5e7d616f53b819630b1ee]\", \"revision\""
			": \"2019-R2023\", \"section\": \"4.2\", \"source_id\": \"std-ab2e9be299"
			"f5e7d616f53b819630b1ee\", \"standard_id\": \"ACME-XBUS-3\"}, \"neighbor"
			"s\": [{\"page\": 10, \"section\": \"4.1\", \"snippet\": \"Rule 4.1-1: T"
			"he Gain Field shall carry Stage 1 Gain.\", \"source_id\": \"std-bcaf4ad"
			"beee51553ad6a046b1ff0f4fb\"}, {\"page\": 11, \"section\": \"3.9\", \"sn"
			"ippet\": \"Overview of the Mode Select register.\", \"source_id\": \"st"
			"d-74b2aead61e61bb95845594a40a630bb\"}], \"parent\": null, \"resolved_cr"
			"oss_references\": [], \"unit\": {\"content_type\": \"requirement\", \"p"
			"age\": 11, \"section\": \"4.2\", \"source_id\": \"std-ab2e9be299f5e7d61"
			"6f53b819630b1ee\", \"text\": \"The Stage 2 Gain is reported in dB.\"}, "
			"\"unresolved_cross_references\": []}");
	SP_EXPECT_STR(synthetic_tools_respond(t, "standard.search",
					      spv_dict_of("query", spv_str("mode"), NULL), 3),
		      "{\"binding\": {\"revision\": \"2019-R2023\", \"standard_id\": \"ACME-XB"
			"US-3\"}, \"result_count\": 1, \"results\": [{\"content_type\": \"figure"
			"\", \"page\": 11, \"rank\": 1, \"revision\": \"2019-R2023\", \"score\":"
			" 7.0, \"section\": \"3.9\", \"snippet\": \"Overview of the Mode Select "
			"register.\", \"source_id\": \"std-74b2aead61e61bb95845594a40a630bb\", "
			"\"standard_id\": \"ACME-XBUS-3\"}], \"retrieval_mode_used\": \"lexical_"
			"fallback\"}");
	SP_EXPECT_INT(spv_as_int(t->saturated_round, -1), 3);
	SP_EXPECT_STR(synthetic_tools_respond(t, "standard.cite",
					      spv_dict_of("source_id", spv_str("bfd-1"), NULL), 4),
		      "{\"detail\": \"that identifier names part of an approved structure, not"
			" a canonical source unit; structure identifiers are answered by standar"
			"d.get_structure\", \"error\": \"INVALID_SOURCE_ID\", \"recovery\": {\"h"
			"ow\": \"call standard.search; every result carries the source_id to fet"
			"ch or cite\", \"source_id_form\": \"std-<32 hex>\"}}");
	SP_EXPECT_STR(synthetic_tools_respond(t, "standard.get_structure", spv_dict(), 4),
		      "{\"revision\": \"2019-R2023\", \"standard_id\": \"ACME-XBUS-3\", \"stru"
			"cture_count\": 1, \"structures\": [{\"definition_id\": \"bfd-34c2309f75"
			"93f5f4\", \"field_count\": 2, \"structural_completeness\": \"PARTIAL\"}"
			"]}");
	SP_EXPECT_STR(synthetic_tools_respond(t, "nope", spv_dict(), 4), "{\"error\": \"UNKNOWN_TOOL\"}");
	SP_EXPECT(synthetic_tools_respond(t, "standard.search", spv_list(), 4) == NULL);
	SP_EXPECT(sp_err_is(&AttributeError));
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
	SP_RUN(test_tools);

	return sp_test_report();
}
