/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class AgentRuntime;
class Finalization;
class Injection;
class ModelTurn;
class StandardAnswerPolicy;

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

char *agent_finalization_no_conclusion_note(const Strv *tool_log);

/**
 * @brief One turn's tool window, as a state the runtime and its callers can read.
 */

class Finalization {
public:
	const char *state; /**< One of the AGENT_FINALIZATION_ window states. */
	const char *reason; /**< Why the window closed, or why the turn failed. */
	int64_t retries;   /**< Answers asked again while finalizing. */

	/**
	 * @brief Allocates a window that is investigating, with no reason and no retry.
	 *
	 * @return The window.
	 */

	static Finalization *create();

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

	static AgentResult *mixin_result(AgentContext *context,
						 enum runtime_terminal_reason reason,
						 const char *response,
						 const Strv *transcript,
						 const Strv *tool_log,
						 const sp_val *trajectory, bool did_modify,
						 bool budget_exhausted,
						 const char *verification_action_id, sp_val *cache,
						 const struct finalization_mixin_result_opts *opts);
};

/**
 * @brief Words what a turn hands back when it never produced an answer.
 *
 * @param context  The turn; a standard-bound one is named as a normative answer.
 * @return The note.
 */

char *agent_finalization_finalization_failed_note(const AgentContext *context);

/**
 * @brief Optional arguments of Finalization::mixin_result().
 */

struct finalization_mixin_result_opts {
	const char *error_category; /**< NULL when the turn reports no error. */
	const char *error_summary;  /**< NULL when the turn reports no error. */
	bool completion_deferred;   /**< The controller closes the task, not the runtime. */
};

#endif
