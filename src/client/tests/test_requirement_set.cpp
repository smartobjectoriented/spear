/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the requirement set a grounded turn hands the next one. The
 * expected values are the reference implementation's output on the same
 * inputs, except where a check says it covers a corrected defect.
 */

#include <client/normative/normative_claims.h>
#include <client/normative/provision_identity.h>
#include <client/normative/requirement_set.h>
#include <common/sp_test.h>
#include <client/standard/standard_answer_policy.h>

/**
 * @brief Citations, triggers and coordinated families read from text.
 */

static void test_reading(void)
{
	SP_EXPECT_STR(sp_join("|", sp_set_sorted(requirement_set_citations_in(
			      "See Rule 8.4.1.1-3, §8.5 and table 4.2-1; also clause 7"))),
		      "4.2-1|7|8.4.1.1-3|8.5");
	SP_EXPECT_STR(requirement_set_trigger_of(
			      "The sender shall reply  when the request\n arrives; otherwise not."),
		      "when the request arrives");
	SP_EXPECT_STR(sp_join("|", requirement_set_family_of("one for each of ReqV, ReqX or ReqS "
							     "packets")),
		      "ReqV|ReqX|ReqS");
	SP_EXPECT_STR(sp_join("|", requirement_set_family_of("Alpha, Bravo, Charlie")),
		      "Alpha|Bravo|Charlie");
	SP_EXPECT_INT(requirement_set_family_of("the a, b")->len, 0);
	SP_EXPECT(requirement_set_refers_back("Now make the code comply with this"));
	SP_EXPECT(!requirement_set_refers_back("Add a --verbose flag"));
}

/**
 * @brief Matching citations, dispositions and their history.
 */

static void test_set(void)
{
	static const char *const citations[][2] = {
		{ "std-0123456789ab", "Rule 8.4.1.1-3" }, { "Rule 9.1-2", "Rule 9.1-2" },
		{ "doc §8.4.1.1, p.3", "Rule 8.4.1.1-3" }, { "§8.4", "Rule 8.4.1.1-3" },
		{ "9.1", "Rule 9.1-2" }, { "nothing", NULL },
	};
	struct sp_vec *items = sp_vec_new();
	struct requirement_set *set;
	struct requirement *item;
	sp_val *round;

	item = requirement_new("Rule 8.4.1.1-3");
	item->section = "8.4.1.1";
	item->source_id = "std-0123456789ab";
	sp_vec_push(items, item);
	sp_vec_push(items, requirement_new("Rule 9.1-2"));
	item = requirement_new("Permission 9.2-1");
	item->origin = "retrieved, not named";
	sp_vec_push(items, item);
	set = requirement_set_new(items, "t1");

	for (size_t i = 0; i < SP_ARRAY_LEN(citations); i++) {
		item = requirement_set_match(set, citations[i][0]);
		SP_EXPECT_STR(item ? item->key : NULL, citations[i][1]);
	}

	SP_EXPECT_INT(requirement_set_len(set), 2);
	SP_EXPECT_STR(sp_join("|", requirement_set_keys(set)), "Rule 8.4.1.1-3|Rule 9.1-2");

	item = requirement_set_dispose(set, "rule 9.1-2", "change_planned",
				       sp_repeat("x", 250), NULL);
	SP_EXPECT_STR(item->disposition, "change_planned");
	SP_EXPECT_INT(strlen(item->note), 250);
	requirement_set_dispose(set, "Rule 9.1-2", "satisfied_already", NULL, "harness");
	requirement_set_dispose(set, "Rule 9.1-2", "undetermined", NULL, NULL);
	SP_EXPECT_STR(sp_json_dumps(requirement_set_revisions(set)),
		      "{\"Rule 9.1-2\": [\"change_planned\", \"undetermined\"]}");
	SP_EXPECT_INT(requirement_set_stated_revisions(set, requirement_set_get(set, "Rule 9.1-2")),
		      2);
	SP_EXPECT_INT(requirement_set_open_items(set)->len, 2);

	round = requirement_set_to_val(requirement_set_from_val(requirement_set_to_val(set)));
	SP_EXPECT_STR(sp_json_dumps(round), sp_json_dumps(requirement_set_to_val(set)));
}

/**
 * @brief Builds a policy whose claim evidence observed one payload.
 *
 * @param payload  Tool result the ledger observes.
 * @return The policy.
 */

static struct standard_answer_policy *policy_of(sp_val *payload)
{
	struct standard_answer_policy *policy = SP_NEW(struct standard_answer_policy);

	policy->claim_evidence = SP_NEW(struct normative_evidence);
	policy->claim_evidence->provisions = provision_ledger_new();
	provision_ledger_observe(policy->claim_evidence->provisions, payload);

	return policy;
}

/**
 * @brief Publishing from the ledger, named provisions first.
 *
 * The section of a carried requirement is its key's section: the original
 * looked it up on the record, which has none, so every requirement carried
 * an empty section and the set was ordered by printed key alone.
 */

static void test_publish(void)
{
	struct standard_answer_policy *policy = policy_of(spv_dict_of("r", spv_list_of(2,
		spv_dict_of("text", spv_str("Rule 8.3.1-1: The sender shall send ack when ready. "
					    "Rule 8.2-1: The node must log A, B or C."),
			    "section", spv_str("8.3.1"), "source_id", spv_str("u1"), NULL),
		spv_dict_of("text", spv_str("Recommendation 8.1-1: should do."),
			    "section", spv_str("8.1"), "source_id", spv_str("u2"), NULL)), NULL));
	struct requirement_set *set = requirement_set_publish(policy, "As Rule 8.3.1-1 says", "",
							      REQUIREMENT_SET_CARRY_LIMIT);
	struct requirement *item;

	SP_EXPECT_INT(set->items->len, 2);
	item = static_cast<struct requirement*>(set->items->items[0]);
	SP_EXPECT_STR(item->key, "Rule 8.3.1-1");
	SP_EXPECT_STR(item->origin, "cited");
	SP_EXPECT_STR(item->trigger, "when ready");
	SP_EXPECT_STR(item->section, "8.3.1");
	item = static_cast<struct requirement*>(set->items->items[1]);
	SP_EXPECT_STR(item->key, "Rule 8.2-1");
	SP_EXPECT_STR(item->origin, "retrieved, not named in the answer");

	policy = policy_of(spv_dict_of("text", spv_str("Rule 10.1-1: It shall be. "
							"Rule 9.1-1: It shall be too."),
				       "section", spv_str("9"), "source_id", spv_str("u3"), NULL));
	set = requirement_set_publish(policy, "", "", REQUIREMENT_SET_CARRY_LIMIT);
	SP_EXPECT_INT(set->items->len, 2);
	SP_EXPECT_STR(((struct requirement *)set->items->items[0])->key, "Rule 9.1-1");
	SP_EXPECT_STR(((struct requirement *)set->items->items[1])->key, "Rule 10.1-1");
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when they all pass, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_reading);
	SP_RUN(test_set);
	SP_RUN(test_publish);

	return sp_test_report();
}
