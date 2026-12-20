/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Reusable provider-neutral execution core for one SPEARKA agent task.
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
#include <client/state/tracing.h>

class AgentContext;
class AgentResult;
class AgentRuntime;
class ContextSnapshot;
class Injection;
class ModelTurn;
class StandardAnswerPolicy;
struct model_turn_mixin_complete_model_turn_opts;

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
	 * Read once from SPEARKA_ORDER_REDIRECTS, 4 when unset. Bounded because a
	 * redirect costs a round; more than one because a multi-section order is
	 * never finished by a single extra one.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t order_redirect_limit();

	/**
	 * @brief How many times a turn may be sent back to a build it broke.
	 *
	 * Read once from SPEARKA_BUILD_RETRIES, 3 when unset. A build failure is
	 * concrete and usually one edit away, but a model that cannot fix it in a
	 * few rounds will not fix it in many.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t build_reprompt_limit();

	/**
	 * @brief How many times a turn may be sent back to a change it has not made.
	 *
	 * Read once from SPEARKA_WRITE_REDIRECTS, 3 when unset.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t write_redirect_limit();

	/**
	 * @brief Rounds a turn gets to itself between two write redirects.
	 *
	 * Read once from SPEARKA_WRITE_REDIRECT_SPACING, 6 when unset. Asking again
	 * is only useful after the turn has had room to act on the last ask.
	 *
	 * @return The spacing. A value that is not an integer is fatal.
	 */

	static int64_t write_redirect_spacing();

	/**
	 * @brief How many times a turn may be sent back to clauses its diff ignores.
	 *
	 * The clauses are those its own session established. Read once from
	 * SPEARKA_CLAUSE_REDIRECTS, 3 when unset.
	 *
	 * @return The limit. A value that is not an integer is fatal.
	 */

	static int64_t clause_redirect_limit();

	/**
	 * @brief How many times a turn that stalls having only searched is sent to the files.
	 *
	 * Read once from SPEARKA_READ_REDIRECTS, 1 when unset.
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
	 * @param context           Task to run; its conversation, working state,
	 *                          tool log and trajectory are updated in place.
	 * @param defer_completion  Leave the task and its checkpoint open for the
	 *                          caller to review, repair or roll back, instead of
	 *                          completing them here.
	 * @return The task's result; NULL with a pending error only when recording
	 *         the outcome itself fails.
	 */

	AgentResult *run(AgentContext *context,
					bool defer_completion);

	/**
	 * @brief Runs one implementation turn through the agent core.
	 *
	 * Starts the task, runs the core against the context's host, records every
	 * call, judges the final source epoch against the project's own validation,
	 * grants at most one repair pass, and qualifies the answer with the verdict.
	 * An interruption ends the turn as interrupted instead of propagating.
	 *
	 * @param context           Task to run; its coding_host must be set.
	 * @param defer_completion  Leave the completion of the task to the caller.
	 * @return The turn's result; NULL with a pending error on failure.
	 */

	AgentResult *run_core(AgentContext *context, bool defer_completion);

	/**
	 * @brief One model call, repeated as long as the retry policy allows.
	 *
	 * A cancellation and a spent budget are never retried. A failed attempt is
	 * refunded to the budget, since it gave the turn nothing to build on.
	 *
	 * @param context    Task the call belongs to.
	 * @param use_tools  Whether the tools are offered.
	 * @param opts       Optional parts; NULL for the defaults.
	 * @return The model's turn; NULL with a pending error on failure.
	 * @exception OperationCancelled when the task was cancelled.
	 * @exception BudgetExceeded when a budget is spent.
	 */

	ModelTurn *complete_with_retry(AgentContext *context, bool use_tools,
				       const struct model_turn_mixin_complete_model_turn_opts *opts);

	/**
	 * @brief One model call: composed, charged, traced and recorded.
	 *
	 * Input tokens are charged from the composed snapshot. A backend that
	 * reports an error in the turn instead of failing is still recorded as a
	 * failed action, and the turn is returned.
	 *
	 * @param context    Task the call belongs to.
	 * @param use_tools  Whether the tools are offered.
	 * @param opts       Optional parts; NULL for the defaults.
	 * @return The model's turn; NULL with a pending error on failure.
	 * @exception BudgetExceeded when a budget is spent.
	 */

	ModelTurn *complete_model_turn(AgentContext *context, bool use_tools,
				       const struct model_turn_mixin_complete_model_turn_opts *opts);

	/**
	 * @brief Composes what one model request carries, compacting when it must.
	 *
	 * The working-state projection is regenerated and replaces the stale one in
	 * the context items. Records in the context which tool results the request
	 * left out.
	 *
	 * @param context       Task the request belongs to.
	 * @param conversation  Messages to compose from, ConversationMessage *.
	 * @param use_tools     Whether the tool schemas count against the input.
	 * @param snapshot      Receives the engine's snapshot.
	 * @param system        Receives the system prompt.
	 * @param selected      Receives the messages kept, ConversationMessage *.
	 * @return 0, or -1 with a pending error.
	 */

	int compose_context(AgentContext *context, const Vec *conversation, bool use_tools,
			    ContextSnapshot **snapshot, const char **system, Vec **selected);

	/**
	 * @brief Completes a task: settles its verification, checkpoint and counters.
	 *
	 * Completion is deferred, with the task and its checkpoint left open, when a
	 * declared contract prevents it or when a required review has not accepted a
	 * verified generation. A checkpoint is only finalized behind a verified
	 * completion, and a mutation whose effect was never verified makes the
	 * generation a failure whatever its checks said.
	 *
	 * @param context  Task to complete.
	 * @param result   Result built for the task; refreshed from the working state.
	 * @return `result`; NULL with a pending error on failure.
	 * @exception ValueError when the result belongs to another task.
	 */

	AgentResult *complete_task(AgentContext *context, AgentResult *result);

	/**
	 * @brief Runs one policy-issued evidence call and hands the result back.
	 *
	 * Appended to the conversation the way any tool result is, so the model
	 * resumes from a turn that looks exactly like one it made itself. The model
	 * is not told this happened; the user is, through the observer.
	 *
	 * @param context   The turn.
	 * @param policy    The standard answer policy that issued the call.
	 * @param injected  The call to make.
	 * @param cache     The turn's execution cache.
	 * @param tool_log  The turn's tool log, which numbers the call.
	 * @return true when the call ran and its result was appended; false when the
	 *         tool executor failed, which is reported to the observer and not
	 *         left pending. Test sp_err() for a failure of the policy or the trace.
	 */

	bool inject_evidence_call(AgentContext *context, StandardAnswerPolicy *policy,
				  const Injection *injected, sp_val *cache, const Strv *tool_log);

	/**
	 * @brief Emits a normative trace event, on a standard-bound turn only.
	 *
	 * @param context     The turn.
	 * @param event_type  The event to emit, with the status "detected".
	 * @param metadata    The event's metadata, a dict.
	 */

	void normative_event(AgentContext *context, enum event_type event_type,
			     const sp_val *metadata);

	/**
	 * @brief Closes the tool window, and says so when it closes.
	 *
	 * Does nothing when the window is already closed. Leaves a pending error
	 * when the announcement could not be added to the conversation.
	 *
	 * @param context   The turn.
	 * @param reason    Why the window closes.
	 * @param announce  Whether the model is told that no further tool is available.
	 */

	void enter_finalizing(AgentContext *context, const char *reason, bool announce);

	/**
	 * @brief Returns the turn's answer once the window is closed.
	 *
	 * A turn that wrote a tool call instead of answering is asked once more, with
	 * no tool offered. A second tool call marks the window as failed.
	 *
	 * @param context  The turn.
	 * @param turn     The model's reply to the closed window; may be NULL.
	 * @return turn itself, the retried turn, or NULL when no answer was obtained.
	 *         Test sp_err() to tell a failed model call from that.
	 */

	ModelTurn *finalized(AgentContext *context, ModelTurn *turn);

	/**
	 * @brief Asks the model one tool-less question, for the normative repair path.
	 *
	 * Deliberately the narrowest call the runtime can make: no tools, one
	 * message, the composed system context the turn already had. A repair that
	 * could reach a tool would be a second turn, which is the constraint the
	 * repair contract is built on.
	 *
	 * @param context  The turn.
	 * @param text     The question.
	 * @return The model's text; "" when the call failed, reached for a tool or
	 *         ran out of tokens. NULL only with a pending interrupt.
	 */

	const char *repair_ask(AgentContext *context, const char *text);
};

#endif
