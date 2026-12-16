/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the guard on statements that speak for the bound standard. The
 * expected values are the reference implementation's output on the same
 * answer.
 */

#include <client/evidence/conformance_guard.h>
#include <client/normative/normative_precedence.h>
#include <common/sp_test.h>

#define ANSWER                                                                              \
	"## What the standard says about SGIs\nRule 8.4.1.1-2 requires exactly one of "         \
	"AckV/AckX/AckS. So the standard requires exactly one bit. The standard permits AckS "  \
	"to be combined with AckX. The standard does not specify ordering. What does the "      \
	"standard require? Later. More. Even more. Rule 9.9-1 says it may be set."

#define KEPT                                                                                \
	"## What the standard says about SGIs\nRule 8.4.1.1-2 requires exactly one of "         \
	"AckV/AckX/AckS. So the standard requires exactly one bit. The standard permits AckS "  \
	"to be combined with AckX. The standard does not specify ordering. What does the "      \
	"standard require? Later. More. Even more. "

/**
 * @brief Which sentences state a requirement, and what they state.
 */

static void test_sentences(void)
{
	static const char *const want[][2] = {
		{ "## What the standard says about SGIs", "" },
		{ "Rule 8.4.1.1-2 requires exactly one of AckV/AckX/AckS.",
		  " exactly one of AckV/AckX/AckS." },
		{ "So the standard requires exactly one bit.", " exactly one bit." },
		{ "The standard permits AckS to be combined with AckX.",
		  " AckS to be combined with AckX." },
		{ "The standard does not specify ordering.", "" },
		{ "What does the standard require?", "" },
		{ "Later.", "" }, { "More.", "" }, { "Even more.", "" },
		{ "Rule 9.9-1 says it may be set.", " it may be set." },
	};
	Strv *parts = normative_precedence_sentences(ANSWER);

	SP_EXPECT_INT(parts->len, SP_ARRAY_LEN(want));

	for (size_t i = 0; i < parts->len && i < SP_ARRAY_LEN(want); i++) {
		SP_EXPECT_STR(parts->items[i], want[i][0]);
		SP_EXPECT_STR(normative_precedence_stated_content(parts->items[i], NULL), want[i][1]);
	}
}

/**
 * @brief Findings, the note that replaces them, and the guard's decision.
 */

static void test_guard(void)
{
	ClauseLedger *ledger = ClauseLedger::create();
	ClauseLedger *empty = ClauseLedger::create();
	struct normative_precedence_guard_result *result;
	Strv *replaced;
	sp_val *binding = spv_dict_of(
		"standard_id", spv_str("EX-STD"), "revision", spv_str("1.0"),
		"companions", spv_list_of(1, spv_dict_of("standard_id", spv_str("EX-B"),
							 "revision", spv_str("2"), NULL)), NULL);

	Set::add(ledger->sections, "8.4.1.1");
	Set::add(ledger->sections, "8.3");
	Set::add(ledger->sections, "10.2");
	SP_EXPECT_STR(sp_json_dumps(normative_precedence_findings(ANSWER, ledger, NULL)),
		      "[{\"kind\": \"UNGROUNDED_REQUIREMENT\", \"sentence\": \"Rule 9.9-1 says it may "
		      "be set.\", \"clauses\": [\"9.9\"]}]");
	SP_EXPECT_STR(normative_precedence_sanitize(ANSWER, ledger, "EX-STD", "1.0", binding,
						    &replaced),
		      KEPT "No requirement of EX-STD 1.0 or EX-B 2 is stated here: the clauses read "
		      "this turn are §8.3, §8.4.1.1, §10.2, and none of them was cited for it. Only "
		      "the document establishes what it requires -- code, comments and notes "
		      "describe the implementation.");
	SP_EXPECT_STR(sp_join("|", replaced), "Rule 9.9-1 says it may be set.");

	result = normative_precedence_guard(ANSWER, empty, NULL, NULL, NULL);
	SP_EXPECT(result->fired);
	SP_EXPECT_STR(result->answer,
		      "## What the standard says about SGIs\nNo requirement of the bound standard "
		      "is stated here: no clause of it was read this turn, and nothing else "
		      "establishes what it requires.   The standard does not specify ordering. "
		      "What does the standard require? Later. More. Even more.");

	result = normative_precedence_guard("Nothing here.", empty, NULL, NULL, NULL);
	SP_EXPECT(!result->fired);
	SP_EXPECT_STR(result->answer, "Nothing here.");
	SP_EXPECT_INT(spv_len(result->problems), 0);
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when they all pass, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_sentences);
	SP_RUN(test_guard);

	return sp_test_report();
}
