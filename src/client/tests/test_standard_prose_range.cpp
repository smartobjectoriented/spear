/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the prose range links: the expected values are those of the reference implementation
 * on the same inputs.
 */

#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_schema.h>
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
 * @brief Normalizes names and splits statements.
 */

static void test_text(void)
{
	struct sp_vec *statements = standard_prose_range_normative_statements(
		"Intro text. Rule 4.2-1: The \u201cMode\u201d subfield shall occupy bits 31-28 of "
		"the second header word. Rule 4.2-2: other.");
	sp_val *out = spv_list();
	size_t i;

	SP_EXPECT_STR(standard_prose_range_normalize_field_name("The \u201cMode\u201d Subfield"),
		      "the mode");
	SP_EXPECT_STR(standard_prose_range_normalize_field_name("  RF-Gain   field  "), "rf gain");

	for (i = 0; i < statements->len; i++) {
		struct standard_prose_range_statement *s = static_cast<struct standard_prose_range_statement*>(statements->items[i]);

		spv_append(out, spv_list_of(2, spv_int(s->index), spv_str(s->text)));
	}

	SP_EXPECT_STR(js(out),
		"[[0, \"Intro text.\"], [1, \"Rule 4.2-1: The \\u201cMode\\u201d subfield shall"
		" occupy bits 31-28 of the second header word.\"], [2, \"Rule 4.2-2: other.\"]]");
}

/**
 * @brief Links one requirement's range and refuses an informative one.
 */

static void test_links(void)
{
	struct sp_vec *targets = sp_vec_new(), *units = sp_vec_new(), *links, *refused;
	struct prose_field_target *a = prose_field_target_new(), *b = prose_field_target_new();
	struct standard_reviewed_link *reviewed;
	sp_val *out = spv_list(), *out_refused = spv_list();
	size_t i;

	a->cell_id = "cA";
	a->label = "Mode Select";
	a->word_index = spv_int(1);
	b->cell_id = "cB";
	b->label = "Other";
	b->word_index = spv_int(0);
	sp_vec_push(targets, a);
	sp_vec_push(targets, b);
	sp_vec_push(units, unit(STANDARD_CONTENT_TYPE_REQUIREMENT, "4.2", "src1",
		"Rule 4.2-1: The \u201cMode Select\u201d subfield shall occupy bits 31-28 of the "
		"second header word."));
	sp_vec_push(units, unit(STANDARD_CONTENT_TYPE_RECOMMENDATION, "4.2", "src2",
		"Rule 4.2-3: The \u201cMode Select\u201d subfield bits 27-24 of the 2nd word."));
	links = standard_prose_range_normative_range_links(targets, units, "cand",
			sp_set_of("4.2", NULL), spv_list_of(2, spv_int(0), spv_int(1)), 32, &refused);

	for (i = 0; i < links->len; i++)
		spv_append(out, standard_normative_range_link_to_val(static_cast<const struct standard_normative_range_link*>(links->items[i])));

	for (i = 0; i < refused->len; i++)
		spv_append(out_refused, standard_normative_range_link_to_val(static_cast<const struct standard_normative_range_link*>(refused->items[i])));

	SP_EXPECT_STR(js(out),
		"[{\"candidate_id\": \"cand\", \"high_bit\": 31, \"link_fingerprint\": \"lnk-f9"
		"9dac5f771f55b7\", \"low_bit\": 28, \"match_method\": \"EXACT_NORMALIZED_NAME\""
		", \"normalized_name\": \"mode select\", \"ordinal_word_index\": 1, \"quoted_na"
		"me\": \"Mode Select\", \"range_text\": \"bits 31-28\", \"requirement_source_id"
		"\": \"src1\", \"statement_index\": 1, \"status\": \"LINKED\", \"target_cell_id"
		"\": \"cA\", \"target_label\": \"Mode Select\", \"warnings\": [], \"width\": 4,"
		" \"word_index\": 1}]");
	SP_EXPECT_STR(js(out_refused),
		"[{\"candidate_id\": \"cand\", \"high_bit\": 27, \"link_fingerprint\": \"lnk-9a"
		"3a9379926fb2c6\", \"low_bit\": 24, \"match_method\": \"EXACT_NORMALIZED_NAME\""
		", \"normalized_name\": \"mode select\", \"ordinal_word_index\": 1, \"quoted_na"
		"me\": \"Mode Select\", \"range_text\": \"bits 27-24\", \"requirement_source_id"
		"\": \"src2\", \"statement_index\": 1, \"status\": \"REJECTED\", \"target_cell_"
		"id\": \"cA\", \"target_label\": \"Mode Select\", \"warnings\": [\"NOT_NORMATIV"
		"E\"], \"width\": 4, \"word_index\": 1}]");

	reviewed = standard_reviewed_link_of(static_cast<const struct standard_normative_range_link*>(links->items[0]), true, NULL);
	SP_EXPECT(reviewed != NULL);
	SP_EXPECT(standard_reviewed_link_matches(reviewed, static_cast<const struct standard_normative_range_link*>(links->items[0])));
	SP_EXPECT(standard_reviewed_link_from_val(standard_reviewed_link_to_val(reviewed)) != NULL);
	SP_EXPECT(standard_reviewed_link_from_val(spv_dict_of("link_fingerprint",
							      spv_str("x"), NULL)) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "malformed reviewed link: 'target_cell_id'");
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
	SP_RUN(test_text);
	SP_RUN(test_links);

	return sp_test_report();
}
