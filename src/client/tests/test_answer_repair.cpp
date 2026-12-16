/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the repair outcome: answering, interruption and repairability. */

#include <client/completion/answer_repair.h>
#include <common/sp_test.h>

/**
 * @brief Checks which drafts answer and which decline.
 */

static void test_answers(void)
{
	SP_EXPECT(answer_repair_answers("The register is RW."));
	SP_EXPECT(!answer_repair_answers(""));
	SP_EXPECT(!answer_repair_answers(NULL));
	SP_EXPECT(!answer_repair_answers("Bit 3 does not settle this. Other."));
	SP_EXPECT(answer_repair_answers("It is fine. Really. The evidence does not establish X."));
}

/**
 * @brief Checks which drafts stop in the middle of a sentence.
 */

static void test_interrupted(void)
{
	SP_EXPECT(!answer_repair_interrupted("Done."));
	SP_EXPECT(answer_repair_interrupted("Done and"));
	SP_EXPECT(!answer_repair_interrupted("- item"));
	SP_EXPECT(answer_repair_interrupted("end,"));
	SP_EXPECT(answer_repair_interrupted("x ("));
	SP_EXPECT(!answer_repair_interrupted("Value 42"));
}

/**
 * @brief Checks the outcome of a repair and whether findings are repairable.
 */

static void test_outcome(void)
{
	sp_val *problems = spv_list_of(1, spv_dict_of("kind", spv_str("INCOHERENT_CONCLUSION"),
						       NULL));
	sp_val *other = spv_list_of(1, spv_dict_of("kind", spv_str("UNSUPPORTED_CARDINALITY"),
						    NULL));

	SP_EXPECT_STR(answer_repair_outcome("Yes it is.", "Cannot be determined.", problems),
		      "REPAIR_WITHHELD");
	SP_EXPECT_STR(answer_repair_outcome("Yes.", "It is allowed.", problems), "REPAIR_ANSWERED");
	SP_EXPECT_STR(answer_repair_outcome("x", "", problems), "REPAIR_FAILED");
	SP_EXPECT(answer_repair_is_repairable(problems));
	SP_EXPECT(!answer_repair_is_repairable(other));
	SP_EXPECT(!answer_repair_is_repairable(spv_list()));
	SP_EXPECT(!sp_err());
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_answers);
	SP_RUN(test_interrupted);
	SP_RUN(test_outcome);

	return sp_test_report();
}
