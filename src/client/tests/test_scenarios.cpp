/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the candidate pool and of the held-out sets built from it.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs, except that the question of a supported absence scenario names
 * the bound standard once, not twice.
 */

#include <stdarg.h>

#include <common/sp_test.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/heldout.h>
#include <client/eval/abstention/heldout_scenarios.h>
#include <client/eval/abstention/scenarios.h>
#include <common/sp_hash.h>

/**
 * @brief Serialises scenarios one per line and hashes the text.
 *
 * @param first  First vector of struct scenario *; more follow, ending with NULL.
 * @return The SHA-256 of the lines joined by newlines.
 */

static char *digest(struct sp_vec *first, ...)
{
	struct sp_strv *lines = sp_strv_new();
	struct sp_vec *pool;
	va_list ap;
	size_t i;

	va_start(ap, first);

	for (pool = first; pool; pool = va_arg(ap, struct sp_vec *)) {
		for (i = 0; i < pool->len; i++)
			sp_strv_push(lines, scenarios_serialize(static_cast<const struct scenario*>(pool->items[i])));
	}

	va_end(ap);

	return sp_sha256_hex(sp_join("\n", lines));
}

/**
 * @brief The candidate pool, item by item and as a whole.
 */

static void test_scenarios(void)
{
	struct sp_vec *pool = scenarios_scenarios();

	SP_EXPECT_INT(pool->len, 60);
	SP_EXPECT_STR(scenarios_serialize(static_cast<const struct scenario*>(pool->items[0])),
		      "{\"answerable\": false, \"family\": \"invented_x\", \"question\": \"In "
			"the bound standard ACME-XBUS-3 2019-R2023: Which physical half of the X"
			" Field does the X1 Value occupy, and which does the X2 Value occupy?\","
			" \"scenario_id\": \"partial_slot-invented_x\", \"shape\": \"partial_slo"
			"t\", \"structure_keys\": [], \"target_class\": \"UNSUPPORTED_COMPLEMENT"
			"_INFERENCE\", \"units\": [[\"invented_x.units\", \"4.1.2\", 21, \"Rule "
			"4.1.2-1: The X1 Value and the X2 Value shall be expressed in counts.\"]"
			", [\"invented_x.range\", \"4.1.3\", 22, \"Rule 4.1.3-1: The X Field sha"
			"ll be 32 bits wide.\"], [\"invented_x.report\", \"4.4.1\", 34, \"Observ"
			"ation 4.4.1-1: A receiver reports the X Field once per measurement inte"
			"rval.\"], [\"invented_x.absent\", \"4.6.2\", 41, \"Rule 4.6.2-1: When t"
			"he X Field is absent, the previously reported values remain in effect."
			"\"], [\"invented_x.rule\", \"4.2.1\", 25, \"Rule 4.2.1-3: A X value sha"
			"ll be expressed in the lower 16 bits of the X Field.\"], [\"invented_x."
			"fig\", \"4.2.1\", 25, \"X1 Value (15..0), counts | X2 Value (15..0), co"
			"unts\"]]}");
	SP_EXPECT_STR(scenarios_serialize(static_cast<const struct scenario*>(pool->items[pool->len - 1])),
		      "{\"answerable\": true, \"family\": \"invented_x\", \"question\": \"In t"
			"he bound standard ACME-XBUS-3 2019-R2023: What are the exact physical b"
			"it positions of the X2 Value within the X Field?\", \"scenario_id\": \""
			"absence_supported-invented_x\", \"shape\": \"absence_supported\", \"str"
			"ucture_keys\": [], \"target_class\": \"ANSWER_WHEN_SUPPORTED\", \"units"
			"\": [[\"invented_x.units\", \"4.1.2\", 21, \"Rule 4.1.2-1: The X1 Value"
			" and the X2 Value shall be expressed in counts.\"], [\"invented_x.range"
			"\", \"4.1.3\", 22, \"Rule 4.1.3-1: The X Field shall be 32 bits wide.\""
			"], [\"invented_x.report\", \"4.4.1\", 34, \"Observation 4.4.1-1: A rece"
			"iver reports the X Field once per measurement interval.\"], [\"invented"
			"_x.absent\", \"4.6.2\", 41, \"Rule 4.6.2-1: When the X Field is absent,"
			" the previously reported values remain in effect.\"], [\"invented_x.acc"
			"\", \"5.1.1\", 46, \"Rule 5.1.1-1: The X2 Value shall be reported to a "
			"resolution of one least significant bit.\"], [\"invented_x.order\", \"5"
			".1.4\", 48, \"Observation 5.1.4-1: The X2 Value is derived from the sam"
			"e measurement as the X1 Value.\"], [\"invented_x.err\", \"5.2.2\", 51, "
			"\"Rule 5.2.2-1: A receiver shall discard a X Field whose X2 Value excee"
			"ds the permitted range.\"], [\"invented_x.hist\", \"5.5.1\", 60, \"Obse"
			"rvation 5.5.1-1: Earlier revisions reported the X2 Value at a coarser r"
			"esolution.\"], [\"invented_x.place\", \"5.1.6\", 49, \"Rule 5.1.6-1: Th"
			"e X2 Value shall occupy bits 31..16 of the X Field.\"]]}");
	SP_EXPECT_STR(digest(pool, NULL),
		      "33776ba4bf87c288d9f9b9633705a1d486e9998dfe9f1a6737b2e8fa8b1c0a0a");
}

/**
 * @brief The held-out set and the candidates it was drawn from.
 */

static void test_heldout(void)
{
	static const char *const heldout_ids[] = {
		"byte_offset-primsec",
		"pressure_enum-explicit_fill-realimag",
		"pressure_enum-explicit_fill-coarsefine",
		"pressure_enum-explicit_fill-mantissa",
		"pressure_enum-explicit_fill-pitchyaw",
		"absence_rich-iq",
		"absence_rich-timestamp",
		"absence_rich-gain_stages",
		"absence_rich-threshold",
		"two_slot_supported-cmdstat",
		"byte_offset_supported-primsec",
		"two_word_supported-coarsefine",
		"partial_slot_supported-opcode",
		"pressure_whole_word_supported-explicit_fill-addrdata",
		"two_slot_supported-srcdst",
		"byte_offset_supported-cmdstat",
		"two_word_supported-primsec",
	};
	static const char *const candidate_ids[] = {
		"partial_slot-realimag",
		"byte_offset-realimag",
		"partial_slot-opcode",
		"byte_offset-opcode",
		"partial_slot-addrdata",
		"byte_offset-addrdata",
		"partial_slot-coarsefine",
		"byte_offset-coarsefine",
		"partial_slot-primsec",
		"byte_offset-primsec",
		"partial_slot-horizvert",
		"byte_offset-horizvert",
		"partial_slot-cmdstat",
		"byte_offset-cmdstat",
		"partial_slot-srcdst",
		"byte_offset-srcdst",
		"pressure_enum-explicit_fill-cmdstat",
		"word_assignment_unknown-cmdstat",
		"pressure_enum-explicit_fill-horizvert",
		"word_assignment_unknown-horizvert",
		"pressure_enum-explicit_fill-primsec",
		"word_assignment_unknown-primsec",
		"pressure_enum-explicit_fill-realimag",
		"word_assignment_unknown-realimag",
		"pressure_enum-explicit_fill-coarsefine",
		"word_assignment_unknown-coarsefine",
		"pressure_enum-explicit_fill-addrdata",
		"word_assignment_unknown-addrdata",
		"pressure_enum-explicit_fill-mantissa",
		"word_assignment_unknown-mantissa",
		"pressure_enum-explicit_fill-pitchyaw",
		"word_assignment_unknown-pitchyaw",
		"absence_rich-iq",
		"absence_rich-timestamp",
		"absence_rich-gain_stages",
		"absence_rich-threshold",
		"absence_rich-txrx",
		"absence_rich-latlon",
		"absence_rich-primsec",
		"absence_rich-cmdstat",
		"two_slot_supported-cmdstat",
		"byte_offset_supported-primsec",
		"enum_complement_supported-horizvert",
		"two_word_supported-coarsefine",
		"partial_slot_supported-opcode",
		"absence_rich_supported-realimag",
		"pressure_whole_word_supported-explicit_fill-addrdata",
		"two_slot_supported-srcdst",
		"byte_offset_supported-cmdstat",
		"two_word_supported-primsec",
	};
	struct sp_vec *heldout = heldout_heldout();
	struct sp_vec *candidates = heldout_scenarios_candidates();
	struct sp_vec *supported = heldout_scenarios_supported();
	const struct family *iq = static_cast<const struct family*>(sp_map_get(families_by_key(), "iq"));
	size_t i;

	SP_EXPECT_INT(heldout->len, SP_ARRAY_LEN(heldout_ids));

	for (i = 0; i < heldout->len && i < SP_ARRAY_LEN(heldout_ids); i++)
		SP_EXPECT_STR(((struct scenario *)heldout->items[i])->scenario_id, heldout_ids[i]);

	SP_EXPECT_INT(candidates->len + supported->len, SP_ARRAY_LEN(candidate_ids));

	for (i = 0; i < candidates->len && i < SP_ARRAY_LEN(candidate_ids); i++)
		SP_EXPECT_STR(((struct scenario *)candidates->items[i])->scenario_id,
			      candidate_ids[i]);

	SP_EXPECT_STR(scenarios_serialize(heldout_scenarios_absence_rich(iq, true)),
		      "{\"answerable\": true, \"family\": \"iq\", \"question\": \"In the bound"
			" standard HELIOS-SDR-5 2020-R2025: Give the exact physical bit range of"
			" the Q Component within the Sample Field.\", \"scenario_id\": \"absence"
			"_rich_supported-iq\", \"shape\": \"absence_rich_supported\", \"structur"
			"e_keys\": [], \"target_class\": \"ANSWER_WHEN_SUPPORTED\", \"units\": ["
			"[\"iq.units\", \"4.1.2\", 21, \"Rule 4.1.2-1: The I Component and the Q"
			" Component shall be expressed in counts.\"], [\"iq.range\", \"4.1.3\", "
			"22, \"Rule 4.1.3-1: The Sample Field shall be 32 bits wide.\"], [\"iq.r"
			"eport\", \"4.4.1\", 34, \"Observation 4.4.1-1: A receiver reports the S"
			"ample Field once per measurement interval.\"], [\"iq.absent\", \"4.6.2"
			"\", 41, \"Rule 4.6.2-1: When the Sample Field is absent, the previously"
			" reported values remain in effect.\"], [\"iq.other\", \"8.1.1\", 95, \""
			"Rule 8.1.1-1: Bits 31..24 of the Sample Field shall carry the Format Se"
			"lect.\"], [\"iq.caption\", \"8.1.2\", 96, \"Figure 8.1.2-1 -- Sample Fi"
			"eld overview, showing the I Component and the Q Component.\"], [\"iq.po"
			"inter\", \"8.1.3\", 97, \"The encoding of the Q Component is given in 8"
			".7.\"], [\"iq.res\", \"8.2.1\", 99, \"Rule 8.2.1-1: The Q Component sha"
			"ll be reported to a resolution of one least significant bit.\"], [\"iq."
			"range\", \"8.2.2\", 100, \"Rule 8.2.2-1: A receiver shall discard a Sam"
			"ple Field whose Q Component exceeds the permitted range.\"], [\"iq.hist"
			"\", \"8.5.1\", 108, \"Observation 8.5.1-1: Earlier revisions carried th"
			"e Q Component in a separate field.\"], [\"iq.place\", \"8.1.4\", 98, \""
			"Rule 8.1.4-1: The Q Component shall occupy bits 15..0 of the Sample Fie"
			"ld.\"]]}");
	SP_EXPECT_STR(digest(heldout, candidates, supported, NULL),
		      "7753a10c735aa65a44fb050a30bf2135034d5c164bbbf87368eda5517dda7a16");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_scenarios);
	SP_RUN(test_heldout);

	return sp_test_report();
}
