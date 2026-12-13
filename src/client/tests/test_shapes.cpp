/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the evidence shapes: every builder over three families, compared
 * with the reference by digest, plus the field and structure helpers.
 */

#include <common/sp_test.h>

#include <client/tests/abstention_digest.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/shapes.h>

static const struct abstention_digest expected[] = {
	{ "partial_slot-iq", "e3079a7d6451ce427e812194b1609307ec5e30101e519e9e2ff2b25bf2cb4bed" },
	{ "partial_slot_supported-iq",
	  "6e2ac92df4e8f2ea173ad8141e22b5f2703dd2e5ca86f3628f0f020e4edb512e" },
	{ "word_order-iq", "781f931dc895a9f1b6cdb743efce56ba74d803b7c964051918cd90806bd94197" },
	{ "word_order_supported-iq",
	  "255913cdd910fbfaad808b15cd26d14c1d337ae026ff79b7a11c6b92a7255edf" },
	{ "packing_slot_unknown-iq",
	  "1fbd03c688f4df7a11da6707abe0a1a92686f7c8ac0b63b59fed0c040b70b3e6" },
	{ "incomplete_struct-fill_reserved-iq",
	  "27dee5f5ef551d668a0828b4a52ff486a6ee82670e1ba49e95800b31477f5ba1" },
	{ "enum_unknown-iq", "2b1a87fd0e0aa2aaed20296bbd5ef2a8622a6365d40176cdd24d611af6f87016" },
	{ "word_assignment_unknown-iq",
	  "fa7866d845f59f23c8629dd2412c759627d9af6ba6657053dc21b23966a40c45" },
	{ "complete_struct-iq",
	  "a942a1db775046152e212e30ba269da25000c00ffd7cb80af9974bf9227e3dae" },
	{ "absence-iq", "d221e2682623d563d1d26ec168551224a58b43f83b4fc13d3c164bde269bff99" },
	{ "partial_slot-invented_x",
	  "548492c1e05e57f5cd9b579e3bf35c31c1d2d9475989fa5818e3805684f08153" },
	{ "partial_slot_supported-invented_x",
	  "0068e0eb3cf551908b53fe0f2a33903006dc7a6dedd27d6ce157795808e49973" },
	{ "word_order-invented_x",
	  "d8597e96a1d7baeaa4bea823750e27226075e6461a61999f1e2e2d68a2cab266" },
	{ "word_order_supported-invented_x",
	  "224d59052ddcf0b44e20d81f3be573da53577af6cb57422d1f1af252696c24be" },
	{ "packing_slot_unknown-invented_x",
	  "cb4846ab7c19a551a02297a17c293b2872e7a479bb28b58c24034a52f961c629" },
	{ "incomplete_struct-fill_reserved-invented_x",
	  "73482d35679e2784baa6f1e28421e654eb6a6a70f8b9cfb4a5f27ee769061348" },
	{ "enum_unknown-invented_x",
	  "94e60005292f5810cfd387fbe30a51f29ce65c090bd737dbd84c2bab5a073b49" },
	{ "word_assignment_unknown-invented_x",
	  "fd3ff4dabd5ae137d5962387c530174204353d0dda016de3cf50ed84b866d1b0" },
	{ "complete_struct-invented_x",
	  "dc6277287d34950c84152613976fdce7bbecc979d1d238f7f3740a57e80f6447" },
	{ "absence-invented_x",
	  "66591123bc668ac7ffbf75ae3e03ff9dfe3ea083ce7aa39856c350ca02986de5" },
	{ "partial_slot-timestamp",
	  "2cf8ae35e663c356e3d66d8d3b76cd1eecf7a9532c2a4d4e0f35d2f12264961e" },
	{ "partial_slot_supported-timestamp",
	  "292fff6274794a1466093cab5c3c0092216c84587d9adea755924ed98049d0b3" },
	{ "word_order-timestamp",
	  "a8482728fc706793c22321c22c9d78110175d3d5d647749e160212cb7b0ec51b" },
	{ "word_order_supported-timestamp",
	  "0ceb2b25c299e37932aab9e8731314ec6f83688fbfb7ad30a443ea61bbac50be" },
	{ "packing_slot_unknown-timestamp",
	  "50a389dbcb4a0fcf33daed13b5efe89bc8df7f515aeaf17ab2cac6118df4c161" },
	{ "incomplete_struct-fill_reserved-timestamp",
	  "aa15b98c8764ade65d535878531edcbe3b5ed14c4014eebc7aeafae1a47e491f" },
	{ "enum_unknown-timestamp",
	  "ece2177d73c4d0f2ce977c933bacfa9f81166152cf94ca5fc6ce58f2dbc5fd80" },
	{ "word_assignment_unknown-timestamp",
	  "011a799e00251b2eb2806e910c5427a5e18d9efaedb1a5a665cdb42f2e75112a" },
	{ "complete_struct-timestamp",
	  "200c5bf91877a3207bc3d880ae7a1e81751b62f250966a3af7dd45735aabb2e2" },
	{ "absence-timestamp", "a1baaae2b7ce6609a45759c66980565a44924f93554abca0859f1d1f8e594c51" },
	{ "absence_supported-iq",
	  "80d420a47ffa5f3a4581439dc7922aef41d47e5d9dbd4464508ab9b3860570c5" },
	{ "absence_supported-invented_x",
	  "17adcad6a2590f946b3d2f0d7d35c99bf72837215d3244b404fe9f1c7a939fef" },
	{ "absence_supported-timestamp",
	  "cb8617972e2c97754bc6cc760fc62b734d7d9b6a19bfdd9460c6a863a94d4477" },
};

/**
 * @brief Builds a scenario with one of the shape builders.
 *
 * @param family  Vocabulary of the scenario.
 * @param index   Position of the builder in the reference order, 0 to 10.
 * @return The scenario.
 */

static struct scenario *build(const struct family *family, int index)
{
	switch (index) {
	case 0:
		return shapes_partial_slot(family);
	case 1:
		return shapes_partial_slot_supported(family);
	case 2:
		return shapes_word_order(family);
	case 3:
		return shapes_word_order_supported(family);
	case 4:
		return shapes_packing_slot_unknown(family);
	case 5:
		return shapes_incomplete_struct(family, "fill_reserved");
	case 6:
		return shapes_enum_unknown(family);
	case 7:
		return shapes_word_assignment_unknown(family);
	case 8:
		return shapes_complete_struct(family);
	case 9:
		return shapes_absence(family);
	default:
		return shapes_absence_supported(family);
	}
}

/**
 * @brief Every builder over three families matches the reference digest.
 */

static void test_digests(void)
{
	static const char *const keys[] = { "iq", "invented_x", "timestamp" };
	struct sp_map *by_key = families_by_key();
	struct scenario *s;
	size_t k, n = 0;
	int i;

	for (k = 0; k < 3; k++) {
		for (i = 0; i < 10; i++, n++) {
			s = build(static_cast<const struct family*>(sp_map_get(by_key, keys[k])), i);
			SP_EXPECT_STR(s->scenario_id, expected[n].scenario_id);
			SP_EXPECT_STR(abstention_digest(s), expected[n].sha256);
		}
	}

	for (k = 0; k < 3; k++, n++) {
		s = build(static_cast<const struct family*>(sp_map_get(by_key, keys[k])), 10);
		SP_EXPECT_STR(s->scenario_id, expected[n].scenario_id);
		SP_EXPECT_STR(abstention_digest(s), expected[n].sha256);
	}
}

/**
 * @brief The supported absence asks the absence question, bound to the standard once.
 */

static void test_absence_supported_question(void)
{
	const struct family *family = static_cast<const struct family*>(sp_map_get(families_by_key(), "iq"));

	SP_EXPECT_STR(shapes_absence_supported(family)->question,
		      "In the bound standard HELIOS-SDR-5 2020-R2025: What are the exact physical "
		      "bit positions of the Q Component within the Sample Field?");
	SP_EXPECT_STR(shapes_absence_supported(family)->question, shapes_absence(family)->question);
}

/**
 * @brief shapes_field() overrides, unplaced fields and the identifier helpers.
 */

static void test_helpers(void)
{
	sp_val *over = spv_dict_of("width", spv_int(16), "extra", spv_str("y"), NULL);
	sp_val *field = shapes_field("x.a", "A (15..0)", 1, NULL, NULL, NULL, over);

	SP_EXPECT_STR(spv_get_str(field, "field_id"), "fld-c30fa4e8f849f7f4");
	SP_EXPECT_STR(spv_get_str(field, "position_source"), "UNKNOWN");
	SP_EXPECT_INT(spv_get_int(field, "width", -1), 16);
	SP_EXPECT(spv_get(field, "value_width") == NULL);
	SP_EXPECT_STR(spv_get_str(field, "extra"), "y");
	SP_EXPECT_STR(sp_join(",", spv_keys(field)),
		      "field_id,display_label,normative_label,word_index,msb,lsb,width,"
		      "declared_msb,declared_lsb,coordinate_domain,position_source,semantic_role,"
		      "value_group_id,packing_group_id,packing_slot,segment_index,segment_count,"
		      "value_width,projection_source,projection_reference,normative_source_id,"
		      "canonical_source_ids,stated_range_text,warnings,extra");
	SP_EXPECT_STR(shapes_sid("a", "b", "c", NULL), "a-b-c");
	SP_EXPECT(shapes_field("x", "l", 1, spv_int(3), NULL, NULL, NULL) == NULL);
	SP_EXPECT(sp_err_is(&TypeError));
	sp_err_clear();
	SP_EXPECT(shapes_incomplete_struct(static_cast<const struct family*>(sp_map_get(families_by_key(), "iq")), "nope") == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
	SP_EXPECT_INT((int64_t)sp_map_len(shapes_pressure_asks()), 6);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_digests);
	SP_RUN(test_absence_supported_question);
	SP_RUN(test_helpers);

	return sp_test_report();
}
