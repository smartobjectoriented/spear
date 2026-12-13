/* SPDX-License-Identifier: Apache-2.0 */
/*
 * How an agent turn ends: its tool window closing, and the result it hands back.
 *
 * The finalization mixin has no state of its own: its methods take the agent
 * runtime that inherits them.
 */

#ifndef COMPLETION_AGENT_FINALIZATION_H
#define COMPLETION_AGENT_FINALIZATION_H

#include <common/sp.h>

#include <client/agent/integration/agent_context.h>
#include <client/state/tracing.h>

struct agent_runtime;
struct injection;
struct model_turn;
struct standard_answer_policy;

/** @brief Window state: the tools offered may run. */

#define AGENT_FINALIZATION_INVESTIGATING "INVESTIGATING"

/** @brief Window state: no tool is offered, and the model is told so. */

#define AGENT_FINALIZATION_FINALIZING "FINALIZING"

/** @brief Window state: the turn has its answer. */

#define AGENT_FINALIZATION_DONE "DONE"

/** @brief Window state: the turn has said plainly that it has no answer. */

#define AGENT_FINALIZATION_FAILED "FAILED"

/**
 * @brief How many times a finalizing turn that writes a tool call is asked again.
 *
 * A second tool call ends the turn: a third request would not differ.
 */

#define AGENT_FINALIZATION_FINALIZATION_RETRY_LIMIT 1

/** @brief What the model is told when the tool window closes. */

#define AGENT_FINALIZATION_FINALIZATION_DEMAND                                          \
	"No further tools are available for this turn. Give your final answer now, "     \
	"from the evidence already collected. Do not request or write tool calls: "      \
	"none can run. Cite only what you have already read; if it is not enough to "    \
	"answer, say so plainly instead of searching again."

/** @brief What the model is told after answering a closed window with a tool call. */

#define AGENT_FINALIZATION_FINALIZATION_RETRY                                           \
	"That reply was a tool call, and no tool is available for this turn: it was "    \
	"not run, and none will be. Answer now from the evidence already collected, "    \
	"with no tool-call markup of any kind. If that evidence is not enough to "       \
	"answer, say so -- do not attempt another search."

/**
 * @brief Words what a turn that did work and said nothing hands back.
 *
 * One wording, used by the loop's own fallback and by the exit-point
 * guarantee behind it, so the two cannot drift apart.
 *
 * @param tool_log  The turn's tool log; its last three entries are quoted.
 * @return The note.
 */

char *agent_finalization_no_conclusion_note(const struct sp_strv *tool_log);

/**
 * @brief One turn's tool window, as a state the runtime and its callers can read.
 */

struct finalization {
	const char *state; /**< One of the AGENT_FINALIZATION_ window states. */
	const char *reason; /**< Why the window closed, or why the turn failed. */
	int64_t retries;   /**< Answers asked again while finalizing. */
};

/**
 * @brief Allocates a window that is investigating, with no reason and no retry.
 *
 * @return The window.
 */

struct finalization *finalization_new(void);

/**
 * @brief Words what a turn hands back when it never produced an answer.
 *
 * @param context  The turn; a standard-bound one is named as a normative answer.
 * @return The note.
 */

char *agent_finalization_finalization_failed_note(const struct agent_context *context);

/**
 * @brief Runs one policy-issued evidence call and hands the result back.
 *
 * Appended to the conversation the way any tool result is, so the model
 * resumes from a turn that looks exactly like one it made itself. The model
 * is not told this happened; the user is, through the observer.
 *
 * @param self      The runtime.
 * @param context   The turn.
 * @param policy    The standard answer policy that issued the call.
 * @param injected  The call to make.
 * @param cache     The turn's execution cache.
 * @param tool_log  The turn's tool log, which numbers the call.
 * @return true when the call ran and its result was appended; false when the
 *         tool executor failed, which is reported to the observer and not
 *         left pending. Test sp_err() for a failure of the policy or the trace.
 */

bool finalization_mixin_inject_evidence_call(struct agent_runtime *self,
					     struct agent_context *context,
					     struct standard_answer_policy *policy,
					     const struct injection *injected, sp_val *cache,
					     const struct sp_strv *tool_log);

/**
 * @brief Emits a normative trace event, on a standard-bound turn only.
 *
 * @param self        The runtime.
 * @param context     The turn.
 * @param event_type  The event to emit, with the status "detected".
 * @param metadata    The event's metadata, a dict.
 */

void finalization_mixin_normative_event(struct agent_runtime *self, struct agent_context *context,
					enum event_type event_type, const sp_val *metadata);

/**
 * @brief Closes the tool window, and says so when it closes.
 *
 * Does nothing when the window is already closed. Leaves a pending error
 * when the announcement could not be added to the conversation.
 *
 * @param self      The runtime.
 * @param context   The turn.
 * @param reason    Why the window closes.
 * @param announce  Whether the model is told that no further tool is available.
 */

void finalization_mixin_enter_finalizing(struct agent_runtime *self, struct agent_context *context,
					 const char *reason, bool announce);

/**
 * @brief Returns the turn's answer once the window is closed.
 *
 * A turn that wrote a tool call instead of answering is asked once more, with
 * no tool offered. A second tool call marks the window as failed.
 *
 * @param self     The runtime.
 * @param context  The turn.
 * @param turn     The model's reply to the closed window; may be NULL.
 * @return turn itself, the retried turn, or NULL when no answer was obtained.
 *         Test sp_err() to tell a failed model call from that.
 */

struct model_turn *finalization_mixin_finalized(struct agent_runtime *self,
						struct agent_context *context,
						struct model_turn *turn);

/**
 * @brief Asks the model one tool-less question, for the normative repair path.
 *
 * Deliberately the narrowest call the runtime can make: no tools, one
 * message, the composed system context the turn already had. A repair that
 * could reach a tool would be a second turn, which is the constraint the
 * repair contract is built on.
 *
 * @param self     The runtime.
 * @param context  The turn.
 * @param text     The question.
 * @return The model's text; "" when the call failed, reached for a tool or
 *         ran out of tokens. NULL only with a pending interrupt.
 */

const char *finalization_mixin_repair_ask(struct agent_runtime *self,
					  struct agent_context *context, const char *text);

/**
 * @brief Optional arguments of finalization_mixin_result().
 */

struct finalization_mixin_result_opts {
	const char *error_category; /**< NULL when the turn reports no error. */
	const char *error_summary;  /**< NULL when the turn reports no error. */
	bool completion_deferred;   /**< The controller closes the task, not the runtime. */
};

/**
 * @brief Builds the result a turn hands back, on every exit path.
 *
 * The single exit every path goes through: a turn that worked and said
 * nothing gets its note, the standard answer policy finalizes the answer, the
 * window is marked done, and what the evidence does not support is said in
 * the answer itself (unsupported change claims, unverified mutations,
 * drifted line references, unverified writes, a broken project build,
 * unvalidated plan items, the requirement matrix, the work order's tally and
 * the task contract's record).
 *
 * @param context                 The turn.
 * @param reason                  Why the turn ended.
 * @param response                The answer so far; NULL reads as "".
 * @param transcript              The turn's transcript.
 * @param tool_log                The turn's tool log.
 * @param trajectory              The turn's trajectory, a list of dicts.
 * @param did_modify              Whether the turn changed anything.
 * @param budget_exhausted        Whether a budget ended the turn.
 * @param verification_action_id  The verifying action, or NULL.
 * @param cache                   The turn's execution cache, kept in the result.
 * @param opts                    Optional arguments; NULL for the defaults.
 * @return The result; NULL with a pending error when a collaborator failed.
 */

struct agent_result *finalization_mixin_result(struct agent_context *context,
					       enum runtime_terminal_reason reason,
					       const char *response,
					       const struct sp_strv *transcript,
					       const struct sp_strv *tool_log,
					       const sp_val *trajectory, bool did_modify,
					       bool budget_exhausted,
					       const char *verification_action_id, sp_val *cache,
					       const struct finalization_mixin_result_opts *opts);

#endif
