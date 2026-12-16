/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of what a normative search ranks and what it only keeps. */

#include <common/sp_test.h>
#include <client/standard/standard_retrieval_policy.h>

/**
 * @brief Checks the ranking decision on short and labelled units.
 */

static void test_retrievable(void)
{
	SP_EXPECT(!standard_retrieval_policy_retrievable("two words", "", false, 5));
	SP_EXPECT(standard_retrieval_policy_retrievable("x", "table_row", false, 5));
	SP_EXPECT(standard_retrieval_policy_retrievable("see rule 5.2-1", NULL, false, 5));
	SP_EXPECT(standard_retrieval_policy_retrievable("x", NULL, true, 5));
	SP_EXPECT(standard_retrieval_policy_carries_sentence("a b c d e", 5));
	SP_EXPECT(!standard_retrieval_policy_carries_sentence(NULL, 5));
	SP_EXPECT(standard_retrieval_policy_carries_printed_identity("Definition 3.5.1-7"));
	SP_EXPECT(!standard_retrieval_policy_carries_printed_identity("Section 3.5.1"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_retrievable);

	return sp_test_report();
}
