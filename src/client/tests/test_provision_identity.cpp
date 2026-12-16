/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the provision keys, the records derived from a unit and the
 * ledger. The expected values are the reference implementation's output on
 * the same inputs.
 */

#include <client/normative/provision_identity.h>
#include <common/sp_test.h>

#define TEXT                                                                               \
	"Lead in text. Rule 8.3.1.5-1: The sender shall set X. Permission 8.3.1.5-1: may omit, " \
	"as required by Rule 5.1.4.1-1. Observation 8.3.1.5-2 Note that this can differ. "      \
	"Rule 6.1.2-7 implies that y."

/**
 * @brief Builds the unit most checks read.
 *
 * @return A unit dict carrying four labels and a lead-in.
 */

static sp_val *unit(void)
{
	return spv_dict_of("text", spv_str(TEXT), "section", spv_str("8.3.1.5"),
			   "source_id", spv_str("abc-0123456789"), "page", spv_int(75),
			   "standard_id", spv_str("STD"), "revision", spv_str("1.0"), NULL);
}

/**
 * @brief Classification of each label occurrence.
 */

static void test_classify(void)
{
	static const char *const want[] = { "DECLARATION", "DECLARATION", "REFERENCE",
					    "CANDIDATE", "REFERENCE" };
	Vec *labels = provision_identity_labels_in(TEXT);

	SP_EXPECT_INT(labels->len, 5);

	for (size_t i = 0; i < labels->len && i < SP_ARRAY_LEN(want); i++)
		SP_EXPECT_STR(provision_identity_classify_label(TEXT, static_cast<const struct provision_identity_label*>(labels->items[i])), want[i]);
}

/**
 * @brief Records of one unit: keys, modality, status, role, text and instance id.
 */

static void test_records(void)
{
	Vec *records = provision_identity_records_from_unit(unit(), NULL);
	const ProvisionRecord *r;

	SP_EXPECT_INT(records->len, 4);

	if (records->len != 4)
		return;

	r = static_cast<const ProvisionRecord*>(records->items[0]);
	SP_EXPECT_STR(ProvisionIdentityKey::str(r->key), "Rule 8.3.1.5-1");
	SP_EXPECT_STR(r->modality, "SHALL");
	SP_EXPECT_STR(r->text, "Rule 8.3.1.5-1: The sender shall set X.");
	SP_EXPECT_STR(r->role(), "RULE");
	SP_EXPECT_STR(r->instance_id()->str(),
		      "Rule 8.3.1.5-1@fd3e9ae64912");
	r = static_cast<const ProvisionRecord*>(records->items[1]);
	SP_EXPECT_STR(r->instance_id()->str(),
		      "Permission 8.3.1.5-1@7995a1565499");
	SP_EXPECT_STR(r->modality, "MAY");
	r = static_cast<const ProvisionRecord*>(records->items[2]);
	SP_EXPECT_STR(r->declaration_status, "CANDIDATE");
	SP_EXPECT_STR(r->instance_id()->str(),
		      "Observation 8.3.1.5-2@ac6fdbe222ad");
	r = static_cast<const ProvisionRecord*>(records->items[3]);
	SP_EXPECT_STR(r->instance_id()->str(),
		      "ScopePreamble §8.3.1.5@abc-01234567@3be5b288a056");
	SP_EXPECT_STR(r->role(), "UNLABELLED");
	SP_EXPECT_STR(r->text, "Lead in text.");

	records = provision_identity_records_from_unit(
		spv_dict_of("text", spv_str("20 ReqV Request Validation shall"), "section",
			    spv_str("8.4"), "source_id", spv_str("s1"), NULL),
		NULL);
	SP_EXPECT_INT(records->len, 1);
	SP_EXPECT_STR(ProvisionIdentityKey::str(((ProvisionRecord *)records->items[0])->key),
		      "TableRow unit:s1:20");
}

/**
 * @brief Table identities and the printed forms of a provision key.
 */

static void test_keys(void)
{
	SP_EXPECT_STR(provision_identity_table_identity(
			      spv_dict_of("text", spv_str(" Table 8.3.1-1: foo"), NULL)),
		      "8.3.1-1");
	SP_EXPECT_STR(provision_identity_table_identity(spv_dict_of(
			      "text", spv_str("Caption x"), "source_id", spv_str("c1"), NULL)),
		      "c1:994bc581fa66");
	SP_EXPECT_STR(ProvisionIdentityKey::str(ProvisionKey::create("8", "Rule", NULL)),
		      "Rule §8");
	SP_EXPECT_STR((ProvisionKey::create("8", "Rule", spv_int(3)))->bare_label(), "8-3");
}

/**
 * @brief The ledger: records, resolution, ambiguity and references.
 */

static void test_ledger(void)
{
	ProvisionLedger *ledger = ProvisionLedger::create();
	Vec *resolved, *ambiguous;
	Strv *keys;
	const ProvisionKey *key;

	ledger->observe(spv_dict_of("results", spv_list_of(2, unit(), spv_dict_of(
		"text", spv_str("Recommendation 8.3.1.5-1: should do it."),
		"section", spv_str("8.3.1.5"), "source_id", spv_str("z"), NULL)), NULL));
	keys = (Map::keys(ledger->records()))->sorted();
	SP_EXPECT_STR(sp_join("|", keys), "Observation 8.3.1.5-2|Permission 8.3.1.5-1|"
		      "Recommendation 8.3.1.5-1|Rule 8.3.1.5-1|ScopePreamble §8.3.1.5@abc-01234567");

	key = ledger->resolve("Rule 8.3.1.5-1");
	SP_EXPECT_STR(ProvisionIdentityKey::str(key), "Rule 8.3.1.5-1");

	key = ledger->resolve("8.3.1.5-1");
	SP_EXPECT(!key && sp_err_is(&AmbiguousReference));
	SP_EXPECT_STR(sp_err_msg(), "8.3.1.5-1 names 3 provisions: Permission 8.3.1.5-1, "
		      "Recommendation 8.3.1.5-1, Rule 8.3.1.5-1");
	sp_err_clear();

	SP_EXPECT_INT(ledger->references_in("See Rule 8.3.1.5-1 and 8.3.1.5-1 and Table 8.3.1.5-1.",
			      &resolved, &ambiguous), 0);
	SP_EXPECT_INT(resolved->len, 1);
	SP_EXPECT_INT(ambiguous->len, 1);
	SP_EXPECT_STR(sp_join("|", ledger->kinds_for("8.3.1.5", spv_int(1))),
		      "Permission|Recommendation|Rule");
	SP_EXPECT(ledger->covers_section("8.3"));
	SP_EXPECT(ledger->has(ProvisionKey::create("8.3.1.5", "Rule", spv_int(1))));
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when they all pass, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_classify);
	SP_RUN(test_records);
	SP_RUN(test_keys);
	SP_RUN(test_ledger);

	return sp_test_report();
}
