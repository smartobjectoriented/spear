/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the corpus-native expansion of a shorthand into its family of terms. */

#include <common/sp_test.h>
#include <client/standard/standard_query_expansion.h>

/**
 * @brief Gives the vocabulary the checks run against.
 *
 * @return A dict of term to count.
 */

static sp_val *vocabulary(void)
{
	return spv_dict_of("ack", spv_int(1), "ackv", spv_int(1), "ackr", spv_int(1),
			   "ackvx", spv_int(1), "ackabcd", spv_int(1), "acks", spv_int(1),
			   "req", spv_int(1), NULL);
}

/**
 * @brief Checks which words count as shorthand.
 */

static void test_shorthands_in(void)
{
	Set *found = standard_query_expansion_shorthands_in(
		"What are the ACK flags? Ack and AckV, ReqX x.Y-Z");

	SP_EXPECT_STR(sp_join("|", found->sorted()), "ack|ackv|reqx|x.y-z");
	SP_EXPECT_INT(Set::len(standard_query_expansion_shorthands_in(NULL)), 0);
}

/**
 * @brief Checks the family a stem names in a vocabulary.
 */

static void test_family_for(void)
{
	SP_EXPECT_STR(sp_join("|", standard_query_expansion_family_for("ack", vocabulary())),
		      "ackr|acks|ackv|ackvx");
	SP_EXPECT_INT(standard_query_expansion_family_for("ac", vocabulary())->len, 0);
}

/**
 * @brief Checks that expansion adds whole families and only after the query.
 */

static void test_expand(void)
{
	sp_val *provenance = NULL;
	Strv *terms = Strv::of("the", "ack", "flags", NULL);
	Strv *out;

	out = standard_query_expansion_expand(terms, vocabulary(),
					      spv_dict_of("ack", spv_int(1), "the", spv_int(50),
							  NULL),
					      100, "the ACK flags", &provenance);
	SP_EXPECT_STR(sp_join("|", out), "the|ack|flags|ackr|acks|ackv|ackvx");
	SP_EXPECT_STR(sp_json_dumps(provenance), "{\"ack\": [\"ackr\", \"acks\", \"ackv\", \"ackvx\"]}");

	/* A stem a tenth of the corpus carries is ordinary language here. */

	out = standard_query_expansion_expand(Strv::of("the", "ack", NULL), vocabulary(),
					      spv_dict_of("ack", spv_int(10), NULL), 100,
					      "the ACK flags", &provenance);
	SP_EXPECT_STR(sp_join("|", out), "the|ack");
	SP_EXPECT_STR(sp_json_dumps(provenance), "{}");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_shorthands_in);
	SP_RUN(test_family_for);
	SP_RUN(test_expand);

	return sp_test_report();
}
