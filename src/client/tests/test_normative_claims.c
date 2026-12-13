/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of normative/normative_claims: answers checked against the evidence
 * they rest on. Expected values are the reference output on the same inputs.
 */

#include <common/sp_test.h>
#include <client/normative/normative_claims.h>

/**
 * @brief Builds the evidence of a turn that read one Rule and one Permission.
 *
 * @return The evidence.
 */

static struct normative_evidence *sample(void)
{
	sp_val *payload = sp_json_loads(
		"{\"results\": [{\"section\": \"8.4\", \"source_id\": \"s1\", \"modality\": "
		"\"SHALL\", \"text\": \"Rule 8.4-1: The packet shall carry only one subtype "
		"indicator. IRM, bit [40] is set.\"}, {\"section\": \"8.2\", \"source_id\": "
		"\"s2\", \"modality\": \"MAY\", \"snippet\": \"Permission 8.2-1: The device may "
		"send at most three Req-V requests.\"}]}");

	return normative_evidence_observe(normative_evidence_new(), payload);
}

/**
 * @brief Identifiers, normalisation, the principal sentence and claim levels.
 */

static void test_reading(void)
{
	struct sp_strv *ids =
		normative_claims_identifiers_in("The AckV field and Req-V, ReqV, NACK, KiB, "
						"CmdReport AckV");
	sp_val *level;

	SP_EXPECT_STR(sp_join(",", ids), "AckV,Req-V,ReqV,CmdReport");
	SP_EXPECT_STR(normative_claims_normalise("Req-V x_y"), "reqvxy");
	SP_EXPECT_STR(normative_claims_principal("## **Yes, it may.** More text.\nSecond"),
		      "Yes, it may.** More text.");
	SP_EXPECT_STR(normative_claims_principal("No source file was read.\n- No, it shall not. x"),
		      "No, it shall not.");
	SP_EXPECT(normative_claims_claim_level("There is no requirement to do it.", NULL) == NULL);
	level = normative_claims_claim_level("Yes, it should X", "Is a Controllee required to X?");
	SP_EXPECT_INT(spv_as_int(level, -1), 3);
	SP_EXPECT_INT(spv_as_int(normative_claims_claim_level("It must not be sent", ""), -1), 3);
	SP_EXPECT(normative_claims_claim_level("Hello", "") == NULL);
}

/**
 * @brief What the evidence itself establishes.
 */

static void test_evidence(void)
{
	struct normative_evidence *e = sample();

	SP_EXPECT_INT(normative_evidence_level(e), 3);
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(normative_evidence_identifiers(e))), "reqv");
	SP_EXPECT_STR(sp_join(",", normative_evidence_identifier_forms(e)), "Req-V");
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(normative_evidence_bound_values(e))), "one,three");
	SP_EXPECT(normative_evidence_states_bound_of(e, "3"));
	SP_EXPECT(!normative_evidence_states_bound_of(e, "two"));
	SP_EXPECT_INT(normative_evidence_level_for(e, sp_strv_of("Rule 8.4-1", NULL)), 3);
	SP_EXPECT_INT(normative_evidence_level_for(e, sp_strv_of("8.2-1", NULL)), 1);
	SP_EXPECT_INT(normative_evidence_level_for(e, sp_strv_of("9.9-9", NULL)), 3);
}

/**
 * @brief The guard on answers that each trip one check, or none.
 */

static void test_guard(void)
{
	static const struct {
		const char *answer, *question, *problems, *text;
		bool fired;
	} cases[] = {
	{ "Yes, an Acknowledge packet may carry more than one subtype i"
	  "ndicator. Per Rule 8.4-1 it shall carry only one.",
	  "May it carry more than one?",
	  "[{\"kind\": \"INCOHERENT_CONCLUSION\", \"sentence\": \"Yes, an Ackn"
	  "owledge packet may carry more than one subtype indicator.\", "
	  "\"contradicted_by\": \" Per Rule 8.4-1 it shall carry only one."
	  "\", \"source\": \"self\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - the o"
	  "pening conclusion contradicts the evidence the answer itself"
	  " relies on.\nClauses read this turn: §8.2, §8.4.",
	  true },
	{ "The maximum is three, per Permission 8.2-1.",
	  "What is the maximum number of requests?",
	  "[]",
	  "The maximum is three, per Permission 8.2-1.",
	  false },
	{ "The maximum is five, per Permission 8.2-1.",
	  "What is the maximum number of requests?",
	  "[{\"kind\": \"UNSUPPORTED_CARDINALITY\", \"sentence\": \"The maximu"
	  "m is five, per Permission 8.2-1.\", \"asserted\": \"five\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - a bou"
	  "nd of five is asserted; no retrieved clause states one. Coun"
	  "ting flags, types or examples does not establish a limit.\nCl"
	  "auses read this turn: §8.2, §8.4.",
	  true },
	{ "Yes, it is required: Permission 8.2-1 says so.",
	  "Is it required?",
	  "[{\"kind\": \"STRENGTHENED_MODALITY\", \"sentence\": \"Yes, it is r"
	  "equired: Permission 8.2-1 says so.\", \"claimed\": \"requirement"
	  "\", \"supported\": \"permission\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - the c"
	  "onclusion states a requirement; the evidence establishes a p"
	  "ermission.\nClauses read this turn: §8.2, §8.4.",
	  true },
	{ "Permission 8.2-1 is a binding requirement.",
	  "",
	  "[{\"kind\": \"STRENGTHENED_MODALITY\", \"sentence\": \"Permission 8"
	  ".2-1 is a binding requirement.\", \"claimed\": \"requirement\", \""
	  "supported\": \"permission\"}, {\"kind\": \"MISATTRIBUTED_FORCE\", \""
	  "reference\": \"Permission 8.2-1\", \"role\": \"PERMISSION\", \"claim"
	  "ed\": \"requirement\", \"supported\": \"permission\", \"sentence\": \""
	  "Permission 8.2-1 is a binding\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - the c"
	  "onclusion states a requirement; the evidence establishes a p"
	  "ermission.\n  - Permission 8.2-1 is credited with requirement"
	  " force; its role is permission and supports permission. A mo"
	  "dal verb inside a provision does not change what the provisi"
	  "on is.\nClauses read this turn: §8.2, §8.4.",
	  true },
	{ "The FooBar field holds IRM, bit [4].",
	  "",
	  "[{\"kind\": \"UNGROUNDED_IDENTIFIER\", \"identifier\": \"FooBar\", \""
	  "read_from_code\": false, \"provenance\": \"\"}, {\"kind\": \"MISPOSI"
	  "TIONED_FIELD\", \"identifier\": \"IRM\", \"claimed\": \"[4]\", \"state"
	  "d\": \"[40]\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - FooBa"
	  "r: named in the answer, present in no retrieved unit.\n  - IR"
	  "M is placed at bit [4]; the retrieved description places it "
	  "at [40].\nClauses read this turn: §8.2, §8.4.",
	  true },
	{ "| IRM | [41:40] |",
	  "",
	  "[{\"kind\": \"MISPOSITIONED_FIELD\", \"identifier\": \"IRM\", \"claim"
	  "ed\": \"[41:40]\", \"stated\": \"[40]\"}]",
	  "The retrieved normative evidence does not support this answe"
	  "r as written, so it is withheld rather than shown.\n  - IRM i"
	  "s placed at bit [41:40]; the retrieved description places it"
	  " at [40].\nClauses read this turn: §8.2, §8.4.",
	  true },
	{ "The AckZ flag is set. Rule 8.4-1 says the packet shall carry"
	  " only one subtype indicator.",
	  "",
	  "[{\"kind\": \"UNGROUNDED_IDENTIFIER\", \"identifier\": \"AckZ\", \"re"
	  "ad_from_code\": false, \"provenance\": \"\"}]",
	  "Rule 8.4-1 says the packet shall carry only one subtype indi"
	  "cator.\n\nWithheld from this answer: the statements naming wha"
	  "t the retrieved normative evidence does not support.\n  - Ack"
	  "Z: named in the answer, present in no retrieved unit.",
	  true },
	};
	struct normative_evidence *e = sample();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		sp_val *problems = NULL;
		bool fired = false;
		const char *text = normative_claims_guard(cases[i].answer, e, cases[i].question, NULL,
							  NULL, NULL, &problems, &fired);

		SP_EXPECT_STR(text, cases[i].text);
		SP_EXPECT_STR(sp_json_dumps(problems), cases[i].problems);
		SP_EXPECT(fired == cases[i].fired);
	}
}

/**
 * @brief A name read from code grounds nothing once the standard is said to state it.
 */

static void test_code_names(void)
{
	struct normative_evidence *e = sample();
	struct sp_set *permitted = sp_set_of("ZipZap", NULL);

	SP_EXPECT_STR(sp_json_dumps(normative_claims_findings("ZipZap uses Rule 8.4-1.", e, NULL,
							      permitted, NULL, NULL)),
		      "[]");
	SP_EXPECT_STR(sp_json_dumps(normative_claims_findings(
			      "The standard requires ZipZap to be set (Rule 8.4-1).", e, NULL,
			      permitted, NULL, NULL)),
		      "[{\"kind\": \"UNGROUNDED_IDENTIFIER\", \"identifier\": \"ZipZap\", "
		      "\"read_from_code\": true, \"provenance\": \"CODE_READ\"}]");
}

/**
 * @brief A cited provision without a source id is reported under its section.
 *
 * The original read an attribute the record does not have and crashed here.
 */

static void test_coherence_without_source(void)
{
	struct normative_evidence *e = normative_evidence_observe(
		normative_evidence_new(),
		sp_json_loads("{\"results\": [{\"section\": \"8.4\", \"text\": \"Rule 8.4-1: The "
			      "packet shall carry only one subtype indicator.\"}]}"));

	SP_EXPECT_STR(sp_json_dumps(normative_claims_coherence_findings(
			      "Yes, per Rule 8.4-1 it is fine.", e, NULL)),
		      "[{\"kind\": \"INCOHERENT_CONCLUSION\", \"sentence\": \"Yes, per Rule 8.4-1 "
		      "it is fine.\", \"contradicted_by\": \"Rule 8.4-1: The packet shall carry "
		      "only one subtype indicator.\", \"source\": \"8.4\"}]");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_reading);
	SP_RUN(test_evidence);
	SP_RUN(test_guard);
	SP_RUN(test_code_names);
	SP_RUN(test_coherence_without_source);

	return sp_test_report();
}
