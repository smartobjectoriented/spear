/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the ansi_strip module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/ansi_strip.h>
#include <common/sp_test.h>

/**
 * @brief Removal of escape sequences.
 */

static void test_ansi_strip(void)
{
	SP_EXPECT_STR(ansi_strip_strip_ansi("plain"), "plain");
	SP_EXPECT_STR(ansi_strip_strip_ansi("\033[31mred\033[0m"), "red");
	SP_EXPECT_STR(ansi_strip_strip_ansi("\033]0;title\007after"), "after");
	SP_EXPECT_STR(ansi_strip_strip_ansi("a\033Pdcs\033\\b"), "ab");
	SP_EXPECT_STR(ansi_strip_strip_ansi("x\302\2331mY\302\205z"), "xYz");
	SP_EXPECT_STR(ansi_strip_strip_ansi("\033(Bq"), "q");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_ansi_strip);

	return sp_test_report();
}
