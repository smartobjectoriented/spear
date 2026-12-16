/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the lexical half of the corpus search: the identifiers a query
 * names, the score of a lexical hit and the rank fusion. The expected values
 * are the reference output for the same inputs.
 */

#include <client/cli/corpus_search.h>
#include <common/sp_test.h>

/**
 * @brief Gives the identifier terms of a query, joined by "|".
 *
 * @param query  The question.
 * @return The terms.
 */

static const char *terms(const char *query)
{
	return sp_join("|", corpus_search_ident_terms(query, CORPUS_SEARCH_LEX_MAX_TERMS));
}

/**
 * @brief The tokens kept for an exact search, longest first, at most four.
 */

static void test_ident_terms(void)
{
	SP_EXPECT_STR(terms("ou est defini __sys_empty"), "__sys_empty");
	SP_EXPECT_STR(terms("IB_DIR et IB_BUILDROOT_DL_DIR"), "IB_BUILDROOT_DL_DIR|IB_DIR");
	SP_EXPECT_STR(terms("modify ls.c so it handles wildcards"), "ls.c");
	SP_EXPECT_STR(terms("Comment Dans Montre"), "");
	SP_EXPECT_STR(terms("a.b et X_Y"), "");
	SP_EXPECT_STR(terms("parseHTTPHeader foo_bar_baz_qux CONFIG_X main.c abcd.efgh.ijk"),
		      "parseHTTPHeader|foo_bar_baz_qux|abcd.efgh.ijk|CONFIG_X");
	SP_EXPECT_STR(terms("ABCD abc_d XYZW"), "abc_d|ABCD|XYZW");
}

/**
 * @brief The path outweighs the body, and a definition outweighs a use.
 */

static void test_definition_score(void)
{
	SP_EXPECT_INT(corpus_search_definition_score(
			      "# File: k.c\n\nstatic long __sys_empty(int a)\n{\n  x = __sys_empty(a);\n}",
			      spv_dict_of("filepath", spv_str("kernel/k.c"), NULL), "__sys_empty"),
		      5);
	SP_EXPECT_INT(corpus_search_definition_score(
			      "# File: ls.c\n\n#define ls.c 1\nls.c here",
			      spv_dict_of("filepath", spv_str("usr/ls.c"), NULL), "ls.c"),
		      108);
	SP_EXPECT_INT(corpus_search_definition_score(
			      "hdr\n\nbody thing.c; thing.c(",
			      spv_dict_of("filepath", spv_str("zzz/thing.cc"), NULL), "thing.c"),
		      55);
}

/**
 * @brief Reciprocal Rank Fusion, ties in first-seen order.
 */

static void test_rrf(void)
{
	Vec *lists = Vec::create();

	lists->push(Strv::of("a", "b", "c", NULL));
	lists->push(Strv::of("d", "b", "e", NULL));
	SP_EXPECT_STR(sp_join(",", corpus_search_rrf(lists, 60)), "b,a,d,c,e");

	lists = Vec::create();
	lists->push(Strv::of("x", "y", NULL));
	lists->push(Strv::of("y", "x", NULL));
	SP_EXPECT_STR(sp_join(",", corpus_search_rrf(lists, 60)), "x,y");

	SP_EXPECT_STR(sp_join(",", corpus_search_rrf(Vec::create(), 60)), "");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_ident_terms);
	SP_RUN(test_definition_score);
	SP_RUN(test_rrf);

	return sp_test_report();
}
