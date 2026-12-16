/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the identity generator and the proof page. The expected texts are
 * the reference output for the same inputs.
 */

#include <common/sp_test.h>
#include <common/sp_hash.h>

#include <tools/design/logo/gen_identity.h>
#include <tools/design/logo/proof.h>

/**
 * @brief The wordmark's group, its letter offsets and its width.
 */

static void test_wordmark(void)
{
	double w = 0;
	char *frag = GenIdentity::wordmark("#000", 10.5, 3, 0.5, &w);

	SP_EXPECT(w == 140.0);
	SP_EXPECT(sp_startswith(frag, "  <g transform=\"translate(10.5 3) scale(0.5)\"\n"
				      "     fill=\"none\" stroke=\"#000\" stroke-width=\"11\"\n"));
	SP_EXPECT(sp_contains(frag, "H5.5 M24 42 L41 80\" transform=\"translate(234 0)\"/>\n  </g>"));
	SP_EXPECT(sp_contains(frag, "transform=\"translate(61 0)\""));
	SP_EXPECT(!GenIdentity::letter('Z', &w));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief The document wrapper writes its numbers in the general format.
 */

static void test_svg(void)
{
	SP_EXPECT_STR(GenIdentity::svg(64, 64.5, "B", "lab", "tit"),
		      "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 64 64.5\"\n"
		      "     width=\"64\" height=\"64.5\" role=\"img\" aria-label=\"lab\">\n"
		      "  <title>tit</title>\nB\n</svg>\n");
}

/**
 * @brief The two mark files and the proof page, as the reference writes them.
 */

static void test_marks(void)
{
	SP_EXPECT_STR(sp_md5_hex(GenIdentity::svg(64, 64, GenIdentity::mark_lined(),
						  GEN_IDENTITY_NAME " mark", GEN_IDENTITY_FULL)),
		      "4653b2585aa30accdf94ab6a298d16cf");
	SP_EXPECT_STR(sp_md5_hex(GenIdentity::svg(64, 64, GEN_IDENTITY_MARK,
						  GEN_IDENTITY_NAME " mark", GEN_IDENTITY_FULL)),
		      "01832f2eaf746fe5947ba08fba6a22f2");
	SP_EXPECT_STR(sp_md5_hex(sp_replace(IdentityProof::html(), "{i}", "file:///X")),
		      "7775250497f278d91c25420d92d83220");
}

/**
 * @brief Runs the tests.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_wordmark);
	SP_RUN(test_svg);
	SP_RUN(test_marks);

	return sp_test_report();
}
