/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the per-turn decision whether a question engages the bound standard. */

#include <common/sp_test.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_scope.h>

/**
 * @brief Gives the binding the checks run against.
 *
 * @return A binding naming EXAMPLE-STD-1.0, revision 2024.
 */

static StandardBinding *binding(void)
{
	StandardBinding *b = StandardBinding::create();

	b->standard_id = "EXAMPLE-STD-1.0";
	b->revision = "2024";

	return b;
}

/**
 * @brief Checks the names derived from a binding.
 */

static void test_identity_terms(void)
{
	Strv *terms = standard_scope_identity_terms("EXAMPLE-STD-1.0",
									     "2024")->sorted();

	SP_EXPECT_STR(sp_join("|", terms),
		      "1.0|2024|example|example std|example-std|example-std-1.0|std 1.0|std-1.0");
}

/**
 * @brief Checks questions that do and do not engage the standard.
 */

static void test_engages(void)
{
	StandardBinding *b = binding();

	SP_EXPECT(!standard_scope_engages(b, "how do I download the pdf", false, NULL));
	SP_EXPECT(!standard_scope_engages(b, "inject it in our RAG as a standard", false, NULL));
	SP_EXPECT(standard_scope_engages(
		b, "Explain how the different XYZ work and how it should be parsed", false, NULL));
	SP_EXPECT(standard_scope_engages(b, "what does the specification require for the ack?",
					 false, NULL));
	SP_EXPECT(standard_scope_engages(b, "check bfd-0123456789abcdef", false, NULL));
	SP_EXPECT(standard_scope_engages(b, "is example-std-1.0 relevant", false, NULL));
	SP_EXPECT(!standard_scope_engages(b, "see 149.25 now", false, NULL));
	SP_EXPECT(standard_scope_engages(b, "the packet layout", false, NULL));
	SP_EXPECT(!standard_scope_engages(b, "a selector outside 0..vector_nr-1, including very "
					  "large u32 values, explain how it works", false, NULL));
	SP_EXPECT(!standard_scope_engages(b, "   ", false, NULL));
	SP_EXPECT(!standard_scope_engages(NULL, "the packet layout", false, NULL));
	SP_EXPECT(standard_scope_engages(b, "carry out the task", false,
					 "the file says EXAMPLE-STD-1.0 2024"));
	SP_EXPECT(standard_scope_engages(b, "/quit", true, NULL));
}

/**
 * @brief Checks the shape of a question about what the document settles.
 */

static void test_asks_what_the_document_settles(void)
{
	SP_EXPECT(standard_scope_asks_what_the_document_settles(
		"Explain how the different XYZ work and how it should be parsed"));
	SP_EXPECT(standard_scope_asks_what_the_document_settles(
		"what does the specification require for the ack?"));
	SP_EXPECT(!standard_scope_asks_what_the_document_settles("the packet layout"));
	SP_EXPECT(!standard_scope_asks_what_the_document_settles(NULL));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_identity_terms);
	SP_RUN(test_engages);
	SP_RUN(test_asks_what_the_document_settles);

	return sp_test_report();
}
