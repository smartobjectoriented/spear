/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the packed subfield assignments:
 * the expected values are those of the reference implementation on the
 * same inputs.
 */

#include <client/standard/standard_subfield_assignment.h>
#include <client/standard/standard_schema.h>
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
 * @brief Builds a document unit.
 *
 * @param type       Content type.
 * @param section    Section.
 * @param source_id  Source identifier.
 * @param text       Text.
 * @return The unit.
 */

static struct standard_document_unit *unit(enum standard_content_type type,
		const char *section, const char *source_id, const char *text)
{
	struct standard_document_unit *self = standard_document_unit_new();

	self->content_type = type;
	self->section = section;
	self->source_id = source_id;
	self->text = text;

	return self;
}

/**
 * @brief Gives the three units the checks read.
 *
 * @return Vector of struct standard_document_unit *.
 */

static struct sp_vec *units(void)
{
	struct sp_vec *found = sp_vec_new();

	sp_vec_push(found, unit(STANDARD_CONTENT_TYPE_REQUIREMENT, "5.1", "u1",
		"The azimuth shall be in the upper 16 bits. The elevation is in the low"
			"er 16 bits."));
	sp_vec_push(found, unit(STANDARD_CONTENT_TYPE_REQUIREMENT, "5.2", "u2",
		"Word 3 contains two 16-bit subfields, Range and Rate, which occupy the upper and "
		"lower 16 bits, respectively."));
	sp_vec_push(found, unit(STANDARD_CONTENT_TYPE_RECOMMENDATION, "5.3", "u3",
		"The fields shall follow the regulations as per Section 5.2."));

	return found;
}

/**
 * @brief Converts assignments for comparison.
 *
 * @param found  Vector of struct standard_subfield_assignment *.
 * @return A list of dicts.
 */

static sp_val *assignments_val(const struct sp_vec *found)
{
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < found->len; i++)
		spv_append(out, standard_subfield_assignment_to_val(static_cast<const struct standard_subfield_assignment*>(found->items[i])));

	return out;
}

/**
 * @brief Normalizes quantities and reads assignments out of rules.
 */

static void test_assignments(void)
{
	struct sp_vec *all = units();

	SP_EXPECT_STR(sp_join(",", standard_subfield_assignment_normalize_quantity(
		"Third Azimuth Value (15..0)")), "3,azimuth");
	SP_EXPECT_STR(sp_join(",", standard_subfield_assignment_normalize_quantity(
		"3 rd azimuth dBm")), "3,azimuth");
	SP_EXPECT_STR(js(assignments_val(standard_subfield_assignment_subfield_assignments(all,
		"5.1", NULL))),
		"[{\"form\": \"SUBJECT_NAMED\", \"lsb\": 16, \"msb\": 31, \"name\": \"azi"
		"muth\", \"normalized\": [\"azimuth\"], \"section\": \"5.1\", \"slot\": "
		"\"HIGH_SLOT\", \"source_id\": \"u1\", \"statement\": 0}, {\"form\": \"SU"
		"BJECT_NAMED\", \"lsb\": 0, \"msb\": 15, \"name\": \"elevation\", \"norma"
		"lized\": [\"elevation\"], \"section\": \"5.1\", \"slot\": \"LOW_SLOT\", "
		"\"source_id\": \"u1\", \"statement\": 1}]");
	SP_EXPECT_STR(js(assignments_val(standard_subfield_assignment_subfield_assignments(all,
		"5.2", NULL))),
		"[{\"form\": \"RESPECTIVELY\", \"lsb\": 16, \"msb\": 31, \"name\": \"Rang"
		"e\", \"normalized\": [\"range\"], \"section\": \"5.2\", \"slot\": \"HIGH"
		"_SLOT\", \"source_id\": \"u2\", \"statement\": 0}, {\"form\": \"RESPECTI"
		"VELY\", \"lsb\": 0, \"msb\": 15, \"name\": \"Rate\", \"normalized\": [\""
		"rate\"], \"section\": \"5.2\", \"slot\": \"LOW_SLOT\", \"source_id\": \""
		"u2\", \"statement\": 0}]");
	SP_EXPECT_STR(sp_join(",", standard_subfield_assignment_referenced_sections(all, "5.3")),
		      "5.2");
}

/**
 * @brief Projects a packed pair, directly and through a deferral.
 *
 * @param section  Section whose rules apply.
 * @param want     Expected projection.
 * @param refused  Expected refusals.
 */

static void check_projection(const char *section, const char *want, const char *refused)
{
	sp_val *table = sp_json_loads(TABLE_JSON), *bitfield = sp_json_loads(BITFIELD_JSON);
	struct sp_map *associations = standard_word_association_associate_words(table);
	sp_val *words = spv_dict(), *out = spv_dict(), *refusals;
	struct sp_map *projected;
	const char *key;
	void *value;

	SP_MAP_FOREACH(associations, key, value)
		spv_set(words, key, spv_copy(((struct standard_word_association *)value)->word_index));

	projected = standard_subfield_assignment_packed_slot_projection(bitfield, table, units(),
			words, section, 32, &refusals);

	SP_MAP_FOREACH(projected, key, value)
		spv_set(out, key, standard_packed_slot_to_val(static_cast<const struct standard_packed_slot*>(value)));

	SP_EXPECT_STR(js(out), want);
	SP_EXPECT_STR(js(refusals), refused);
}

/**
 * @brief Projects the pair of the sample diagram under both sections.
 */

static void test_projection(void)
{
	check_projection("5.2",
		"{\"a\": {\"alias_of\": null, \"authority\": \"NORMATIVE_SUBFIELD_ASSIGNM"
		"ENT\", \"cell_id\": \"a\", \"cross_reference\": null, \"declared_lsb\": "
		"0, \"declared_msb\": 15, \"form\": \"RESPECTIVELY\", \"label\": \"Range "
		"(15..0)\", \"lsb\": 16, \"msb\": 31, \"packing_group_id\": \"pkg-b937ded"
		"e655647a9\", \"reference_source_id\": null, \"section\": \"5.2\", \"slot"
		"\": \"HIGH_SLOT\", \"source_id\": \"u2\", \"value_width\": 16, \"word_in"
		"dex\": 0}, \"b\": {\"alias_of\": null, \"authority\": \"NORMATIVE_SUBFIE"
		"LD_ASSIGNMENT\", \"cell_id\": \"b\", \"cross_reference\": null, \"declar"
		"ed_lsb\": 0, \"declared_msb\": 15, \"form\": \"RESPECTIVELY\", \"label\""
		": \"Rate (15..0)\", \"lsb\": 0, \"msb\": 15, \"packing_group_id\": \"pkg"
		"-b937dede655647a9\", \"reference_source_id\": null, \"section\": \"5.2\""
		", \"slot\": \"LOW_SLOT\", \"source_id\": \"u2\", \"value_width\": 16, \""
		"word_index\": 0}}", "[]");
	check_projection("5.1", "{}", "[{\"cell_ids\": [\"a\", \"b\"], \"detail\": "
			 "\"0 of 2 quantities are assigned a half\", \"reason\": "
			 "\"PARTIAL_ASSIGNMENT\", \"word_index\": 0}]");
	check_projection("5.3",
		"{\"a\": {\"alias_of\": null, \"authority\": \"NORMATIVE_SUBFIELD_ASSIGNM"
		"ENT\", \"cell_id\": \"a\", \"cross_reference\": \"5.2\", \"declared_lsb"
		"\": 0, \"declared_msb\": 15, \"form\": \"RESPECTIVELY\", \"label\": \"Ra"
		"nge (15..0)\", \"lsb\": 16, \"msb\": 31, \"packing_group_id\": \"pkg-c10"
		"e7021d9cc6204\", \"reference_source_id\": \"u3\", \"section\": \"5.2\", "
		"\"slot\": \"HIGH_SLOT\", \"source_id\": \"u2\", \"value_width\": 16, \"w"
		"ord_index\": 0}, \"b\": {\"alias_of\": null, \"authority\": \"NORMATIVE_"
		"SUBFIELD_ASSIGNMENT\", \"cell_id\": \"b\", \"cross_reference\": \"5.2\","
		" \"declared_lsb\": 0, \"declared_msb\": 15, \"form\": \"RESPECTIVELY\", "
		"\"label\": \"Rate (15..0)\", \"lsb\": 0, \"msb\": 15, \"packing_group_id"
		"\": \"pkg-c10e7021d9cc6204\", \"reference_source_id\": \"u3\", \"section"
		"\": \"5.2\", \"slot\": \"LOW_SLOT\", \"source_id\": \"u2\", \"value_widt"
		"h\": 16, \"word_index\": 0}}", "[]");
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
	SP_RUN(test_assignments);
	SP_RUN(test_projection);

	return sp_test_report();
}
