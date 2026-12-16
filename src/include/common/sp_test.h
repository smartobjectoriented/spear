/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks for the test programs: a failure is reported and the run goes on. */

#ifndef SP_TEST_H
#define SP_TEST_H

#include <common/sp.h>

static int sp_test_failures;
static int sp_test_checks;

/**
 * @brief Checks that a condition holds and reports where it does not.
 */

#define SP_EXPECT(cond)                                                             \
	do {                                                                        \
		sp_test_checks++;                                                   \
		if (!(cond)) {                                                      \
			sp_test_failures++;                                         \
			fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
		}                                                                   \
	} while (0)

/**
 * @brief Checks that two strings are equal and reports both when they differ.
 *
 * NULL equals only NULL.
 */

#define SP_EXPECT_STR(got, want)                                                    \
	do {                                                                        \
		const char *sp_got = (const char *)(got), *sp_want = (want);        \
		sp_test_checks++;                                                   \
		if (!sp_streq(sp_got, sp_want)) {                                   \
			sp_test_failures++;                                         \
			fprintf(stderr, "%s:%d: FAILED: %s\n  got:  %s\n  want: %s\n", \
				__FILE__, __LINE__, #got, sp_got ? sp_got : "(null)", \
				sp_want ? sp_want : "(null)");                      \
		}                                                                   \
	} while (0)

/**
 * @brief Checks that two integers are equal and reports both when they differ.
 */

#define SP_EXPECT_INT(got, want)                                                    \
	do {                                                                        \
		long long sp_got = (long long)(got), sp_want = (long long)(want);   \
		sp_test_checks++;                                                   \
		if (sp_got != sp_want) {                                            \
			sp_test_failures++;                                         \
			fprintf(stderr, "%s:%d: FAILED: %s\n  got:  %lld\n  want: %lld\n", \
				__FILE__, __LINE__, #got, sp_got, sp_want);         \
		}                                                                   \
	} while (0)

/**
 * @brief Runs one test function, starting without a pending error.
 */

#define SP_RUN(test)                                                                \
	do {                                                                        \
		sp_err_clear();                                                     \
		test();                                                             \
	} while (0)

/**
 * @brief Prints the number of checks and of failures on stderr.
 *
 * @return The exit status of the test program: 0 when every check passed, 1
 *         otherwise.
 */

static inline int sp_test_report(void)
{
	fprintf(stderr, "%d checks, %d failed\n", sp_test_checks, sp_test_failures);

	return sp_test_failures ? 1 : 0;
}

#endif
