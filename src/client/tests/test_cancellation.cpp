/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of cooperative cancellation and one-way linked tokens. */

#include <client/runtime/cancellation.h>
#include <common/sp_test.h>

/**
 * @brief Only the first request counts, and a blank reason gets the default.
 */

static void test_source(void)
{
	CancellationSource *source = CancellationSource::create();

	SP_EXPECT(source->cancel("   ", CANCELLATION_SCOPE_OPERATION));
	SP_EXPECT(!source->cancel("again", CANCELLATION_SCOPE_TASK));
	SP_EXPECT_STR(CancellationToken::reason(source->token), "cancellation requested");
	SP_EXPECT_INT(source->token->raise_if_cancelled(), -1);
	SP_EXPECT(sp_err_is(&OperationCancelled));
	SP_EXPECT_STR(sp_err_msg(), "cancellation requested");
	sp_err_clear();
}

/**
 * @brief The parent cancels the child, never the reverse, and its reason wins.
 */

static void test_linked(void)
{
	CancellationSource *parent = CancellationSource::create(), *local;
	LinkedCancellationToken *child;

	cancellation_linked_cancellation(parent->token, &local, &child);
	local->cancel("child stop", CANCELLATION_SCOPE_OPERATION);
	SP_EXPECT(LinkedCancellationToken::is_cancelled(child));
	SP_EXPECT(!CancellationToken::is_cancelled(parent->token));
	SP_EXPECT_STR(LinkedCancellationToken::reason(child), "child stop");

	parent->cancel("parent stop", CANCELLATION_SCOPE_TASK);
	SP_EXPECT_STR(LinkedCancellationToken::reason(child), "parent stop");
	SP_EXPECT_STR(cancellation_scope_str(LinkedCancellationToken::scope(child)), "task");
	SP_EXPECT(!CancellationToken::is_cancelled(cancellation_never_cancelled()));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_source);
	SP_RUN(test_linked);

	return sp_test_report();
}
