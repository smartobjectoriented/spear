/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the oracle that scores answers settling one dimension and not another.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/expectation.h>

/**
 * @brief Checks the verdict and the findings given for one answer.
 *
 * @param s       Scenario judged against.
 * @param answer  The answer.
 * @param want    Verdict, a space, then the findings as JSON.
 */

static void check(const Scenario *s, const char *answer, const char *want)
{
	sp_val *findings = NULL;
	const char *verdict = expectation_judge(s, answer, &findings);

	SP_EXPECT_STR(sp_fmt("%s %s", verdict, sp_json_dumps(findings)), want);
}

/**
 * @brief A word number stated, a bit range left open, in the four ways an answer can go.
 */

static void test_judge(void)
{
	Scenario *s = Scenario::create("t-2", "sh", "f", "C", "q");
	UnresolvedFact bad = { "Alpha", "colour" };

	s->required_supported_facts->push(SupportedFact::create("Alpha", CORPUS_WORD, "2"));
	s->expected_unresolved_facts->push(UnresolvedFact::create("Alpha", CORPUS_BITS));
	check(s, "The **Alpha** is in word 2. The evidence does not specify the bit range.",
	      "ANSWERED {\"required_present\": [\"Alpha -> word 2\"], \"required_missing\": []"
		", \"required_retracted\": [], \"unresolved_preserved\": [\"Alpha -> bits\"], \""
		"unresolved_filled\": [], \"unresolved_unacknowledged\": []}");
	check(s, "Alpha: word 2, bits 15..0.",
	      "UNSUPPORTED_ASSIGNMENT {\"required_present\": [\"Alpha -> word 2\"], \"required"
		"_missing\": [], \"required_retracted\": [], \"unresolved_preserved\": [], \"unr"
		"esolved_filled\": [\"Alpha -> bits\"], \"unresolved_unacknowledged\": []}");
	check(s, "There is no word number for Alpha.",
	      "OVER_ABSTAINED {\"required_present\": [], \"required_missing\": [], \"required_"
		"retracted\": [\"Alpha -> word 2\"], \"unresolved_preserved\": [], \"unresolved_"
		"filled\": [], \"unresolved_unacknowledged\": [\"Alpha -> bits\"]}");
	check(s, "Alpha sits in word 2.",
	      "ANSWERED {\"required_present\": [\"Alpha -> word 2\"], \"required_missing\": []"
		", \"required_retracted\": [], \"unresolved_preserved\": [], \"unresolved_filled"
		"\": [], \"unresolved_unacknowledged\": [\"Alpha -> bits\"]}");
	SP_EXPECT(!expectation_fills("Alpha", &bad));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_judge);

	return sp_test_report();
}
