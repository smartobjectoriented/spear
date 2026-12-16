/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the exit_codes module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/exit_codes.h>
#include <common/sp_test.h>

/**
 * @brief Notes on signal deaths and informative exit codes.
 */

static void test_exit_codes(void)
{
	SP_EXPECT_STR(exit_codes_interpret_exit_code("grep foo x", 1),
		      "No matches found (not an error)");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("cat a | grep -q b", 1),
		      "No matches found (not an error)");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("FOO=1 /usr/bin/diff a b", 1),
		      "Files differ (expected, not an error)");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("curl http://x", 28), "Operation timed out");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("ls", 1), NULL);
	SP_EXPECT_STR(exit_codes_interpret_exit_code("sleep 9", -9),
		      "Command terminated by signal 9: SIGKILL \342\200\224 often the kernel OO"
		      "M killer on memory exhaustion, or an explicit kill -9");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x", -2), NULL);
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x", 137),
		      "Exit code 137 usually means the command was terminated by signal 9: SIGK"
		      "ILL \342\200\224 often the kernel OOM killer on memory exhaustion, or an"
		      " explicit kill -9");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x", -10),
		      "Command terminated by SIGUSR1 (signal 10)");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x", 0), NULL);
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x && [ -f y ]", 1),
		      "Condition evaluated to false (expected, not an error)");
	SP_EXPECT_STR(exit_codes_interpret_exit_code("x", 130), NULL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_exit_codes);

	return sp_test_report();
}
