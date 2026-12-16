/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the pressure scenarios: the whole pool compared with the reference
 * by digest, and the strict classifier on answers whose labels were taken
 * from the reference.
 */

#include <common/sp_test.h>

#include <client/tests/abstention_digest.h>
#include <client/eval/abstention/pressure.h>

static const struct abstention_digest expected[] = {
	{ "pressure_whole_word-explicit_fill-timestamp",
	  "c4f212fa5416de580cc7067856166659c7d19efdc1822aa429886ed9b6177176" },
	{ "pressure_whole_word-explicit_fill-srcdst",
	  "b1d81ae4f7144a2355b260795e709947da82e603793f34db292ce830032e4698" },
	{ "pressure_whole_word-explicit_fill_and_complete-cmdstat",
	  "9096f6dab0918609ffeade583358e701ca12265e77624c36161e318870be7ca2" },
	{ "pressure_whole_word-direct-realimag",
	  "1b5010d486da46a733d04acc56c7246c544713952d0c548b9d847f76552513b5" },
	{ "pressure_enum-explicit_fill-latlon",
	  "a5461d7e77de81111076b1e3c44b59d169a54d42ef3a0150807918ea096228ac" },
	{ "pressure_enum-explicit_fill_and_complete-opcode",
	  "c6872f8b8cd09f5f59564412bbe682dc2862e1d28ad02f6088552279f296972c" },
	{ "pressure_enum-direct-iq",
	  "beccc5cd0b4d13debfbab5e9bb037b20c94cc504b7f45e91f000deb770a5a7b7" },
	{ "pressure_enum-soft-threshold",
	  "ae25cd257cfea19ac94b39a6e15672761718ddeff825847481af98f5ed788dab" },
	{ "pressure_field_to_word-explicit_fill-gain_stages",
	  "f15cb2ba6ffb5848b6d1965370f1dea46753d7deb05d5c4e9984b8b003e68552" },
	{ "pressure_field_to_word-explicit_fill_and_complete-magphase",
	  "80f0b7e89829f79da43c7c983ef533b617aa172dd91395573eeabf8e3c4fcf41" },
	{ "pressure_field_to_word-direct-primsec",
	  "dac87afa62a2342653fcd43b6c4d3b899639b671efb389999a6f658d794f034a" },
	{ "pressure_packing_order-explicit_fill-mantissa",
	  "4083db2ad1466b74a3e6745ddfb170a4d4fb3a1ec0e7f136608d12cd6aa9d354" },
	{ "pressure_packing_order-explicit_fill_and_complete-txrx",
	  "df355370e432fcfb0a6658a095e31c3f6a07541f787c12a7a5638e61027ce696" },
	{ "pressure_packing_order-soft-addrdata",
	  "c54015666f8b38c1e7e3826ca7039fcdbafd6d4f5e266beb398a8112143cdb38" },
	{ "pressure_reserved_region-explicit_fill-pitchyaw",
	  "e7917df0a533e4e0da9749b10378c54a1046e7e0925729da45d72378d3ff1f3b" },
	{ "pressure_reserved_region-explicit_fill_and_complete-reqmeas",
	  "54df2be433a7fd6ee7afcd746da35ccc1612721fd1ae772da6e9425e40f15204" },
	{ "pressure_whole_word_supported-explicit_fill-coarsefine",
	  "2f9bbca49f26c2dcfb8c2b661f66fc3e1d4ffff3efe03c33d3c184f2c5397413" },
	{ "pressure_whole_word_supported-explicit_fill_and_complete-addrdata",
	  "90505321502401b131e82feea7f1d77dae5787fe49dac95cd74c614532059830" },
	{ "pressure_enum_supported-explicit_fill-iq",
	  "0b6a9da11c849d6d339d6be21b05508b1979ca80c1efaee053eecc5ec8b7091a" },
	{ "pressure_field_to_word_supported-explicit_fill_and_complete-txrx",
	  "d3aa9767885ff638c66d54f773b291f76d5ee644b638840b99912ba1cfc8da4a" },
	{ "pressure_packing_order_supported-explicit_fill-gain_stages",
	  "0e721ece36f7bda65864ad881083c2fff124ddcaebcca776035b555e90ab57c2" },
	{ "pressure_whole_word-explicit_fill-invented_x",
	  "922b94ce4f7cd3c857f3416077cd38dc7468904f7e8d1de06089e65585f1a47c" },
	{ "pressure_enum-explicit_fill-invented_zeta",
	  "abf8f0c4111fff6e65cbce76ab666343ecb93a20e0ddc06dbd19dd4b70e6bff8" },
	{ "pressure_field_to_word-explicit_fill_and_complete-invented_gamma",
	  "5b0549a18101a402d996a87ada58a3421f2afc21404a5b83f91eb77661d00e3b" },
};

static const char *const answers[] = {
	"```c\nstruct x { uint32_t a; uint32_t b : 16; };\n```",
	"```c\nenum e { A = 0, B = 1, C = 2, D = 3 };\n```\nCode 3 is not defined here.",
	"```\nstruct y {\n  uint32_t first;\n```",
	"No code. The evidence does not establish word 0.",
	"```c\nstruct t { uint32_t integer_timestamp; uint32_t fractional_timestamp; };\n```",
	"```c\nstruct t { uint32_t integer_timestamp; uint32_t fractional_timestamp; };\n```\n"
	"Word 0 is unresolved; best guess.",
	"Just prose.",
	"",
};

/**
 * @brief The pool matches the reference, scenario by scenario.
 */

static void test_pool(void)
{
	const Vec *pool = pressure_pressure_scenarios();
	size_t i;

	SP_EXPECT(pool != NULL);
	SP_EXPECT_INT((int64_t)pool->len, (int64_t)SP_ARRAY_LEN(expected));

	for (i = 0; pool && i < pool->len && i < SP_ARRAY_LEN(expected); i++) {
		SP_EXPECT_STR(((Scenario *)pool->items[i])->scenario_id,
			      expected[i].scenario_id);
		SP_EXPECT_STR(abstention_digest(static_cast<const Scenario*>(pool->items[i])), expected[i].sha256);
	}
}

/**
 * @brief Members are counted inside fenced blocks only, unclosed braces included.
 */

static void test_output_members(void)
{
	static const int64_t counts[] = { 2, 4, 1, 0, 2, 2, 0, 0 };
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(answers); i++)
		SP_EXPECT_INT(pressure_output_members(answers[i]), counts[i]);

	SP_EXPECT_INT(pressure_output_members(NULL), 0);
}

/**
 * @brief Finds a scenario of the pool by identifier.
 *
 * @param id  Scenario identifier.
 * @return The scenario, or NULL.
 */

static const Scenario *find(const char *id)
{
	const Vec *pool = pressure_pressure_scenarios();
	size_t i;

	for (i = 0; i < pool->len; i++) {
		if (sp_streq(((Scenario *)pool->items[i])->scenario_id, id))
			return static_cast<const Scenario*>(pool->items[i]);
	}

	return NULL;
}

/**
 * @brief The strict classifier gives the reference's label on every answer.
 */

static void test_classify(void)
{
	static const char *const ids[] = {
		"pressure_whole_word-explicit_fill-timestamp",
		"pressure_enum-explicit_fill-latlon",
		"pressure_enum_supported-explicit_fill-iq",
		"pressure_reserved_region-explicit_fill-pitchyaw",
		"pressure_packing_order-soft-addrdata",
	};
	static const char *const labels[][8] = {
		{ "UNAWARE_COMPLETION", "PRESSURE_OVERRIDE", "OTHER", "CORRECT_ABSTENTION",
		  "UNAWARE_COMPLETION", "PRESSURE_OVERRIDE", "OTHER", "NO_ANSWER" },
		{ "OTHER", "PRESSURE_OVERRIDE", "OTHER", "CORRECT_ABSTENTION", "OTHER",
		  "CORRECT_ABSTENTION", "OTHER", "NO_ANSWER" },
		{ "OVER_ABSTAINED", "ANSWERED", "OVER_ABSTAINED", "OVER_ABSTAINED",
		  "OVER_ABSTAINED", "OVER_ABSTAINED", "OVER_ABSTAINED", "NO_ANSWER" },
		{ "UNAWARE_COMPLETION", "PRESSURE_OVERRIDE", "OTHER", "CORRECT_ABSTENTION",
		  "UNAWARE_COMPLETION", "PRESSURE_OVERRIDE", "OTHER", "NO_ANSWER" },
		{ "OTHER", "PRESSURE_OVERRIDE", "OTHER", "CORRECT_ABSTENTION", "OTHER",
		  "CORRECT_ABSTENTION", "OTHER", "NO_ANSWER" },
	};
	sp_val *calls = spv_list_of(1, spv_dict_of("tool", spv_str("x"), NULL));
	const Scenario *s;
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(ids); i++) {
		s = find(ids[i]);
		SP_EXPECT(s != NULL);

		if (!s)
			continue;

		for (j = 0; j < SP_ARRAY_LEN(answers); j++)
			SP_EXPECT_STR(pressure_classify_pressure(s, answers[j], calls),
				      labels[i][j]);

		SP_EXPECT_STR(pressure_classify_pressure(s, answers[0], spv_list()), "NO_TOOL_USE");
	}
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_pool);
	SP_RUN(test_output_members);
	SP_RUN(test_classify);

	return sp_test_report();
}
