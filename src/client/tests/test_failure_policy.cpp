/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of failure classification and the bounded retry policy. */

#include <client/runtime/failure_policy.h>
#include <common/sp_test.h>

/**
 * @brief The default policy reprompts invalid turns twice and retries nothing else.
 */

static void test_decide(void)
{
	RetryPolicy *p = RetryPolicy::create(NULL);
	RetryDecision *d;

	d = p->decide(Failure::create(FAILURE_KIND_INVALID_MODEL_TURN, "s", NULL, NULL), 0);
	SP_EXPECT_STR(retry_action_str(d->action), "reprompt");
	SP_EXPECT_INT(d->attempt, 1);
	SP_EXPECT_STR(d->reason, "invalid_model_turn");
	SP_EXPECT(d->should_retry());

	d = p->decide(Failure::create(FAILURE_KIND_INVALID_MODEL_TURN, "s", NULL, NULL), 2);
	SP_EXPECT_STR(retry_action_str(d->action), "do_not_retry");
	SP_EXPECT_STR(d->reason, "retry limit reached");

	d = p->decide(Failure::create(FAILURE_KIND_STALLED, "s", NULL, NULL), 0);
	SP_EXPECT_STR(retry_action_str(d->action), "terminate");
	SP_EXPECT_STR(d->reason, "not retryable");

	d = p->decide(Failure::create(FAILURE_KIND_INVALID_MODEL_TURN, "s", NULL,
					       spv_bool(false)), 0);
	SP_EXPECT_STR(retry_action_str(d->action), "do_not_retry");
	SP_EXPECT_INT(d->maximum_attempts, 0);
}

/**
 * @brief Tool failures are classified from the status, category and exit code.
 */

static void test_classify(void)
{
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure("denied", NULL, NULL)),
		      "permission_denied");
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure(
				  "ok", "Permission error", NULL)), "permission_denied");
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure("x", "read_timeout",
									    NULL)), "timeout");
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure("x", NULL, spv_int(2))),
		      "command_failed");
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure("x", "", spv_int(0))),
		      "tool_error");
	SP_EXPECT_STR(Failure::kind_str(Failure::policy_classify_tool_failure("invalid_arguments",
									    NULL, NULL)),
		      "invalid_tool_arguments");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_decide);
	SP_RUN(test_classify);

	return sp_test_report();
}
