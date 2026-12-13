/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Implementation turns, run by the agent core and recorded by SPEAR.
 *
 * The core runs the turn: its prompt, its tools, its loop. This module only
 * connects it to SPEAR: it supplies the control plane as the core's host,
 * records every call into the working state, the evidence and the canonical
 * tool log, and gives the answer SPEAR's verdict.
 */

#ifndef AGENT_INTEGRATION_AGENT_CORE_TURN_H
#define AGENT_INTEGRATION_AGENT_CORE_TURN_H

#include <common/sp.h>

#include <client/agent/integration/agent_context.h>

class AgentRuntime;
class ModelTurn;
class ProjectValidationEvidence;
class RawTurn;
class RefusalBreaker;
class ToolRecord;
class ToolResultEnvelope;
class Verdict;

/**
 * @brief The most one model response may generate, reasoning included.
 *
 * Read once from SPEAR_RESPONSE_MAX_TOKENS, 49152 when unset. It stays below
 * the core's reservation; a response cut here ends as truncated, which the
 * core retries and reports.
 *
 * @return The cap in tokens.
 * @exception ValueError when the variable is not an integer; test with sp_err().
 */

int64_t agent_core_turn_response_max_tokens(void);

#define AGENT_CORE_TURN_RESPONSE_MAX_TOKENS (agent_core_turn_response_max_tokens())

/**
 * @brief The provider timings and throughput of one call.
 *
 * On a replayed call they describe the live call the recording captured, so
 * they enter a replayed span only under one name that says they were
 * recorded.
 *
 * @return The field names; not to be modified.
 */

const Set *agent_core_turn_provider_timing_fields(void);

/**
 * @brief The metric fields the harness measures one call by.
 *
 * A recording's metrics may carry anything, so a replayed span takes only
 * these, and none of them is a prompt or a reasoning text.
 *
 * @return The field names; not to be modified.
 */

const Set *agent_core_turn_core_metric_fields(void);

/** How much of a failed validation's output a repair pass is given, in characters. */

#define AGENT_CORE_TURN_REPAIR_OUTPUT_CHARS 2000

/**
 * @brief An agent-core call as the working state and the evidence record it.
 *
 * Reports what was observed, not what the tool claimed: a mutation whose
 * effect was partial, unverified or a recovery failure is not a success,
 * and the observed effect travels as the affected paths.
 *
 * @param record  The call as the core's host reported it.
 * @return The envelope.
 */

ToolResultEnvelope *agent_core_turn_core_envelope(const ToolRecord *record);

/**
 * @brief The core's wire-format messages as the training recorder reads them.
 *
 * Tool results are grouped into the user message that carries them.
 *
 * @param messages      List of {"role", "content", ...} dicts.
 * @param system        Receives the system prompt, its parts joined by a blank line.
 * @param conversation  Receives the messages, ConversationMessage *.
 * @return 0, or -1 with a pending error.
 */

int agent_core_turn_canonical_conversation(const sp_val *messages, const char **system,
					   Vec **conversation);

/**
 * @brief A raw completion in the shape the training recorder stores.
 *
 * Arguments that are not a JSON object are kept under "_raw".
 *
 * @param raw  The completion as the wire returned it.
 * @return The model turn.
 */

ModelTurn *agent_core_turn_model_turn(const RawTurn *raw);

/**
 * @brief The project validation that failed on the final state, if this turn
 *        may be given one repair pass for it.
 *
 * Only a standalone implementation turn that finished normally qualifies: a
 * MIXED pass belongs to its orchestrator, a validation that did not run is
 * not a failure, and a turn stopped by its budget, a refusal loop, a
 * truncation or the operator is not resumed.
 *
 * @param context  Task the turn belongs to.
 * @param reason   Why the first pass stopped.
 * @param project  The project's validations of the final state,
 *                 ProjectValidationEvidence *; NULL for none.
 * @param verdict  The verdict on the first pass.
 * @param breaker  The turn's refusal breaker.
 * @return The first failed validation, or NULL when no repair is due.
 */

ProjectValidationEvidence *agent_core_turn_repairable_failure(
	const AgentContext *context, enum runtime_terminal_reason reason,
	const Vec *project, const Verdict *verdict,
	const RefusalBreaker *breaker);

/**
 * @brief What a repair pass is told: the failed validation as SPEAR ran it.
 *
 * @param failed  The validation that failed.
 * @param epoch   Source epoch it ran on.
 * @return The request text.
 */

char *agent_core_turn_repair_request(const ProjectValidationEvidence *failed,
				     int64_t epoch);

/**
 * @brief Runs one implementation turn through the agent core.
 *
 * Starts the task, runs the core against the context's host, records every
 * call, judges the final source epoch against the project's own validation,
 * grants at most one repair pass, and qualifies the answer with the verdict.
 * An interruption ends the turn as interrupted instead of propagating.
 *
 * @param self              Runtime the turn runs on.
 * @param context           Task to run; its coding_host must be set.
 * @param defer_completion  Leave the completion of the task to the caller.
 * @return The turn's result; NULL with a pending error on failure.
 */

AgentResult *coding_core_mixin_run_core(AgentRuntime *self,
						AgentContext *context,
						bool defer_completion);

#endif
