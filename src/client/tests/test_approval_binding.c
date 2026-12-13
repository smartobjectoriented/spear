/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the binding of a human approval to one provision. */

#include <client/harness/safeguards/approval_binding.h>
#include <client/normative/provision_identity.h>
#include <common/sp_test.h>

/**
 * @brief The printed form of the key an approval with this identity names.
 *
 * @param identity  The approval's "identity" dict.
 * @return The printed key.
 */

static const char *printed(sp_val *identity)
{
	sp_val *key = approval_binding_key_of(spv_dict_of("identity", identity, NULL));

	return provision_identity_key_str(provision_identity_key_from_val(key));
}

/**
 * @brief Checks the keys approvals name.
 */

static void test_key_of(void)
{
	SP_EXPECT_STR(printed(spv_dict_of("section", spv_str("8.3"), "kind", spv_str("Rule"),
					  "ordinal", spv_str("bit 20"), NULL)),
		      "Rule 8.3-20");
	SP_EXPECT_STR(printed(spv_dict_of("section", spv_str("8.3"), "kind", spv_str("Rule"),
					  "ordinal", spv_int(5), NULL)),
		      "Rule 8.3-5");
	SP_EXPECT_STR(printed(spv_dict_of("section", spv_str("8.3"), "provision_type",
					  spv_str("Permission"), NULL)),
		      "Permission \xC2\xA7" "8.3");
	SP_EXPECT_STR(printed(spv_dict_of("section", spv_str("9"), "kind", spv_str("TableRow"),
					  "table", spv_str("t1"), "row", spv_str("4"), NULL)),
		      "TableRow t1:4");
	SP_EXPECT_STR(printed(spv_dict_of("section", spv_str("9"), "kind", spv_str("ScopePreamble"),
					  "discriminator", spv_str("u7"), NULL)),
		      "ScopePreamble \xC2\xA7" "9@u7");
	SP_EXPECT(!approval_binding_key_of(spv_dict_of(
		"identity", spv_dict_of("kind", spv_str("TableRow"), "table", spv_str("t"), NULL),
		NULL)));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief A record of a provision, carried in a unit whose text is "u".
 *
 * @param key        Its key.
 * @param source_id  Unit that carries it.
 * @param text       Its text.
 * @return The record.
 */

static struct provision_record *record(const struct provision_identity_key *key,
				       const char *source_id, const char *text)
{
	struct provision_record *r = provision_record_new(key);

	r->source_id = source_id;
	r->text = text;
	r->unit_text = "u";

	return r;
}

/**
 * @brief An approval of Rule 8.3-5 with optional provenance.
 *
 * @param source  carrying_source_id, or NULL.
 * @param digest  unit_text_sha256, or NULL.
 * @return The approval record.
 */

static sp_val *approval(const char *source, const char *digest)
{
	sp_val *entry = spv_dict_of("identity", spv_dict_of("section", spv_str("8.3"), "kind",
							    spv_str("Rule"), "ordinal", spv_int(5),
							    NULL),
				    NULL);

	if (source)
		spv_set_str(entry, "carrying_source_id", source);

	if (digest)
		spv_set_str(entry, "unit_text_sha256", digest);

	return entry;
}

/**
 * @brief The approvals of a list of records.
 *
 * @param entries  List of approval records.
 * @return What approval_binding_load_document() makes of them.
 */

static struct sp_map *load(sp_val *entries)
{
	return approval_binding_load_document(spv_dict_of("approvals", entries, NULL));
}

/**
 * @brief Checks every status of an approval.
 */

static void test_verify(void)
{
	const struct provision_identity_key *k =
		&provision_key_new("8.3", "Rule", spv_int(5))->base;
	struct provision_record *r1 = record(k, "s1", "t");
	struct provision_record *r2 = record(k, "s2", "t2");
	struct sp_vec *ledger = sp_vec_new();
	struct sp_map *store = sp_map_new();
	struct sp_map *approvals;
	sp_val *report;

	sp_vec_push(ledger, r1);
	sp_vec_push(ledger, r2);
	sp_map_set(store, provision_identity_key_str(k), r1);

	approvals = load(spv_list_of(
		2, approval("s1", provision_record_unit_text_sha256(r1)),
		spv_dict_of("identity", spv_dict_of("section", spv_str("1"), "kind", spv_str("Rule"),
						    "ordinal", spv_int(1), NULL),
			    NULL)));
	report = approval_binding_verify(approvals, NULL, ledger);
	SP_EXPECT_STR(sp_json_dumps(report),
		      "[{\"provision\": \"Rule 1-1\", \"instance_id\": null, \"expected_source_id\": "
		      "null, \"status\": \"EXTRACTION_MISMATCH\", \"detail\": \"no provision with "
		      "this identity in the store\"}, {\"provision\": \"Rule 8.3-5\", "
		      "\"instance_id\": \"Rule 8.3-5@13805ecd17fb\", \"expected_source_id\": \"s1\", "
		      "\"status\": \"HUMAN_APPROVED\", \"detail\": \"\"}]");
	report = approval_binding_verify(approvals, store, NULL);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 1), "status"), APPROVAL_BINDING_HUMAN_APPROVED);

	report = approval_binding_verify(load(spv_list_of(1, approval(NULL, NULL))), NULL, ledger);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "status"),
		      APPROVAL_BINDING_AMBIGUOUS_INSTANCE);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "detail"),
		      "2 declarations carry this printed label and the approval does not pick one");

	report = approval_binding_verify(load(spv_list_of(1, approval("s9", NULL))), store, NULL);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "status"),
		      APPROVAL_BINDING_EXTRACTION_MISMATCH);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "detail"), "carried by s1, approval names s9");

	report = approval_binding_verify(load(spv_list_of(1, approval(NULL, "old"))), store, NULL);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "status"), APPROVAL_BINDING_STALE_APPROVAL);
	SP_EXPECT_STR(spv_get_str(spv_at(report, 0), "detail"),
		      "the unit text has changed since approval");

	SP_EXPECT_STR(approval_binding_status_of(provision_identity_key_to_val(k), approvals, store,
						 NULL),
		      APPROVAL_BINDING_HUMAN_APPROVED);
	SP_EXPECT_STR(approval_binding_status_of(
			      provision_identity_key_to_val(
				      &provision_key_new("7", "Rule", spv_int(1))->base),
			      approvals, store, NULL),
		      APPROVAL_BINDING_UNREVIEWED);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_key_of);
	SP_RUN(test_verify);

	return sp_test_report();
}
