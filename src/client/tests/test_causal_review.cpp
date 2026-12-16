/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Checks masked statuses and the comparisons of repeated command results. */

#include <common/sp_test.h>

#include <client/agent/host.h>
#include <client/learning/causal_review.h>

/**
 * @brief Builds a completed terminal record.
 *
 * @param command  Shell command.
 * @param code     Exit code.
 * @return The record, executed, with a command key and an environment key.
 */

static ToolRecord *terminal(const char *command, int64_t code)
{
	ToolRecord *item = ToolRecord::create("c1", "terminal", spv_dict(), "{}", true);

	item->command = command;
	item->exit_code = spv_int(code);
	item->metadata = spv_dict_of("causal_executed", spv_bool(true), "causal_command_key",
				     spv_str("k"), "causal_env_key", spv_str("e1"), NULL);

	return item;
}

/**
 * @brief Checks the recognition of zero statuses that prove nothing.
 */

static void test_possibly_masked(void)
{
	ToolRecord *item = terminal("make", 0);

	SP_EXPECT(CausalReview::possibly_masked(terminal("make test; echo done", 0)));
	SP_EXPECT(CausalReview::possibly_masked(terminal("make || true", 0)));
	SP_EXPECT(!CausalReview::possibly_masked(terminal("make && echo ok", 0)));
	SP_EXPECT(!CausalReview::possibly_masked(terminal("ls 'a;b'", 0)));
	SP_EXPECT(!CausalReview::possibly_masked(terminal("echo 'unterminated", 0)));
	SP_EXPECT(!CausalReview::possibly_masked(terminal("make; echo x", 1)));
	item->result = "{\"hint\": \"exit_code 0 here, beware\"}";
	SP_EXPECT(CausalReview::possibly_masked(item));
	SP_EXPECT(!sp_err());
}

/**
 * @brief Checks first, repeated and transition comparisons and their limits.
 */

static void test_observe(void)
{
	CausalReview *review = CausalReview::create(NULL);
	Comparison *c;
	ToolRecord *refused;

	c = review->observe(terminal("make", 2), 1, 1);
	SP_EXPECT_STR(c->kind, "initial_failure");
	SP_EXPECT_STR(c->environment(), "unknown");
	c = review->observe(terminal("make", 2), 1, 1);
	SP_EXPECT_STR(c->kind, "repeated_failure");
	SP_EXPECT_STR(
		sp_json_dumps(c->metadata()),
		"{\"comparison\": \"repeated_failure\", \"call_id\": \"c1\", \"exit_code\": 2, "
		"\"generation_before\": 1, \"generation_after\": 1, \"previous_call_id\": "
		"\"c1\", \"previous_exit_code\": 2, \"previous_generation_before\": 1, "
		"\"previous_generation_after\": 1, \"environment\": \"same_snapshot\"}");
	SP_EXPECT(review->observe(terminal("make", 2), 1, 1) == NULL);
	c = review->observe(terminal("make", 0), 1, 2);
	SP_EXPECT_STR(c->kind, "transition");
	c = review->observe(terminal("make", 1), 2, 2);
	SP_EXPECT_STR(
		c->diagnostic(),
		"Causal review: the same command, requested starting directory and timeout "
		"produced exit 0 then 1 (observed generations 1→2, 2→2; carried shell "
		"environment: same_snapshot). This is an observed exit-status transition, not "
		"proof of a cause or of verification. Identify the intended intervention and "
		"check actual outputs against the predicted result. Unobserved changes, build "
		"caches, dependencies and external state may confound the comparison. Use a "
		"control or a safe independent check if needed; do not undo unrelated work.");

	refused = terminal("make", 0);
	refused->refused = true;
	c = review->observe(refused, 0, 0);
	SP_EXPECT_STR(c->kind, "not_executed");
	SP_EXPECT(c->current->exit_code == NULL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_possibly_masked);
	SP_RUN(test_observe);

	return sp_test_report();
}
