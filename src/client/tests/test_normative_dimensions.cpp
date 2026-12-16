/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of normative/normative_dimensions: which dimension a denial is about.
 */

#include <common/sp_test.h>
#include <client/normative/normative_dimensions.h>

/**
 * @brief The earliest noun wins, and the subject after a denial beats the one before.
 */

static void test_dimensions(void)
{
	const char *s = "the standard does not specify the bit ranges within those words";
	const char *s2 = "the bit positions within each word are undefined";

	SP_EXPECT_STR(normative_dimensions_first_noun("the bit ranges within those words"), "bits");
	SP_EXPECT(normative_dimensions_first_noun("nothing here") == NULL);
	SP_EXPECT_STR(normative_dimensions_dimension_of(s, strstr(s, "specify") - s), "bits");
	SP_EXPECT_STR(normative_dimensions_dimension_of(s2, (int64_t)strlen(s2)), "bits");
	SP_EXPECT_STR(normative_dimensions_first_noun("how many words and which octet"),
		      "word_count");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_dimensions);

	return sp_test_report();
}
