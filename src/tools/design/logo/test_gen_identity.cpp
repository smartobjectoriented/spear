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

	SP_EXPECT(w == 200.0);
	SP_EXPECT(sp_startswith(frag, "  <g transform=\"translate(10.5 3) scale(0.5)\"\n"
				      "     fill=\"none\" stroke=\"#000\" stroke-width=\"11\"\n"));
	SP_EXPECT(sp_contains(frag, "M13 56 H35\" transform=\"translate(352 0)\"/>\n  </g>"));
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
		      "b0e8a264d416e308716b23236228bbe9");
	SP_EXPECT_STR(sp_md5_hex(GenIdentity::svg(64, 64, GEN_IDENTITY_MARK,
						  GEN_IDENTITY_NAME " mark", GEN_IDENTITY_FULL)),
		      "d75394e93e883a10e74f57ca72e8e7b3");
	SP_EXPECT_STR(sp_md5_hex(sp_replace(IdentityProof::html(), "{i}", "file:///X")),
		      "364794a1841ff3d461589d7f505099f5");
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
