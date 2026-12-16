/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
	SP_EXPECT_STR(sp_join("|", (RequirementSet::citations_in(
			      "See Rule 8.4.1.1-3, §8.5 and table 4.2-1; also clause 7"))->sorted()),
		      "4.2-1|7|8.4.1.1-3|8.5");
	SP_EXPECT_STR(RequirementSet::trigger_of(
			      "The sender shall reply  when the request\n arrives; otherwise not."),
		      "when the request arrives");
	SP_EXPECT_STR(sp_join("|", RequirementSet::family_of("one for each of ReqV, ReqX or ReqS "
							     "packets")),
		      "ReqV|ReqX|ReqS");
	SP_EXPECT_STR(sp_join("|", RequirementSet::family_of("Alpha, Bravo, Charlie")),
		      "Alpha|Bravo|Charlie");
	SP_EXPECT_INT(RequirementSet::family_of("the a, b")->len, 0);
	SP_EXPECT(RequirementSet::refers_back("Now make the code comply with this"));
	SP_EXPECT(!RequirementSet::refers_back("Add a --verbose flag"));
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
	Vec *items = Vec::create();
	RequirementSet *set;
	Requirement *item;
	sp_val *round;

	item = Requirement::create("Rule 8.4.1.1-3");
	item->section = "8.4.1.1";
	item->source_id = "std-0123456789ab";
	items->push(item);
	items->push(Requirement::create("Rule 9.1-2"));
	item = Requirement::create("Permission 9.2-1");
	item->origin = "retrieved, not named";
	items->push(item);
	set = RequirementSet::create(items, "t1");

	for (size_t i = 0; i < SP_ARRAY_LEN(citations); i++) {
		item = set->match(citations[i][0]);
		SP_EXPECT_STR(item ? item->key : NULL, citations[i][1]);
	}

	SP_EXPECT_INT(set->len(), 2);
	SP_EXPECT_STR(sp_join("|", set->keys()), "Rule 8.4.1.1-3|Rule 9.1-2");

	item = set->dispose("rule 9.1-2", "change_planned",
				       sp_repeat("x", 250), NULL);
	SP_EXPECT_STR(item->disposition, "change_planned");
	SP_EXPECT_INT(strlen(item->note), 250);
	set->dispose("Rule 9.1-2", "satisfied_already", NULL, "harness");
	set->dispose("Rule 9.1-2", "undetermined", NULL, NULL);
	SP_EXPECT_STR(sp_json_dumps(set->revisions()),
		      "{\"Rule 9.1-2\": [\"change_planned\", \"undetermined\"]}");
	SP_EXPECT_INT(set->stated_revisions(set->get("Rule 9.1-2")),
		      2);
	SP_EXPECT_INT(set->open_items()->len, 2);

	round = (RequirementSet::from_val(set->to_val()))->to_val();
	SP_EXPECT_STR(sp_json_dumps(round), sp_json_dumps(set->to_val()));
}

/**
 * @brief Builds a policy whose claim evidence observed one payload.
 *
 * @param payload  Tool result the ledger observes.
 * @return The policy.
 */

static StandardAnswerPolicy *policy_of(sp_val *payload)
{
	StandardAnswerPolicy *policy = SP_NEW(StandardAnswerPolicy);

	policy->claim_evidence = SP_NEW(NormativeEvidence);
	policy->claim_evidence->provisions = ProvisionLedger::create();
	policy->claim_evidence->provisions->observe(payload);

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
	StandardAnswerPolicy *policy = policy_of(spv_dict_of("r", spv_list_of(2,
		spv_dict_of("text", spv_str("Rule 8.3.1-1: The sender shall send ack when ready. "
					    "Rule 8.2-1: The node must log A, B or C."),
			    "section", spv_str("8.3.1"), "source_id", spv_str("u1"), NULL),
		spv_dict_of("text", spv_str("Recommendation 8.1-1: should do."),
			    "section", spv_str("8.1"), "source_id", spv_str("u2"), NULL)), NULL));
	RequirementSet *set = RequirementSet::publish(policy, "As Rule 8.3.1-1 says", "",
							      REQUIREMENT_SET_CARRY_LIMIT);
	Requirement *item;

	SP_EXPECT_INT(set->items->len, 2);
	item = static_cast<Requirement*>(set->items->items[0]);
	SP_EXPECT_STR(item->key, "Rule 8.3.1-1");
	SP_EXPECT_STR(item->origin, "cited");
	SP_EXPECT_STR(item->trigger, "when ready");
	SP_EXPECT_STR(item->section, "8.3.1");
	item = static_cast<Requirement*>(set->items->items[1]);
	SP_EXPECT_STR(item->key, "Rule 8.2-1");
	SP_EXPECT_STR(item->origin, "retrieved, not named in the answer");

	policy = policy_of(spv_dict_of("text", spv_str("Rule 10.1-1: It shall be. "
							"Rule 9.1-1: It shall be too."),
				       "section", spv_str("9"), "source_id", spv_str("u3"), NULL));
	set = RequirementSet::publish(policy, "", "", REQUIREMENT_SET_CARRY_LIMIT);
	SP_EXPECT_INT(set->items->len, 2);
	SP_EXPECT_STR(((Requirement *)set->items->items[0])->key, "Rule 9.1-1");
	SP_EXPECT_STR(((Requirement *)set->items->items[1])->key, "Rule 10.1-1");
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
