/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What an agent turn records: session snapshots, state events, start and
 * completion.
 *
 * This is the recording part of the agent runtime. The runtime holds no
 * state, so every function but recording_mixin_complete() takes the task's
 * context alone.
 */

#ifndef EVIDENCE_AGENT_RECORDING_H
#define EVIDENCE_AGENT_RECORDING_H

#include <common/sp.h>

#include <client/state/session_store.h>

struct agent_context;
struct agent_result;
struct agent_runtime;
struct in_flight_operation;
struct tool_result_envelope;
struct verification_evidence;

/**
 * @brief Appends one event to the task's session and saves a snapshot behind it.
 *
 * The snapshot is written after every event, so a resume can rebuild the
 * whole runtime from the last one alone. Does nothing for a task that is not
 * persisted.
 *
 * @param context       Task to persist.
 * @param event_type    Kind of session event.
 * @param payload       The event's fields, a dict.
 * @param in_flight     Operation the event leaves unfinished, or NULL.
 * @param conversation  Conversation to snapshot, struct conversation_message *;
 *                      NULL or empty takes the context's own.
 * @return 0, or -1 with a pending error when the session could not be written.
 */

int recording_mixin_persist_session(struct agent_context *context,
				    enum session_event_type event_type, sp_val *payload,
				    struct in_flight_operation *in_flight,
				    const struct sp_vec *conversation);

/**
 * @brief Persists an orchestration boundary through the canonical snapshot path.
 *
 * @param context     Task to persist.
 * @param event_type  Kind of session event.
 * @param payload     The event's fields, a dict.
 * @return 0, or -1 with a pending error when the session could not be written.
 */

int recording_mixin_persist_session_event(struct agent_context *context,
					  enum session_event_type event_type, sp_val *payload);

/**
 * @brief Applies to the working state what one tool result observed.
 *
 * The action's outcome, a repeated action when the result came from the
 * cache, the files read, and the files created or modified. When the
 * mutation generation moved, every verification recorded so far describes
 * code that has just changed, and that is traced as an invalidation.
 *
 * @param context   Task the call belongs to.
 * @param envelope  Result of the call.
 * @return 0, or -1 with a pending error when the state refused an event.
 */

int recording_mixin_record_tool_result(struct agent_context *context,
				       struct tool_result_envelope *envelope);

/**
 * @brief Records one verification in the working state, the trace and the session.
 *
 * Only evidence that says something about the change is traced as passed or
 * failed; anything else is traced as classified, whatever its exit status.
 *
 * @param context   Task the verification belongs to.
 * @param evidence  What was observed.
 * @return 0, or -1 with a pending error when the state or the session refused it.
 */

int recording_mixin_record_verification(struct agent_context *context,
					const struct verification_evidence *evidence);

/**
 * @brief Completes a task: settles its verification, checkpoint and counters.
 *
 * Completion is deferred, with the task and its checkpoint left open, when a
 * declared contract prevents it or when a required review has not accepted a
 * verified generation. A checkpoint is only finalized behind a verified
 * completion, and a mutation whose effect was never verified makes the
 * generation a failure whatever its checks said.
 *
 * @param self     Runtime.
 * @param context  Task to complete.
 * @param result   Result built for the task; refreshed from the working state.
 * @return `result`; NULL with a pending error on failure.
 * @exception ValueError when the result belongs to another task.
 */

struct agent_result *recording_mixin_complete(struct agent_runtime *self,
					      struct agent_context *context,
					      struct agent_result *result);

/**
 * @brief Traces and persists the start of a task, once.
 *
 * A session with nothing appended yet is a new one and gets its start event;
 * any other is traced as resumed or started according to the task's trace
 * metadata.
 *
 * @param context  Task that starts.
 * @return 0, or -1 with a pending error when the session could not be written.
 */

int recording_mixin_start_task(struct agent_context *context);

#endif
