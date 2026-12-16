/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the word association of diagram cells:
 * the expected values are those of the reference implementation on the
 * same inputs.
 */

#include <client/standard/standard_word_association.h>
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
 * @brief Associates words and lists field candidates on a three-word diagram.
 */

static void test_table(void)
{
	sp_val *table = sp_json_loads(TABLE_JSON), *bitfield = sp_json_loads(BITFIELD_JSON);
	Map *associations = StandardWordAssociation::associate_words(table);
	Vec *candidates;
	sp_val *assoc = spv_dict(), *fc = spv_list(), *unpos = spv_list(), *cells;
	const char *key;
	StandardWordAssociation *value;
	size_t i;

	SP_MAP_FOREACH(associations, key, value)
		spv_set(assoc, key, value->to_val());

	SP_EXPECT_STR(js(assoc),
		"{\"a\": {\"association_source\": \"EXPLICIT_WORD_INDEX\", \"source_cell_ids\":"
		" [\"w0\"], \"supporting_source_ids\": [\"s-w0\"], \"warnings\": [], \"word_ind"
		"ex\": 0, \"word_label\": null}, \"b\": {\"association_source\": \"EXPLICIT_WOR"
		"D_INDEX\", \"source_cell_ids\": [\"w0\"], \"supporting_source_ids\": [\"s-w0\""
		"], \"warnings\": [], \"word_index\": 0, \"word_label\": null}, \"hi\": {\"asso"
		"ciation_source\": \"EXPLICIT_WORD_INDEX\", \"source_cell_ids\": [\"w1\"], \"su"
		"pporting_source_ids\": [\"s-w1\"], \"warnings\": [], \"word_index\": 1, \"word"
		"_label\": null}, \"lo\": {\"association_source\": \"EXPLICIT_WORD_INDEX\", \"s"
		"ource_cell_ids\": [\"w2\"], \"supporting_source_ids\": [\"s-w2\"], \"warnings"
		"\": [], \"word_index\": 2, \"word_label\": null}, \"r\": {\"association_source"
		"\": \"EXPLICIT_WORD_INDEX\", \"source_cell_ids\": [\"w2\"], \"supporting_sourc"
		"e_ids\": [\"s-w2\"], \"warnings\": [], \"word_index\": 2, \"word_label\": null"
		"}}");

	candidates = StandardWordAssociation::field_candidates(bitfield, table, NULL, NULL, NULL);

	for (i = 0; i < candidates->len; i++) {
		FieldCandidate *c = static_cast<FieldCandidate*>(candidates->items[i]);

		spv_append(fc, spv_list_of(9, spv_str(c->cell_id), spv_str(c->text),
			spv_int(c->row_index), spv_int(c->column_index), c->covered_labels,
			spv_from_strv(c->source_ids), spv_str(c->provenance),
			spv_bool(c->from_geometric_span), spv_from_strv(c->warnings)));
	}

	SP_EXPECT_STR(js(fc),
		"[[\"a\", \"Range (15..0)\", 0, 2, [], [\"s-a\"], \"DIRECT_TEXT_MATCH\", false,"
		" []], [\"b\", \"Rate (15..0)\", 0, 3, [], [\"s-b\"], \"DIRECT_TEXT_MATCH\", fa"
		"lse, []], [\"lo\", \"Time (31..0)\", 2, 2, [], [\"s-lo\"], \"DIRECT_TEXT_MATCH"
		"\", false, []]]");

	cells = StandardWordAssociation::unpositioned_labels(bitfield, table, NULL);

	for (i = 0; i < spv_len(cells); i++)
		spv_append(unpos, spv_get(spv_at(cells, (int64_t)i), "cell_id"));

	SP_EXPECT_STR(js(unpos), "[\"hi\"]");
}

/**
 * @brief Recognises a ruler run and cuts a ruler line out of a label.
 */

static void test_ruler(void)
{
	struct standard_word_association_band band = { 0, 8 };
	sp_val *words = sp_json_loads("[{\"bbox\": [1, 1, 5, 7], \"text\": \"12\"}, "
		"{\"bbox\": [1, 12, 20, 20], \"text\": \"Mode\"}, "
		"{\"bbox\": [22, 12, 40, 20], \"text\": \"Sel\"}]");
	sp_val *box = sp_json_loads("[0, 0, 100, 30]");

	SP_EXPECT(StandardWordAssociation::is_pure_numeric_ruler_cell("Word 3 2 1",
			sp_json_loads("[0, 0, 1, 5]"), &band));
	SP_EXPECT(!StandardWordAssociation::is_pure_numeric_ruler_cell("3 1",
			sp_json_loads("[0, 0, 1, 5]"), &band));
	SP_EXPECT_STR(StandardWordAssociation::isolate_from_ruler_line("x", box, words, &band),
		      "Mode Sel");
	SP_EXPECT(StandardWordAssociation::is_word_count("2 Words"));
	SP_EXPECT(StandardWordAssociation::word_heading(sp_json_loads("{}")) == NULL);
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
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
	SP_RUN(test_table);
	SP_RUN(test_ruler);

	return sp_test_report();
}
