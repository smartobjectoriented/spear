/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the breaker that stops a turn repeating a refused operation. */

#include <client/harness/safeguards/refusal_breaker.h>
#include <common/sp_test.h>

/**
 * @brief Checks how a refused call is reduced to its operation.
 */

static void test_signature(void)
{
	struct refusal_breaker_key *key;

	key = RefusalBreaker::signature("terminal",
					spv_dict_of("command", spv_str(" ls  './foo/'   ../x/ "), NULL),
					"  refused: /etc/passwd at 12 and 3\nsecond");
	SP_EXPECT_STR(key->target, "ls foo ../x");
	SP_EXPECT_STR(key->reason, "refused: <path> at # and #");

	key = RefusalBreaker::signature("read_file", spv_dict_of("pattern", spv_str("src/"), NULL),
					NULL);
	SP_EXPECT_STR(key->target, "src");
	SP_EXPECT_STR(key->reason, "");

	key = RefusalBreaker::capability_signature(
		"terminal", "x required capabilities are not allowed: workspace:write, net",
		spv_list_of(2, spv_str("rw"), spv_int(3)));
	SP_EXPECT_STR(key->target, "any command needing workspace:write, net");
	SP_EXPECT_STR(key->reason, "authorization ('rw', 3)");
	SP_EXPECT(!RefusalBreaker::capability_signature("terminal", "denied", NULL));
}

/**
 * @brief Checks that the same operation trips the breaker at its limit.
 */

static void test_trip(void)
{
	RefusalBreaker *b = RefusalBreaker::create(3, 2);

	SP_EXPECT(!b->conclusion() && sp_err_is(&TypeError));
	sp_err_clear();
	SP_EXPECT(!b->observe("terminal", spv_dict_of("command", spv_str("ls /x"),
								      NULL),
					   "denied: /x0 outside", true, NULL));
	SP_EXPECT(!b->observe("terminal", spv_dict_of("command", spv_str("ls /x"),
								      NULL),
					   "anything", false, NULL));
	SP_EXPECT(!b->observe("terminal", spv_dict_of("command", spv_str("ls  /x/"),
								      NULL),
					   "denied: /x1 outside", true, NULL));
	SP_EXPECT(b->observe("terminal", spv_dict_of("command", spv_str("ls  /x/"),
								     NULL),
					  "denied: /x2 outside", true, NULL));
	SP_EXPECT_STR(b->conclusion(),
		      "I stopped: the same terminal operation (ls /x) was refused 3 times, and "
		      "repeating it cannot change that. The refusal was: denied: <path> outside. "
		      "The changes made before this point, if any, are listed above; the remaining "
		      "step needs a different approach or an operator decision.");
}

/**
 * @brief Checks that refusals for one capability are counted together.
 */

static void test_capability(void)
{
	RefusalBreaker *b = RefusalBreaker::create(5, 2);
	sp_val *auth = spv_list_of(2, spv_str("ro"), NULL);

	SP_EXPECT(!b->observe("terminal", spv_dict_of("command", spv_str("make"), NULL),
		"required capabilities are not allowed: workspace:write\nmore", true, auth));
	SP_EXPECT(b->observe("terminal", spv_dict_of("command", spv_str("make test"), NULL),
		"required capabilities are not allowed: workspace:write", true, auth));
	SP_EXPECT_STR(b->conclusion(),
		      "I stopped: 2 commands were refused for the same missing capability "
		      "(workspace:write), and nothing that decides it changed, so no other command "
		      "could get it. The refusal was: required capabilities are not allowed: "
		      "workspace:write. The changes made before this point, if any, are listed "
		      "above; the remaining step needs what the refusal names (a turn that allows "
		      "it, or an operator decision).");

	b = RefusalBreaker::create(0, 0);
	SP_EXPECT_INT(b->limit, 1);
	SP_EXPECT_INT(b->capability_limit, 1);
	SP_EXPECT_INT(RefusalBreaker::get_limit(), 5);
	SP_EXPECT_INT(RefusalBreaker::get_capability_limit(), 2);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_signature);
	SP_RUN(test_trip);
	SP_RUN(test_capability);

	return sp_test_report();
}
