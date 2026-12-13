/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of cooperative cancellation and one-way linked tokens. */

#include <client/runtime/cancellation.h>
#include <common/sp_test.h>

/**
 * @brief Only the first request counts, and a blank reason gets the default.
 */

static void test_source(void)
{
	struct cancellation_source *source = cancellation_source_new();

	SP_EXPECT(cancellation_source_cancel(source, "   ", CANCELLATION_SCOPE_OPERATION));
	SP_EXPECT(!cancellation_source_cancel(source, "again", CANCELLATION_SCOPE_TASK));
	SP_EXPECT_STR(cancellation_token_reason(source->token), "cancellation requested");
	SP_EXPECT_INT(cancellation_token_raise_if_cancelled(source->token), -1);
	SP_EXPECT(sp_err_is(&OperationCancelled));
	SP_EXPECT_STR(sp_err_msg(), "cancellation requested");
	sp_err_clear();
}

/**
 * @brief The parent cancels the child, never the reverse, and its reason wins.
 */

static void test_linked(void)
{
	struct cancellation_source *parent = cancellation_source_new(), *local;
	struct linked_cancellation_token *child;

	cancellation_linked_cancellation(parent->token, &local, &child);
	cancellation_source_cancel(local, "child stop", CANCELLATION_SCOPE_OPERATION);
	SP_EXPECT(linked_cancellation_token_is_cancelled(child));
	SP_EXPECT(!cancellation_token_is_cancelled(parent->token));
	SP_EXPECT_STR(linked_cancellation_token_reason(child), "child stop");

	cancellation_source_cancel(parent, "parent stop", CANCELLATION_SCOPE_TASK);
	SP_EXPECT_STR(linked_cancellation_token_reason(child), "parent stop");
	SP_EXPECT_STR(cancellation_scope_str(linked_cancellation_token_scope(child)), "task");
	SP_EXPECT(!cancellation_token_is_cancelled(cancellation_never_cancelled()));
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
