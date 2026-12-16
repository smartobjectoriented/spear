/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the 64-bit value pairs:
 * the expected values are those of the reference implementation on the
 * same inputs.
 */

#include <client/standard/standard_value_pair.h>
#include <common/sp_test.h>

#define TABLE_JSON \
	"{\"rows\": [{\"row_index\": 0, \"cells\": [{\"cell_id\": \"h\", \"text\": \"Word\", \"" \
	"row_index\": 0, \"column_index\": 0, \"bbox\": [0, 0, 20, 10], \"semantic\": true, \"s" \
	"ource_ids\": [\"s-h\"], \"provenance\": \"DIRECT_TEXT_MATCH\"}, {\"cell_id\": \"w0\", " \
	"\"text\": \"0\", \"row_index\": 0, \"column_index\": 1, \"bbox\": [2, 12, 8, 20], \"se" \
	"mantic\": true, \"source_ids\": [\"s-w0\"], \"provenance\": \"DIRECT_TEXT_MATCH\"}, {" \
	"\"cell_id\": \"a\", \"text\": \"Range (15..0)\", \"row_index\": 0, \"column_index\": 2" \
	", \"bbox\": [30, 12, 100, 20], \"semantic\": true, \"source_ids\": [\"s-a\"], \"proven" \
	"ance\": \"DIRECT_TEXT_MATCH\"}, {\"cell_id\": \"b\", \"text\": \"Rate (15..0)\", \"row" \
	"_index\": 0, \"column_index\": 3, \"bbox\": [110, 12, 180, 20], \"semantic\": true, \"" \
	"source_ids\": [\"s-b\"], \"provenance\": \"DIRECT_TEXT_MATCH\"}]}, {\"row_index\": 1, " \
	"\"cells\": [{\"cell_id\": \"w1\", \"text\": \"1\", \"row_index\": 1, \"column_index\":" \
	" 1, \"bbox\": [2, 22, 8, 30], \"semantic\": true, \"source_ids\": [\"s-w1\"], \"proven" \
	"ance\": \"DIRECT_TEXT_MATCH\"}, {\"cell_id\": \"hi\", \"text\": \"Time (63..32)\", \"r" \
	"ow_index\": 1, \"column_index\": 2, \"bbox\": [30, 22, 180, 30], \"semantic\": true, " \
	"\"source_ids\": [\"s-hi\"], \"provenance\": \"DIRECT_TEXT_MATCH\"}]}, {\"row_index\": " \
	"2, \"cells\": [{\"cell_id\": \"w2\", \"text\": \"2\", \"row_index\": 2, \"column_index" \
	"\": 1, \"bbox\": [2, 32, 8, 40], \"semantic\": true, \"source_ids\": [\"s-w2\"], \"pro" \
	"venance\": \"DIRECT_TEXT_MATCH\"}, {\"cell_id\": \"lo\", \"text\": \"Time (31..0)\", " \
	"\"row_index\": 2, \"column_index\": 2, \"bbox\": [30, 32, 180, 40], \"semantic\": true" \
	", \"source_ids\": [\"s-lo\"], \"provenance\": \"DIRECT_TEXT_MATCH\"}, {\"cell_id\": \"" \
	"r\", \"text\": \"31 30 29\", \"row_index\": 2, \"column_index\": 3, \"bbox\": [200, 0," \
	" 230, 8], \"semantic\": true, \"source_ids\": [\"s-r\"], \"provenance\": \"DIRECT_TEXT" \
	"_MATCH\"}]}]}"
#define BITFIELD_JSON \
	"{\"bit_labels\": [{\"value\": 0, \"bbox\": [200, 0, 201, 8]}, {\"value\": 1, \"bbox\":" \
	" [201, 0, 202, 8]}, {\"value\": 2, \"bbox\": [202, 0, 203, 8]}, {\"value\": 3, \"bbox" \
	"\": [203, 0, 204, 8]}, {\"value\": 4, \"bbox\": [204, 0, 205, 8]}, {\"value\": 5, \"bb" \
	"ox\": [205, 0, 206, 8]}, {\"value\": 6, \"bbox\": [206, 0, 207, 8]}, {\"value\": 7, \"" \
	"bbox\": [207, 0, 208, 8]}, {\"value\": 8, \"bbox\": [208, 0, 209, 8]}, {\"value\": 9, " \
	"\"bbox\": [209, 0, 210, 8]}, {\"value\": 10, \"bbox\": [210, 0, 211, 8]}, {\"value\": " \
	"11, \"bbox\": [211, 0, 212, 8]}, {\"value\": 12, \"bbox\": [212, 0, 213, 8]}, {\"value" \
	"\": 13, \"bbox\": [213, 0, 214, 8]}, {\"value\": 14, \"bbox\": [214, 0, 215, 8]}, {\"v" \
	"alue\": 15, \"bbox\": [215, 0, 216, 8]}, {\"value\": 16, \"bbox\": [216, 0, 217, 8]}, " \
	"{\"value\": 17, \"bbox\": [217, 0, 218, 8]}, {\"value\": 18, \"bbox\": [218, 0, 219, 8" \
	"]}, {\"value\": 19, \"bbox\": [219, 0, 220, 8]}, {\"value\": 20, \"bbox\": [220, 0, 22" \
	"1, 8]}, {\"value\": 21, \"bbox\": [221, 0, 222, 8]}, {\"value\": 22, \"bbox\": [222, 0" \
	", 223, 8]}, {\"value\": 23, \"bbox\": [223, 0, 224, 8]}, {\"value\": 24, \"bbox\": [22" \
	"4, 0, 225, 8]}, {\"value\": 25, \"bbox\": [225, 0, 226, 8]}, {\"value\": 26, \"bbox\":" \
	" [226, 0, 227, 8]}, {\"value\": 27, \"bbox\": [227, 0, 228, 8]}, {\"value\": 28, \"bbo" \
	"x\": [228, 0, 229, 8]}, {\"value\": 29, \"bbox\": [229, 0, 230, 8]}, {\"value\": 30, " \
	"\"bbox\": [230, 0, 231, 8]}, {\"value\": 31, \"bbox\": [231, 0, 232, 8]}], \"spans\": " \
	"[]}"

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

/**
 * @brief Pairs the halves of a 64-bit value written across two words.
 */

static void test_pairs(void)
{
	sp_val *table = sp_json_loads(TABLE_JSON), *bitfield = sp_json_loads(BITFIELD_JSON);
	sp_val *refusals, *out = spv_list();
	Vec *pairs = StandardValuePair::value_local_pairs(bitfield, table, 32,
								     &refusals);
	size_t i;

	for (i = 0; i < pairs->len; i++)
		spv_append(out, (static_cast<const StandardValuePair*>(pairs->items[i]))->to_val());

	SP_EXPECT_STR(js(out),
		"[{\"base\": \"TIME\", \"group_id\": \"vgr-b919c6fa90c2e2e8\", \"projection_sou"
		"rce\": \"ADJACENT_WORD_PAIR_64\", \"segment_count\": 2, \"segments\": [{\"base"
		"\": \"TIME\", \"cell_id\": \"hi\", \"coordinate_domain\": \"VALUE_LOCAL\", \"d"
		"eclared_lsb\": 32, \"declared_msb\": 63, \"provenance\": \"DIRECT_TEXT_MATCH\""
		", \"range_text\": \"(63..32)\", \"segment_index\": 0, \"segment_role\": \"HIGH"
		"\", \"source_ids\": [\"s-hi\"], \"text\": \"Time (63..32)\", \"word_index\": 1"
		"}, {\"base\": \"TIME\", \"cell_id\": \"lo\", \"coordinate_domain\": \"WORD_LOC"
		"AL\", \"declared_lsb\": 0, \"declared_msb\": 31, \"provenance\": \"DIRECT_TEXT"
		"_MATCH\", \"range_text\": \"(31..0)\", \"segment_index\": 1, \"segment_role\":"
		" \"LOW\", \"source_ids\": [\"s-lo\"], \"text\": \"Time (31..0)\", \"word_index"
		"\": 2}], \"value_width\": 64}]");
	SP_EXPECT_STR(js(refusals), "[]");
	SP_EXPECT_INT(Map::get_len(StandardValuePair::pair_segments(bitfield, table, 32)), 2);
	SP_EXPECT_INT(StandardValuePair::value_local_pairs(bitfield, table, 16, &refusals)->len, 0);
	SP_EXPECT_STR(spv_get_str(spv_at(refusals, 0), "detail"),
		      "value pairing supports 32-bit words and this diagram uses 16");
	SP_EXPECT_STR(StandardValuePair::normalize_value_base("Time-of-day (63..32) us",
							       "(63..32)"), "TIME OF DAY US");
}

/**
 * @brief Refuses a high half whose low half names a different unit, and a short half.
 */

static void test_refusals(void)
{
	sp_val *table = sp_json_loads(TABLE_JSON), *bitfield = sp_json_loads(BITFIELD_JSON);
	sp_val *rows = spv_get(table, "rows"), *refusals;
	sp_val *high = spv_at(spv_get(spv_at(rows, 1), "cells"), 1);
	sp_val *low = spv_at(spv_get(spv_at(rows, 2), "cells"), 1);

	spv_set_str(low, "text", "Time (31..0) ms");
	SP_EXPECT_INT(StandardValuePair::value_local_pairs(bitfield, table, 32, &refusals)->len, 0);
	SP_EXPECT_STR(js(refusals), "[{\"base\": \"TIME\", \"cell_ids\": [\"hi\"], \"detail\": "
		      "\"nothing states the matching 31..0 half\", \"reason\": \"NO_LOW_SEGME"
			"NT\"}]");

	spv_set_str(low, "text", "Time (31..0)");
	spv_set_str(high, "text", "Time (47..32)");
	StandardValuePair::value_local_pairs(bitfield, table, 32, &refusals);
	SP_EXPECT_STR(js(refusals), "[{\"cell_id\": \"hi\", \"detail\": \"declared 47..32 is not "
		      "63..32\", \"reason\": \"SEGMENT_WIDTH_UNSUPPORTED\", \"text\": "
		      "\"Time (47..32)\"}]");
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
	SP_RUN(test_pairs);
	SP_RUN(test_refusals);

	return sp_test_report();
}
