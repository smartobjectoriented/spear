/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the breaker that stops a turn repeating a successful call. */

#include <client/harness/safeguards/repeat_breaker.h>
#include <common/sp_test.h>

/**
 * @brief Checks that identical successful calls trip the breaker.
 */

static void test_trip(void)
{
	RepeatBreaker *b = RepeatBreaker::create(3);
	sp_val *args = spv_dict_of("path", spv_str("a"), "content", spv_str("\xC3\xA9"), NULL);

	SP_EXPECT(!b->conclusion() && sp_err_is(&TypeError));
	sp_err_clear();
	SP_EXPECT(!b->observe("write_file", args, "ok", true, false));
	SP_EXPECT(!b->observe("write_file", args, "ok", true, false));
	SP_EXPECT(b->observe("write_file", args, "ok", true, false));
	SP_EXPECT_STR(b->conclusion(),
		      "I stopped: the same write_file call ({\"content\": \"\\u00e9\", \"path\": "
		      "\"a\"}) succeeded 3 times in a row with an identical result, so repeating "
		      "it changed nothing. This is a safety stop, not a claim that the task is "
		      "done; the changes made before this point, if any, are listed above.");
}

/**
 * @brief Checks what resets the count.
 */

static void test_reset(void)
{
	RepeatBreaker *b = RepeatBreaker::create(1);
	sp_val *none = spv_dict();

	SP_EXPECT_INT(b->limit, 2);
	SP_EXPECT(!b->observe("write_file", none, "ok", true, false));
	SP_EXPECT(!b->observe("read_file", none, "ok", true, false));
	SP_EXPECT_INT(b->count, 0);
	SP_EXPECT(!b->observe("write_file", none, "ok", true, false));
	SP_EXPECT(!b->observe("write_file", none, "ok2", true, false));
	SP_EXPECT(!b->observe("write_file", none, "ok2", false, false));
	SP_EXPECT(!b->observe("write_file", none, "ok2", true, false));
	SP_EXPECT(b->observe("write_file", none, "ok2", true, false));
	SP_EXPECT_INT(RepeatBreaker::get_limit(), 4);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_trip);
	SP_RUN(test_reset);

	return sp_test_report();
}
