/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One model call of an agent turn: its context, its compaction, its retries.
 */

#ifndef AGENT_INTEGRATION_AGENT_MODEL_TURN_H
#define AGENT_INTEGRATION_AGENT_MODEL_TURN_H

#include <common/sp.h>

#include <client/agent/integration/agent_context.h>

struct agent_runtime;
struct context_snapshot;
struct model_turn;

/**
 * @brief Rounds between two compactions.
 *
 * Read once from SPEAR_COMPACTION_COOLDOWN, 4 when unset.
 *
 * @return The number of rounds.
 * @exception ValueError when the variable is not an integer; test with sp_err().
 */

int64_t agent_model_turn_compaction_cooldown_rounds(void);

#define AGENT_MODEL_TURN_COMPACTION_COOLDOWN_ROUNDS (agent_model_turn_compaction_cooldown_rounds())

/**
 * @brief The context pressure that overrides the cooldown.
 *
 * Read once from SPEAR_COMPACTION_URGENT, 0.92 when unset.
 *
 * @return The fraction of the window in use past which compaction cannot wait.
 * @exception ValueError when the variable is not a number; test with sp_err().
 */

double agent_model_turn_compaction_urgent(void);

#define AGENT_MODEL_TURN_COMPACTION_URGENT (agent_model_turn_compaction_urgent())

/**
 * @brief The tool calls whose results these messages carry.
 *
 * A result with no content does not count.
 *
 * @param messages  Messages to read, struct conversation_message *; NULL for none.
 * @return The identifiers of those calls.
 */

struct sp_set *agent_model_turn_tool_result_ids(const struct sp_vec *messages);

/**
 * @brief What one model call takes besides its required arguments.
 */

struct model_turn_mixin_complete_model_turn_opts {
	/** Messages to send, struct conversation_message *; NULL or empty sends the task's own. */

	const struct sp_vec *conversation;

	agent_context_tick_fn on_token;		/**< Called per streamed token, or NULL. */
	void *on_token_ctx;

	/**
	 * The only tools offered this round; NULL or empty offers them all. It
	 * travels with the call because it applies to one round and must not
	 * leak into the next.
	 */

	const struct sp_strv *only_tools;

	/** The one call a spent budget still allows: it is not charged. */

	bool grace;

	const char *purpose;			/**< For the training turn; NULL names the role. */
};

/**
 * @brief One model call, repeated as long as the retry policy allows.
 *
 * A cancellation and a spent budget are never retried. A failed attempt is
 * refunded to the budget, since it gave the turn nothing to build on.
 *
 * @param self       Runtime the call runs on.
 * @param context    Task the call belongs to.
 * @param use_tools  Whether the tools are offered.
 * @param opts       Optional parts; NULL for the defaults.
 * @return The model's turn; NULL with a pending error on failure.
 * @exception OperationCancelled when the task was cancelled.
 * @exception BudgetExceeded when a budget is spent.
 */

struct model_turn *model_turn_mixin_complete_with_retry(
	struct agent_runtime *self, struct agent_context *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts);

/**
 * @brief One model call: composed, charged, traced and recorded.
 *
 * Input tokens are charged from the composed snapshot. A backend that
 * reports an error in the turn instead of failing is still recorded as a
 * failed action, and the turn is returned.
 *
 * @param self       Runtime the call runs on.
 * @param context    Task the call belongs to.
 * @param use_tools  Whether the tools are offered.
 * @param opts       Optional parts; NULL for the defaults.
 * @return The model's turn; NULL with a pending error on failure.
 * @exception BudgetExceeded when a budget is spent.
 */

struct model_turn *model_turn_mixin_complete_model_turn(
	struct agent_runtime *self, struct agent_context *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts);

/**
 * @brief Composes what one model request carries, compacting when it must.
 *
 * The working-state projection is regenerated and replaces the stale one in
 * the context items. Records in the context which tool results the request
 * left out.
 *
 * @param self          Runtime the call runs on.
 * @param context       Task the request belongs to.
 * @param conversation  Messages to compose from, struct conversation_message *.
 * @param use_tools     Whether the tool schemas count against the input.
 * @param snapshot      Receives the engine's snapshot.
 * @param system        Receives the system prompt.
 * @param selected      Receives the messages kept, struct conversation_message *.
 * @return 0, or -1 with a pending error.
 */

int model_turn_mixin_compose_context(struct agent_runtime *self, struct agent_context *context,
				     const struct sp_vec *conversation, bool use_tools,
				     struct context_snapshot **snapshot, const char **system,
				     struct sp_vec **selected);

/**
 * @brief A rough token count of the tool schemas one request carries.
 *
 * @param tools      Tools offered, struct tool_definition *.
 * @param use_tools  Whether they are sent at all.
 * @return 0 when they are not sent, else a quarter of their characters plus one.
 */

int64_t model_turn_mixin_tool_schema_tokens(const struct sp_vec *tools, bool use_tools);

/**
 * @brief Shows text the model wrote before its final answer, and keeps it.
 *
 * Does nothing for an empty text.
 *
 * @param context     Task whose observer is told.
 * @param transcript  Receives the text.
 * @param text        What the model wrote; NULL reads as empty.
 */

void model_turn_mixin_show_intermediate(struct agent_context *context,
					struct sp_strv *transcript, const char *text);

#endif
