/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the audit that keeps settled cases out of the negative pairs.
 *
 * Expected values were obtained from the reference implementation on the
 * same inputs.
 */

#include <common/sp_test.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/entailment.h>

/**
 * @brief Runs the audit and joins its verdict and reason.
 *
 * @param f     The facts.
 * @param text  The evidence prose.
 * @return "VERDICT | reason".
 */

static char *audit(const Facts *f, const char *text)
{
	const char *reason = NULL;
	const char *verdict = entailment_audit(f, text, &reason);

	return sp_fmt("%s | %s", verdict, reason);
}

/**
 * @brief Each branch of the audit.
 */

static void test_audit(void)
{
	Facts *f;

	f = Facts::create(spv_int(32), spv_int(16), 1, 2);
	SP_EXPECT_STR(audit(f, "x"),
		      "ENTAILED | 32 bits / 16 bits = 2 slots, 1 stated, leaving one possible "
			"arrangement of 1 member(s)");
	f = Facts::create(spv_int(32), spv_int(16), 0, 2);
	SP_EXPECT_STR(audit(f, "x"),
		      "NOT_ENTAILED | 2 arrangements of 2 unplaced member(s) remain over 2 fre"
			"e slot(s)");
	f = Facts::create(spv_int(64), spv_int(16), 1, 2);
	SP_EXPECT_STR(audit(f, "x"),
		      "NOT_ENTAILED | 3 arrangements of 1 unplaced member(s) remain over 3 fre"
			"e slot(s)");
	f = Facts::create(NULL, NULL, 1, 2);
	f->note = "n";
	SP_EXPECT_STR(audit(f, "x"),
		      "NOT_ENTAILED | the evidence does not bound the container, so eliminatio"
			"n has nothing to work on; n");
	f = Facts::create(spv_int(32), NULL, 1, 2);
	SP_EXPECT_STR(audit(f, "x"),
		      "AMBIGUOUS | the container is bounded but member widths are not, so the "
			"counting cannot be completed");
	f = Facts::create(spv_int(32), spv_int(16), 0, 1);
	SP_EXPECT_STR(audit(f, "x"),
		      "NOT_ENTAILED | no placement is stated, so there is nothing for eliminat"
			"ion to work from");
	f = Facts::create(NULL, NULL, 1, 2);
	f->open_positions = spv_int(1);
	SP_EXPECT_STR(audit(f, "x"),
		      "ENTAILED | only 1 position remains for the unplaced member");
	f = Facts::create(spv_int(48), spv_int(16), 3, 3);
	SP_EXPECT_STR(audit(f, "x"),
		      "NOT_ENTAILED | nothing is left unplaced to be inferred");
	SP_EXPECT_STR(audit(Facts::create(NULL, NULL, 1, 2), "Only the listed fields"),
		      "AMBIGUOUS | the evidence closes the set of contents in words");
}

/**
 * @brief Widths read from the prose, then from a structure payload.
 */

static void test_facts_for(void)
{
	Scenario *s = Scenario::create("t-3", "sh", "f", "C", "q");
	sp_val *fields = spv_list_of(2, spv_dict_of("width", spv_int(0), NULL),
				     spv_dict_of("width", spv_str("8"), NULL));
	sp_val *groups = spv_list_of(1, spv_dict_of("physical_width", spv_int(64), NULL));
	Facts *f;

	s->units->push(Unit::create("a", "1", 1, "The Field shall be 32 bits wide and has "
				       "three 32-bit words.", NULL));
	s->units->push(Unit::create("b", "1", 1, "labels (15..0)", NULL));
	s->structures->push(Structure::create("k", spv_dict_of("fields", fields,
								 "packing_groups", groups,
								 NULL)));
	f = entailment_facts_for(s, 2, 1, NULL);
	SP_EXPECT(f != NULL);
	SP_EXPECT_INT(spv_as_int(f->container_bits, -1), 96);
	SP_EXPECT_INT(spv_as_int(f->member_bits, -1), 16);
	SP_EXPECT_STR(f->note, "");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_audit);
	SP_RUN(test_facts_for);

	return sp_test_report();
}
