/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the evidence guard: claims read from an answer, judged against the ledger. */

#include <client/evidence/evidence_guard.h>
#include <common/sp_test.h>

/**
 * @brief A ledger built from one structure result: one positioned field, two open labels.
 *
 * @return The ledger.
 */

static struct evidence_ledger *structure_ledger(void)
{
	struct evidence_ledger *ledger = evidence_ledger_new();
	sp_val *payload = sp_json_loads(
		"{\"definition_id\": \"D1\", \"citation_source_ids\": [\"S1\", \"S1\", \"S2\"], "
		"\"fields\": [{\"display_label\": \"Vertical Beamwidth\", \"msb\": 15, \"lsb\": 0, "
		"\"width\": 16, \"word_index\": 0, \"normative_source_id\": \"S1\"}, "
		"{\"normative_label\": \"Reserved\", \"msb\": null}], "
		"\"words\": [{\"word_index\": 0, \"word_width\": 32, "
		"\"unpositioned_labels\": [\"Spare Bits\"]}]}");

	return evidence_ledger_observe(ledger, payload);
}

/**
 * @brief A ledger of an 8-octet record: two placed fields and one with a length only.
 *
 * @return The ledger.
 */

static struct evidence_ledger *octet_ledger(void)
{
	struct evidence_ledger *ledger = evidence_ledger_new();

	ledger->record = sp_json_loads("{\"label\": \"Header\", \"octets\": 8}");
	ledger->octet_fields = sp_json_loads(
		"{\"msgtype\": {\"label\": \"Msg Type\", \"offset\": 0, \"length\": 2, "
		"\"provenance\": {}}, \"length\": {\"label\": \"Length\", \"offset\": 2, "
		"\"length\": 2, \"provenance\": {}}, \"reserved\": {\"label\": \"Reserved\", "
		"\"offset\": null, \"length\": 4, \"provenance\": {}}}");
	ledger->members = sp_json_loads("{\"msgtype\": \"Msg Type\", \"length\": \"Length\", "
					"\"reserved\": \"Reserved\"}");

	return ledger;
}

/**
 * @brief Gives the reasons of every violation, joined by " / ".
 *
 * @param violations  The violations.
 * @return The reasons.
 */

static char *reasons(const sp_val *violations)
{
	struct sp_strv *found = sp_strv_new();
	sp_val *item;

	SPV_LIST_FOREACH(violations, item)
		sp_strv_push(found, spv_get_str(item, "reason"));

	return sp_join(" / ", found);
}

/**
 * @brief What the structure result leaves in the ledger.
 */

static void test_observe(void)
{
	struct evidence_ledger *ledger = structure_ledger();

	SP_EXPECT_STR(sp_json_dumps(ledger->unresolved),
		      "{\"reserved\": \"Reserved\", \"sparebits\": \"Spare Bits\"}");
	SP_EXPECT_STR(sp_json_dumps(ledger->sources), "[\"S1\", \"S2\"]");
	SP_EXPECT_STR(sp_json_dumps(ledger->word_widths), "{\"0\": 32}");
	SP_EXPECT(evidence_ledger_knows_anything(ledger));
	SP_EXPECT(!evidence_ledger_knows_anything(evidence_ledger_new()));
}

/**
 * @brief Bit claims: contradiction, open label, hole, invented member, denial.
 */

static void test_validate_bits(void)
{
	struct evidence_ledger *ledger = structure_ledger();
	sp_val *found;

	found = evidence_guard_validate("**Vertical Beamwidth**: occupies bits 31..16.", ledger);
	SP_EXPECT_INT(spv_len(found), 1);
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "label"), "Vertical Beamwidth");
	SP_EXPECT_STR(sp_json_dumps(spv_get(spv_at(found, 0), "span")), "[2, 44]");
	SP_EXPECT_STR(reasons(found), "range contradicts the established position");

	SP_EXPECT_STR(reasons(evidence_guard_validate("Reserved occupies bits 31..16.", ledger)),
		      "the label is present in the evidence with no established position or "
		      "width");
	SP_EXPECT_INT(spv_len(evidence_guard_validate(
			      "Bits 31..16 remain unclaimed by the established fields.", ledger)),
		      0);
	found = evidence_guard_validate("struct { uint16_t vbw : 16; uint16_t pad : 16; };",
					ledger);
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "detail"), "pad : 16");
	SP_EXPECT_STR(reasons(found), "a structural region the evidence does not name");
	SP_EXPECT_INT(spv_len(evidence_guard_validate("Vertical Beamwidth is bits 15..0.", ledger)),
		      0);
	found = evidence_guard_validate(
		"The standard does not specify the bit range of Vertical Beamwidth.", ledger);
	SP_EXPECT_STR(spv_get_str(spv_at(found, 0), "kind"), "CONTRADICTS_ESTABLISHED_EVIDENCE");
	SP_EXPECT_STR(reasons(found), "the evidence establishes Vertical Beamwidth at bits 15..0");
}

/**
 * @brief Octet claims: forced placement, wrong offset, table row, outside the record.
 */

static void test_validate_octets(void)
{
	struct evidence_ledger *ledger = octet_ledger();
	sp_val *explained;

	SP_EXPECT_INT(spv_len(evidence_guard_validate("Reserved occupies octets 4..7.", ledger)),
		      0);
	explained = evidence_guard_explain("Reserved occupies octets 4..7.", ledger);
	SP_EXPECT_STR(sp_json_dumps(explained),
		      "[{\"label\": \"Reserved\", \"detail\": \"octet offset 4\", \"path\": "
		      "\"DETERMINISTIC_ENTAILMENT\", \"reason\": \"\", \"proof\": {\"interval\": "
		      "[4, 7], \"extent\": 8, \"occupied\": [[0, 1], [2, 3]], \"width\": 4}}]");
	SP_EXPECT_STR(reasons(evidence_guard_validate("Reserved occupies octet 3.", ledger)),
		      "the only placement the evidence forces is octets 4..7");
	SP_EXPECT_STR(reasons(evidence_guard_validate("| Field | Offset | Length |\n|---|---|---|\n"
						      "| Msg Type | 1 | 2 |\n| Reserved | 4 | 4 |\n",
						      ledger)),
		      "offset contradicts the established position");
	SP_EXPECT_STR(reasons(evidence_guard_validate("Vendor data sits at offset 9.", ledger)),
		      "the claimed octets lie outside the established 8-octet record");
	SP_EXPECT_STR(sp_json_dumps(evidence_guard_entailed_octets(ledger)),
		      "{\"reserved\": [4, 7]}");
}

/**
 * @brief The grounded rendering of both ledgers, and a clean answer left alone.
 */

static void test_rendering(void)
{
	struct evidence_guard_guard_result *result;

	SP_EXPECT_STR(evidence_guard_safe_rendering(structure_ledger(), NULL),
		      "Established by the normative evidence:\n"
		      "- Vertical Beamwidth — bits 15..0 of word 0\n\n"
		      "Unresolved:\n"
		      "- Reserved — normative position and width are not established.\n"
		      "- Spare Bits — normative position and width are not established.\n\n"
		      "Arithmetic observation (not a normative assignment):\n"
		      "- word 0: bits 31..16 are currently unclaimed by the established fields.\n\n"
		      "Constraint: the available evidence does not establish that any unresolved "
		      "label occupies those bits, so no complete structure definition can be "
		      "produced from it.\n\n"
		      "Sources: S1, S2");
	SP_EXPECT_STR(evidence_guard_safe_rendering(octet_ledger(), NULL),
		      "Established by the normative evidence:\n"
		      "- Header — a 8-octet record\n"
		      "- Msg Type — octet offset 0, length 2 octets\n"
		      "- Length — octet offset 2, length 2 octets\n"
		      "- Reserved — octets 4..7, length 4 octets; the evidence gives no offset for "
		      "it, and this is the only interval its stated length can occupy");

	result = evidence_guard_guard("fine", octet_ledger());
	SP_EXPECT(!result->replaced);
	SP_EXPECT_STR(result->answer, "fine");
	result = evidence_guard_guard("Reserved occupies bits 31..16.", structure_ledger());
	SP_EXPECT(result->replaced);
	SP_EXPECT(sp_startswith(result->answer, "Established by the normative evidence:"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_observe);
	SP_RUN(test_validate_bits);
	SP_RUN(test_validate_octets);
	SP_RUN(test_rendering);

	return sp_test_report();
}
