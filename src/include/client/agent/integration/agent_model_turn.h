/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One model call of an agent turn: its context, its compaction, its retries.
 */

#ifndef AGENT_INTEGRATION_AGENT_MODEL_TURN_H
#define AGENT_INTEGRATION_AGENT_MODEL_TURN_H

#include <common/sp.h>

#include <client/agent/integration/agent_context.h>

class AgentRuntime;
class ContextSnapshot;
class ModelTurn;

/**
 * @brief Rounds between two compactions.
 *
 * Read once from SPEARKA_COMPACTION_COOLDOWN, 4 when unset.
 *
 * @return The number of rounds.
 * @exception ValueError when the variable is not an integer; test with sp_err().
 */

int64_t agent_model_turn_compaction_cooldown_rounds(void);

#define AGENT_MODEL_TURN_COMPACTION_COOLDOWN_ROUNDS (agent_model_turn_compaction_cooldown_rounds())

/**
 * @brief The context pressure that overrides the cooldown.
 *
 * Read once from SPEARKA_COMPACTION_URGENT, 0.92 when unset.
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
 * @param messages  Messages to read, ConversationMessage *; NULL for none.
 * @return The identifiers of those calls.
 */

Set *agent_model_turn_tool_result_ids(const Vec *messages);

/**
 * @brief What one model call takes besides its required arguments.
 */

struct model_turn_mixin_complete_model_turn_opts {
	/** Messages to send, ConversationMessage *; NULL or empty sends the task's own. */

	const Vec *conversation;

	agent_context_tick_fn on_token;		/**< Called per streamed token, or NULL. */
	void *on_token_ctx;

	/**
	 * The only tools offered this round; NULL or empty offers them all. It
	 * travels with the call because it applies to one round and must not
	 * leak into the next.
	 */

	const Strv *only_tools;

	/** The one call a spent budget still allows: it is not charged. */

	bool grace;

	const char *purpose;			/**< For the training turn; NULL names the role. */
};

/**
 * @brief A rough token count of the tool schemas one request carries.
 *
 * @param tools      Tools offered, ToolDefinition *.
 * @param use_tools  Whether they are sent at all.
 * @return 0 when they are not sent, else a quarter of their characters plus one.
 */

int64_t model_turn_mixin_tool_schema_tokens(const Vec *tools, bool use_tools);

/**
 * @brief Shows text the model wrote before its final answer, and keeps it.
 *
 * Does nothing for an empty text.
 *
 * @param context     Task whose observer is told.
 * @param transcript  Receives the text.
 * @param text        What the model wrote; NULL reads as empty.
 */

void model_turn_mixin_show_intermediate(AgentContext *context,
					Strv *transcript, const char *text);

#endif
