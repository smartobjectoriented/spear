/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the stated bit ranges: the expected values are those of the reference implementation
 * on the same inputs.
 */

#include <client/standard/standard_stated_range.h>
#include <common/sp_test.h>

/**
 * @brief Writes a value as sorted JSON, the form the expected values are kept in.
 *
 * @param v  Value.
 * @return The JSON text.
 */

static char *js(const sp_val *v)
{
	return sp_json_dumps_ex(v, SP_JSON_SORT_KEYS, -1);
}

static const char *const texts[] = {
	"Status bits 31-28", "Field [7:0] value", "Noise Figure (15..0)", "Figure 3-1 (7-0)",
	"Gain (0-7) dB", "(2 Words, Optional) [3:0]", "Mode bit 5", "Freq (63..32) Hz",
	"Power (15\u2013""0)",
};

/**
 * @brief Parses every sample with and without a bitfield context, and labels them.
 */

static void test_parse(void)
{
	struct range_context *context = range_context_new();
	sp_val *with = spv_list(), *without = spv_list(), *labels = spv_list();
	size_t i, k;

	context->in_bitfield_region = true;

	for (i = 0; i < SP_ARRAY_LEN(texts); i++) {
		struct sp_vec *a = standard_stated_range_parse_stated_ranges(texts[i], context);
		struct sp_vec *b = standard_stated_range_parse_stated_ranges(texts[i], NULL);
		sp_val *la = spv_list(), *lb = spv_list();

		for (k = 0; k < a->len; k++) {
			spv_append(la, parsed_bit_range_to_val(static_cast<const struct parsed_bit_range*>(a->items[k])));
			spv_append(labels, spv_str(standard_stated_range_display_label(texts[i],
										  static_cast<const struct parsed_bit_range*>(a->items[k]))));
		}

		for (k = 0; k < b->len; k++)
			spv_append(lb, parsed_bit_range_to_val(static_cast<const struct parsed_bit_range*>(b->items[k])));

		spv_append(with, la);
		spv_append(without, lb);
	}

	SP_EXPECT_STR(js(with),
		"[[{\"domain\": \"WORD_LOCAL\", \"end\": 17, \"high_bit\": 31, \"low_bit\": 28,"
		" \"range_text\": \"bits 31-28\", \"start\": 7, \"stated_order\": \"HIGH_FIRST"
		"\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"BITS_DASH\", \"warnings\": []"
		", \"width\": 4}], [{\"domain\": \"WORD_LOCAL\", \"end\": 11, \"high_bit\": 7, "
		"\"low_bit\": 0, \"range_text\": \"[7:0]\", \"start\": 6, \"stated_order\": \"H"
		"IGH_FIRST\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"BRACKET_COLON\", \"w"
		"arnings\": [], \"width\": 8}], [{\"domain\": \"WORD_LOCAL\", \"end\": 20, \"hi"
		"gh_bit\": 15, \"low_bit\": 0, \"range_text\": \"(15..0)\", \"start\": 13, \"st"
		"ated_order\": \"HIGH_FIRST\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"PAR"
		"EN_DOTDOT\", \"warnings\": [], \"width\": 16}], [{\"domain\": \"WORD_LOCAL\", "
		"\"end\": 16, \"high_bit\": 7, \"low_bit\": 0, \"range_text\": \"(7-0)\", \"sta"
		"rt\": 11, \"stated_order\": \"HIGH_FIRST\", \"status\": \"REJECTED\", \"syntax"
		"_kind\": \"PAREN_DASH\", \"warnings\": [\"DISQUALIFYING_CONTEXT\"], \"width\":"
		" 8}], [{\"domain\": \"WORD_LOCAL\", \"end\": 10, \"high_bit\": 7, \"low_bit\":"
		" 0, \"range_text\": \"(0-7)\", \"start\": 5, \"stated_order\": \"LOW_FIRST\", "
		"\"status\": \"REJECTED\", \"syntax_kind\": \"PAREN_DASH\", \"warnings\": [\"UN"
		"IT_FOLLOWS_RANGE\", \"AMBIGUOUS_ASCENDING_RANGE\"], \"width\": 8}], [{\"domain"
		"\": \"WORD_LOCAL\", \"end\": 25, \"high_bit\": 3, \"low_bit\": 0, \"range_text"
		"\": \"[3:0]\", \"start\": 20, \"stated_order\": \"HIGH_FIRST\", \"status\": \""
		"ACCEPTED\", \"syntax_kind\": \"BRACKET_COLON\", \"warnings\": [], \"width\": 4"
		"}], [{\"domain\": \"WORD_LOCAL\", \"end\": 10, \"high_bit\": 5, \"low_bit\": 5"
		", \"range_text\": \"bit 5\", \"start\": 5, \"stated_order\": \"SINGLE\", \"sta"
		"tus\": \"ACCEPTED\", \"syntax_kind\": \"BITS_SINGLE\", \"warnings\": [], \"wid"
		"th\": 1}], [{\"domain\": \"EXCEEDS_WORD_WIDTH\", \"end\": 13, \"high_bit\": 63"
		", \"low_bit\": 32, \"range_text\": \"(63..32)\", \"start\": 5, \"stated_order"
		"\": \"HIGH_FIRST\", \"status\": \"REJECTED\", \"syntax_kind\": \"PAREN_DOTDOT"
		"\", \"warnings\": [\"UNIT_FOLLOWS_RANGE\", \"RANGE_EXCEEDS_WORD_WIDTH\"], \"wi"
		"dth\": 32}], [{\"domain\": \"WORD_LOCAL\", \"end\": 12, \"high_bit\": 15, \"lo"
		"w_bit\": 0, \"range_text\": \"(15\\u20130)\", \"start\": 6, \"stated_order\": "
		"\"HIGH_FIRST\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"PAREN_DASH\", \"w"
		"arnings\": [], \"width\": 16}]]");
	SP_EXPECT_STR(js(without),
		"[[{\"domain\": \"WORD_LOCAL\", \"end\": 17, \"high_bit\": 31, \"low_bit\": 28,"
		" \"range_text\": \"bits 31-28\", \"start\": 7, \"stated_order\": \"HIGH_FIRST"
		"\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"BITS_DASH\", \"warnings\": []"
		", \"width\": 4}], [{\"domain\": \"WORD_LOCAL\", \"end\": 11, \"high_bit\": 7, "
		"\"low_bit\": 0, \"range_text\": \"[7:0]\", \"start\": 6, \"stated_order\": \"H"
		"IGH_FIRST\", \"status\": \"REJECTED\", \"syntax_kind\": \"BRACKET_COLON\", \"w"
		"arnings\": [\"NO_BITFIELD_CONTEXT\"], \"width\": 8}], [{\"domain\": \"WORD_LOC"
		"AL\", \"end\": 20, \"high_bit\": 15, \"low_bit\": 0, \"range_text\": \"(15..0)"
		"\", \"start\": 13, \"stated_order\": \"HIGH_FIRST\", \"status\": \"REJECTED\","
		" \"syntax_kind\": \"PAREN_DOTDOT\", \"warnings\": [\"NO_BITFIELD_CONTEXT\"], "
		"\"width\": 16}], [{\"domain\": \"WORD_LOCAL\", \"end\": 16, \"high_bit\": 7, "
		"\"low_bit\": 0, \"range_text\": \"(7-0)\", \"start\": 11, \"stated_order\": \""
		"HIGH_FIRST\", \"status\": \"REJECTED\", \"syntax_kind\": \"PAREN_DASH\", \"war"
		"nings\": [\"DISQUALIFYING_CONTEXT\", \"NO_BITFIELD_CONTEXT\"], \"width\": 8}],"
		" [{\"domain\": \"WORD_LOCAL\", \"end\": 10, \"high_bit\": 7, \"low_bit\": 0, "
		"\"range_text\": \"(0-7)\", \"start\": 5, \"stated_order\": \"LOW_FIRST\", \"st"
		"atus\": \"REJECTED\", \"syntax_kind\": \"PAREN_DASH\", \"warnings\": [\"UNIT_F"
		"OLLOWS_RANGE\", \"NO_BITFIELD_CONTEXT\"], \"width\": 8}], [{\"domain\": \"WORD"
		"_LOCAL\", \"end\": 25, \"high_bit\": 3, \"low_bit\": 0, \"range_text\": \"[3:0"
		"]\", \"start\": 20, \"stated_order\": \"HIGH_FIRST\", \"status\": \"REJECTED\""
		", \"syntax_kind\": \"BRACKET_COLON\", \"warnings\": [\"NO_BITFIELD_CONTEXT\"],"
		" \"width\": 4}], [{\"domain\": \"WORD_LOCAL\", \"end\": 10, \"high_bit\": 5, "
		"\"low_bit\": 5, \"range_text\": \"bit 5\", \"start\": 5, \"stated_order\": \"S"
		"INGLE\", \"status\": \"ACCEPTED\", \"syntax_kind\": \"BITS_SINGLE\", \"warning"
		"s\": [], \"width\": 1}], [{\"domain\": \"EXCEEDS_WORD_WIDTH\", \"end\": 13, \""
		"high_bit\": 63, \"low_bit\": 32, \"range_text\": \"(63..32)\", \"start\": 5, "
		"\"stated_order\": \"HIGH_FIRST\", \"status\": \"REJECTED\", \"syntax_kind\": "
		"\"PAREN_DOTDOT\", \"warnings\": [\"UNIT_FOLLOWS_RANGE\", \"NO_BITFIELD_CONTEXT"
		"\", \"RANGE_EXCEEDS_WORD_WIDTH\"], \"width\": 32}], [{\"domain\": \"WORD_LOCAL"
		"\", \"end\": 12, \"high_bit\": 15, \"low_bit\": 0, \"range_text\": \"(15\\u201"
		"30)\", \"start\": 6, \"stated_order\": \"HIGH_FIRST\", \"status\": \"REJECTED"
		"\", \"syntax_kind\": \"PAREN_DASH\", \"warnings\": [\"NO_BITFIELD_CONTEXT\"], "
		"\"width\": 16}]]");
	SP_EXPECT_STR(js(labels),
		"[\"Status\", \"Field value\", \"Noise Figure\", \"Figure 3-1\", \"Gain dB\", "
		"\"(2 Words, Optional)\", \"Mode\", \"Freq Hz\", \"Power\"]");
}

/**
 * @brief Binds a cell's range to its provenance against a full ruler.
 */

static void test_cell(void)
{
	struct range_context *context = range_context_new();
	sp_val *covered = spv_list_of(3, spv_int(8), spv_int(9), spv_int(10)), *out = spv_list();
	struct sp_vec *bound;
	int64_t i;

	context->in_bitfield_region = true;

	for (i = 0; i < 32; i++)
		spv_append(context->ruler_labels, spv_int(i));

	bound = standard_stated_range_stated_ranges_for_cell("Freq (15..8)", "c1",
			sp_strv_of("s1", NULL), "DIRECT_TEXT_MATCH", context, covered);

	for (i = 0; i < (int64_t)bound->len; i++)
		spv_append(out, standard_stated_bit_range_to_val(static_cast<const struct standard_stated_bit_range*>(bound->items[i])));

	SP_EXPECT_STR(js(out),
		"[{\"display_label\": \"Freq\", \"domain\": \"WORD_LOCAL\", \"geometry_agreemen"
		"t\": \"PARTIAL_OVERLAP\", \"geometry_conflict\": true, \"high_bit\": 15, \"low"
		"_bit\": 8, \"normative_label\": \"Freq (15..8)\", \"provenance_grade\": \"DIRE"
		"CT_TEXT_MATCH\", \"range_text\": \"(15..8)\", \"raw_source_cell_id\": \"c1\", "
		"\"ruler_agreement\": \"INSIDE_RULER\", \"stated_order\": \"HIGH_FIRST\", \"sta"
		"tus\": \"ACCEPTED\", \"supporting_source_ids\": [\"s1\"], \"syntax_kind\": \"P"
		"AREN_DOTDOT\", \"warnings\": [\"GEOMETRY_RANGE_CONFLICT\"], \"width\": 8}]");
	SP_EXPECT(!standard_stated_range_ruler_is_trusted(spv_list_of(3, spv_int(0), spv_int(1),
								     spv_int(2)), 32));
	SP_EXPECT(standard_stated_range_ruler_is_trusted(context->ruler_labels, 32));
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
	SP_RUN(test_parse);
	SP_RUN(test_cell);

	return sp_test_report();
}
