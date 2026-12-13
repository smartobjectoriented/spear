/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Reusable provider-neutral execution core for one SPEAR agent task.
 *
 * The runtime owns model/tool iteration and task-scoped context state. It
 * knows nothing about terminal rendering, project selection, persistence or
 * concrete tool dispatch: the dispatcher is injected through the context's
 * tool executor.
 *
 * Only the legacy loop lives here. The rest of the runtime's lifecycle is in
 * agent_core_turn, agent_model_turn, completion/agent_finalization and
 * evidence/agent_recording, whose functions take the same runtime.
 */

#ifndef AGENT_INTEGRATION_AGENT_RUNTIME_H
#define AGENT_INTEGRATION_AGENT_RUNTIME_H

#include <common/sp.h>

class AgentContext;
class AgentResult;
class AgentRuntime;

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_ORDER_REDIRECT_LIMIT (AgentRuntime::order_redirect_limit())

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_BUILD_REPROMPT_LIMIT (AgentRuntime::build_reprompt_limit())

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_WRITE_REDIRECT_LIMIT (AgentRuntime::write_redirect_limit())

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_WRITE_REDIRECT_SPACING (AgentRuntime::write_redirect_spacing())

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_CLAUSE_REDIRECT_LIMIT (AgentRuntime::clause_redirect_limit())

/** @brief The same value, under the name of the constant. */

#define AGENT_RUNTIME_READ_REDIRECT_LIMIT (AgentRuntime::read_redirect_limit())

/** @brief The message that sends a turn stalled on searches to the files they name. */

#define AGENT_RUNTIME_READ_DEMAND \
	"The searches keep returning the same pages, and no file has been " \
	"opened this turn. Stop searching. Open the files those results " \
	"point to -- the configuration, the source, the paths they name -- " \
	"with read_file or cat/sed -n/grep -n, and answer from what the " \
	"files say, citing path:line. Do not call search_corpus or " \
	"standard.* again this turn."

/**
 * @brief Reusable execution lifecycle.
 *
 * Instances contain no task state: everything a task owns travels in its
 * AgentContext, so one runtime serves any number of tasks.
 */

class AgentRuntime {
public:
	char unused; /**< Never read. */

	/**
	 * @brief How many times a turn may be sent back to an unfinished work order.
	 *
	 * Read once from SPEAR_ORDER_REDIRECTS, 4 when unset. Bounded because a
	 * redirect costs a round; more than one because a multi-section order is
	 * never finished by a single extra one.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t order_redirect_limit();

	/**
	 * @brief How many times a turn may be sent back to a build it broke.
	 *
	 * Read once from SPEAR_BUILD_RETRIES, 3 when unset. A build failure is
	 * concrete and usually one edit away, but a model that cannot fix it in a
	 * few rounds will not fix it in many.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t build_reprompt_limit();

	/**
	 * @brief How many times a turn may be sent back to a change it has not made.
	 *
	 * Read once from SPEAR_WRITE_REDIRECTS, 3 when unset.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t write_redirect_limit();

	/**
	 * @brief Rounds a turn gets to itself between two write redirects.
	 *
	 * Read once from SPEAR_WRITE_REDIRECT_SPACING, 6 when unset. Asking again
	 * is only useful after the turn has had room to act on the last ask.
	 *
	 * @return The spacing. A value that is not an integer is fatal.
	 */

	static int64_t write_redirect_spacing();

	/**
	 * @brief How many times a turn may be sent back to clauses its diff ignores.
	 *
	 * The clauses are those its own session established. Read once from
	 * SPEAR_CLAUSE_REDIRECTS, 3 when unset.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t clause_redirect_limit();

	/**
	 * @brief How many times a turn that stalls having only searched is sent to the files.
	 *
	 * Read once from SPEAR_READ_REDIRECTS, 1 when unset.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t read_redirect_limit();

	/**
	 * @brief Tells whether every call this turn was a search and none opened a file.
	 *
	 * @param tool_log  Tool log of the turn, one entry per call, each starting
	 *                  with the tool's name.
	 * @return false for an empty log, or when bash, terminal, read_file or
	 *         search_files was called.
	 */

	static bool retrieval_only(const Strv *tool_log);

	/**
	 * @brief Creates a runtime.
	 *
	 * @return The runtime.
	 */

	static AgentRuntime *create();

	/**
	 * @brief Runs one task to its terminal state.
	 *
	 * A context whose execution core is "coding" is handed to the agent core.
	 * Any other runs the legacy loop: model rounds and tool calls until the
	 * model answers, refuses, stalls or exhausts a budget, with the bounded
	 * redirects that send an unfinished turn back to its work.
	 *
	 * A budget overrun, a cancellation, an interrupt and any failure of the
	 * model, of a tool or of the loop itself end the task and are reported in
	 * the result, not raised.
	 *
	 * @param self              Runtime.
	 * @param context           Task to run; its conversation, working state,
	 *                          tool log and trajectory are updated in place.
	 * @param defer_completion  Leave the task and its checkpoint open for the
	 *                          caller to review, repair or roll back, instead of
	 *                          completing them here.
	 * @return The task's result; NULL with a pending error only when recording
	 *         the outcome itself fails.
	 */

	static AgentResult *run(AgentRuntime *self, AgentContext *context,
					bool defer_completion);
};

#endif
