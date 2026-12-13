/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of normative/normative_coverage: structural closure of the cited
 * provisions and deterministic applicability. The expected values are the
 * reference output on the same inputs.
 */

#include <common/sp_test.h>
#include <client/normative/normative_coverage.h>
#include <client/normative/provision_identity.h>

/**
 * @brief Creates a record with a numbered provision key.
 *
 * @param section  Section.
 * @param kind     Printed kind.
 * @param ordinal  Ordinal.
 * @param source   Source id.
 * @param text     Text.
 * @return The record.
 */

static struct provision_record *rec(const char *section, const char *kind, int64_t ordinal,
				    const char *source, const char *text)
{
	struct provision_record *r =
		provision_record_new(&provision_key_new(section, kind, spv_int(ordinal))->base);

	r->source_id = source;
	r->text = text;

	return r;
}

/**
 * @brief Creates a table row record.
 *
 * @param row   Row number in Table 8-1 of section 8.5.
 * @param text  Text.
 * @return The record.
 */

static struct provision_record *row(int64_t row, const char *text)
{
	struct provision_record *r =
		provision_record_new(&table_row_key_new("8.5", "Table 8-1", row)->base);

	r->source_id = "t1";
	r->text = text;

	return r;
}

/**
 * @brief Gives the printed key of an instance identity.
 *
 * @param instance  "key@digest".
 * @return The key.
 */

static char *bare(const char *instance)
{
	char *head;

	sp_partition(instance, "@", &head, NULL);

	return head;
}

/**
 * @brief Closure, resolution, quotation, request naming and applicability.
 */

static void test_coverage(void)
{
	static const char *const want[] = {
		"Rule 8.4-1|CITED|cited by the normative pass|||",
		"TableRow Table 8-1:1|CITED|cited by the normative pass|||",
		"Rule 7.1-1|CITED|cited by the normative pass|||",
		"Rule 8.4-2|CLOSURE|Rule 8.4-2 is in the same Rule list of §8.4 (8.4 Acks) as "
		"Rule 8.4-1|SAME_NORMATIVE_LIST|Rule 8.4-1|Rule list of §8.4 (8.4 Acks)",
		"Rule 8.4-3|CLOSURE|Rule 8.4-3 is in the same Rule list of §8.4 (8.4 Acks) as "
		"Rule 8.4-1|SAME_NORMATIVE_LIST|Rule 8.4-1|Rule list of §8.4 (8.4 Acks)",
		"Rule 9.1-2|CLOSURE|Rule 8.4-1 names Rule 9.1-2|EXPLICIT_REFERENCE|Rule 8.4-1|"
		"Rule 8.4-1",
		"TableRow Table 8-1:2|CLOSURE|TableRow Table 8-1:2 is in the same Table Table 8-1 of "
		"§8.5 as TableRow Table 8-1:1|SAME_TABLE|TableRow Table 8-1:1|Table Table 8-1 "
		"of §8.5",
	};
	struct provision_record *r[8];
	struct sp_vec *records = sp_vec_new(), *cited = sp_vec_new(), *found;
	struct sp_map *declared = sp_map_new(), *bound = sp_map_new();
	struct normative_coverage_statement no = { "NOT_APPLICABLE", "no acks", "projects.json" };
	struct normative_coverage_statement yes = { "APPLICABLE", "b", "q" };
	struct sp_vec *statements = sp_vec_new();
	struct universe *u;
	struct coverage *c;
	struct applicability *a;
	const char *inst;
	size_t i;

	r[0] = rec("8.4", "Rule", 1, "u1", "The packet shall be sent. See Rule 9.1-2.");
	r[1] = rec("8.4", "Rule", 2, "u2", "The packet shall carry one flag.");
	r[2] = rec("8.4", "Rule", 3, "u3",
		   "The header shall be 4 bytes long and is described here for testing.");
	r[3] = rec("8.4", "Observation", 1, "u1", "This must happen.");
	r[4] = rec("9.1", "Rule", 2, "u9", "Retries shall be bounded.");
	r[5] = rec("7.1", "Rule", 1, "u7", "Lone rule shall hold.");
	r[5]->declaration_status = "CANDIDATE";
	r[6] = row(1, "1 Ack shall be set");
	r[7] = row(2, "2 Nack may be set");

	for (i = 0; i < 8; i++)
		sp_vec_push(records, r[i]);

	u = universe_new(records, sp_json_loads(
				  "[{\"source_id\": \"u1\", \"heading_path\": [\"8\", \"8.4 Acks\"], "
				  "\"unit_position\": 1}, {\"source_id\": \"u2\", \"heading_path\": "
				  "[\"8\", \"8.4 Acks\"], \"unit_position\": 2}, {\"source_id\": \"u3\", "
				  "\"heading_path\": [\"8\", \"8.4 Acks\"], \"unit_position\": 0}, "
				  "{\"source_id\": \"t1\", \"unit_position\": 5}]"));
	sp_vec_push(cited, r[0]);
	sp_vec_push(cited, r[6]);
	sp_vec_push(cited, r[5]);
	c = normative_coverage_close(cited, u, sp_strv_of("a", "b", NULL));
	SP_EXPECT_INT(c->entries->len, SP_ARRAY_LEN(want));

	for (i = 0; i < c->entries->len && i < SP_ARRAY_LEN(want); i++) {
		const struct coverage_entry *e = static_cast<const struct coverage_entry*>(c->entries->items[i]);

		SP_EXPECT_STR(sp_fmt("%s|%s|%s|%s|%s|%s", bare(coverage_entry_instance(e)), e->origin,
				     e->coverage_reason, e->source_relation, bare(e->originating),
				     e->parent),
			      want[i]);
	}

	SP_EXPECT(c->complete);
	SP_EXPECT_STR(c->incomplete_reason, "");
	SP_EXPECT_INT(c->retrieved->len, 2);
	SP_EXPECT_INT(universe_resolve(u, "Rule 8.4-2")->len, 1);
	found = universe_resolve(u, normative_coverage_instance_of(r[2]));
	SP_EXPECT(found->len == 1 && found->items[0] == r[2]);
	SP_EXPECT_INT(universe_resolve(u, "Rule 8.4-2@zzz")->len, 0);
	found = normative_coverage_quoted("As §8.4: \"The header shall be 4 bytes long ... and "
					  "is described here for testing.\" also §8.4 \"short\"",
					  u);
	SP_EXPECT(found->len == 1 && found->items[0] == r[2]);
	SP_EXPECT_STR(normative_coverage_named_by("Implement Rule 8.4-1 now", r[0]),
		      "the request names Rule 8.4-1");
	SP_EXPECT_STR(normative_coverage_named_by("fix rule 8.4-10", r[0]), "");
	SP_EXPECT_STR(normative_coverage_named_by("see §8.4 please", r[0]),
		      "the request names §8.4");
	SP_EXPECT_STR(normative_coverage_named_by("section 8.45", r[0]), "");

	inst = coverage_entry_instance(static_cast<const struct coverage_entry*>(c->entries->items[0]));
	sp_vec_push(statements, &no);
	sp_map_set(declared, inst, statements);
	a = normative_coverage_decide(static_cast<const struct coverage_entry*>(c->entries->items[0]), "", declared, bound);
	SP_EXPECT_STR(a->status, "NOT_APPLICABLE");
	SP_EXPECT_STR(a->basis, "projects.json: no acks");
	SP_EXPECT_STR(a->advisory, "POSSIBLY_APPLICABLE: cited by the normative pass");
	sp_vec_push(statements, &yes);
	a = normative_coverage_decide(static_cast<const struct coverage_entry*>(c->entries->items[0]), "", declared, bound);
	SP_EXPECT_STR(a->basis, "the project declares it both applicable and not applicable");
	sp_map_set(bound, inst, sp_set_of("zz", "aa", NULL));
	a = normative_coverage_decide(static_cast<const struct coverage_entry*>(c->entries->items[0]), "", NULL, bound);
	SP_EXPECT_STR(a->basis, "the project binds a conformance check to it (aa, zz)");
	a = normative_coverage_decide(static_cast<const struct coverage_entry*>(c->entries->items[1]), "Rule 8.4-2", NULL, NULL);
	SP_EXPECT_STR(a->status, "UNRESOLVED");
	SP_EXPECT_STR(a->basis, "nothing deterministic establishes that it applies to this change");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_coverage);

	return sp_test_report();
}
