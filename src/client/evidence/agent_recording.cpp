/* SPDX-License-Identifier: Apache-2.0 */
/* What an agent turn records: session snapshots, state events, start and completion. */

#include <client/evidence/agent_recording.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/completion/verdict.h>
#include <client/evidence/task_contract.h>
#include <client/evidence/verification.h>
#include <client/exploration/progress_monitor.h>
#include <client/harness/checkpoint.h>
#include <client/harness/tool_router.h>
#include <client/runtime/budgets.h>
#include <client/runtime/failure_policy.h>
#include <client/state/tracing.h>
#include <client/task/task_contract_integration.h>
#include <client/task/working_state.h>

/**
 * @brief Wraps a string that may be absent.
 *
 * @param s  The string, or NULL.
 * @return The value; None for NULL.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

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
				    const struct sp_vec *conversation)
{
	struct session_handle *session = context->session;
	const char *task_id = agent_context_task_id(context);
	struct session_snapshot *snapshot;
	struct checkpoint *checkpoint = context->checkpoint;
	sp_val *binding = context->standard_binding;

	if (!session)
		return 0;

	if (!session_handle_append(session, event_type, task_id, payload))
		return -1;

	/*
	 * The snapshot is written after every event, so a resume can rebuild
	 * the whole runtime from the last one alone.
	 */

	snapshot = session_snapshot_new(session->session_id, task_id, session->sequence,
					session->configuration, context->working_state,
					sp_vec_copy(conversation && conversation->len ?
							    conversation :
							    context->conversation));

	if (!snapshot)
		return -1;

	snapshot->context_items = context->context_items;
	snapshot->compaction_artifact = context->compaction_artifact;
	snapshot->result_references = sp_set_sorted(context->result_references);
	snapshot->in_flight = in_flight;
	snapshot->tool_log = sp_strv_copy(context->session_tool_log);
	snapshot->trajectory = spv_copy(context->session_trajectory);
	snapshot->progress_state = progress_monitor_to_dict(context->progress_monitor);
	snapshot->checkpoint_id = checkpoint ? checkpoint->checkpoint_id : NULL;
	snapshot->checkpoint_status = checkpoint ? checkpoint_status_str(checkpoint->status) : NULL;
	snapshot->checkpoint_paths =
		checkpoint ? sp_strv_sorted(sp_map_keys(checkpoint->paths)) : sp_strv_new();
	snapshot->exploration_reports = spv_copy(context->exploration_reports);
	snapshot->review_results = spv_copy(context->review_results);
	snapshot->budget_state = context->budget_manager ?
					 budget_manager_to_val(context->budget_manager) :
					 spv_dict();
	snapshot->delegation_results = spv_copy(context->delegation_results);
	snapshot->tool_exposure = spv_copy(context->tool_exposure);
	snapshot->standard_binding = spv_truthy(binding) ? spv_copy(binding) : NULL;
	snapshot->standard_source_ids_used = sp_set_sorted(context->standard_source_ids_used);

	if (spv_truthy(binding)) {
		sp_val *fingerprint = spv_get(binding, "retrieval_fingerprint");

		if (!spv_truthy(fingerprint))
			fingerprint = spv_get(binding, "index_fingerprint");

		snapshot->standard_retrieval_cache_fingerprint = spv_to_str(fingerprint);
	}

	if (session_handle_save(session, snapshot) < 0)
		return -1;

	trace_emitter_emit(context->trace, EVENT_TYPE_SESSION_SNAPSHOT, task_id,
			   SP_TEMP(struct trace_fields, {
				   .session_id = session->session_id,
				   .status = EVENT_STATUS_OK,
				   .metadata = spv_dict_of(
					   "sequence", spv_int(session->sequence), "in_flight",
					   in_flight ? str_or_none(in_flight->kind) : NULL,
					   "raw_content_recorded", spv_bool(false), NULL),
			   }));

	return 0;
}

/**
 * @brief Persists an orchestration boundary through the canonical snapshot path.
 *
 * @param context     Task to persist.
 * @param event_type  Kind of session event.
 * @param payload     The event's fields, a dict.
 * @return 0, or -1 with a pending error when the session could not be written.
 */

int recording_mixin_persist_session_event(struct agent_context *context,
					  enum session_event_type event_type, sp_val *payload)
{
	return recording_mixin_persist_session(context, event_type, payload, NULL, NULL);
}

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
				       struct tool_result_envelope *envelope)
{
	struct working_state *state = context->working_state;
	int64_t generation_before = state->mutation_generation;
	enum state_event_type event_type;
	enum action_kind kind;
	const char *failure_category = NULL;
	const char *observed_status;
	struct sp_set *created;
	size_t i;

	if (envelope->status == TOOL_RESULT_STATUS_CANCELLED)
		event_type = STATE_EVENT_TYPE_ACTION_CANCELLED;
	else if (envelope->success)
		event_type = STATE_EVENT_TYPE_ACTION_SUCCEEDED;
	else
		event_type = STATE_EVENT_TYPE_ACTION_FAILED;

	kind = sp_streq(envelope->category, "command") ? ACTION_KIND_COMMAND : ACTION_KIND_TOOL;

	if (!envelope->success)
		failure_category = failure_kind_str(failure_policy_classify_tool_failure(
			tool_result_status_str(envelope->status), envelope->error_category,
			envelope->exit_code));

	observed_status = envelope->success ? "ok" :
			  envelope->status == TOOL_RESULT_STATUS_CANCELLED ? "cancelled" :
									     "failed";

	if (!agent_context_apply_state_event(
		    context, event_type, STATE_SOURCE_TOOL_RUNTIME,
		    spv_dict_of("action_id", str_or_none(envelope->action_id), "kind",
				spv_str(action_kind_str(kind)), "name", spv_str(envelope->tool_name),
				"observed_status", spv_str(observed_status), "category",
				str_or_none(failure_category), "summary",
				str_or_none(envelope->error_summary),
				"round_number", spv_int(state->current_round), "output_chars",
				spv_int((int64_t)sp_cplen(envelope->text ? envelope->text : "")),
				"exit_code", envelope->exit_code, NULL)))
		return -1;

	if (envelope->status == TOOL_RESULT_STATUS_CACHED &&
	    !agent_context_apply_state_event(context, STATE_EVENT_TYPE_REPEATED_ACTION_RECORDED,
					     STATE_SOURCE_TOOL_RUNTIME,
					     spv_dict_of("action_id", str_or_none(envelope->action_id),
							 NULL)))
		return -1;

	for (i = 0; i < envelope->read_paths->len; i++) {
		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_FILE_READ, STATE_SOURCE_TOOL_RUNTIME,
			    spv_dict_of("path", spv_str(envelope->read_paths->items[i]), "action_id",
					str_or_none(envelope->action_id), NULL)))
			return -1;
	}

	/*
	 * The tool reports which of the paths it touched did not exist before,
	 * which is the only thing distinguishing a creation from an edit here.
	 */

	created = sp_set_from_strv(spv_to_strv(spv_get(envelope->metadata, "created_paths")));

	for (i = 0; i < envelope->affected_paths->len; i++) {
		const char *path = envelope->affected_paths->items[i];

		if (!agent_context_apply_state_event(
			    context,
			    sp_set_has(created, path) ? STATE_EVENT_TYPE_FILE_CREATED :
							STATE_EVENT_TYPE_FILE_MODIFIED,
			    STATE_SOURCE_TOOL_RUNTIME,
			    spv_dict_of("path", spv_str(path), "action_id",
					str_or_none(envelope->action_id), NULL)))
			return -1;
	}

	/*
	 * A new generation means every verification recorded so far describes
	 * code that has just changed, so it is announced as invalidated.
	 */

	if (state->mutation_generation > generation_before)
		trace_emitter_emit(
			context->trace, EVENT_TYPE_VERIFICATION_INVALIDATED,
			agent_context_task_id(context),
			SP_TEMP(struct trace_fields, {
				.session_id = agent_context_session_id(context),
				.status = EVENT_STATUS_DETECTED,
				.action_id = envelope->action_id,
				.metadata = spv_dict_of(
					"previous_generation", spv_int(generation_before),
					"mutation_generation", spv_int(state->mutation_generation),
					"affected_path_count",
					spv_int((int64_t)envelope->affected_paths->len), NULL),
			}));

	return 0;
}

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
					const struct verification_evidence *evidence)
{
	const char *category = verification_category_str(evidence->category);
	const char *coverage = verification_coverage_str(evidence->coverage);
	const char *outcome = verification_outcome_str(evidence->outcome);
	bool proves = verification_evidence_proves_change(evidence);
	enum event_type event_type;
	enum event_status status;

	if (!agent_context_apply_state_event(
		    context, STATE_EVENT_TYPE_VERIFICATION_RECORDED, STATE_SOURCE_TOOL_RUNTIME,
		    spv_dict_of("verification_id", spv_str(evidence->verification_id), "kind",
				spv_str(category), "category", spv_str(category), "coverage",
				spv_str(coverage), "executed", spv_bool(evidence->executed),
				"outcome", spv_str(outcome), "action_id",
				str_or_none(evidence->action_id), "summary",
				str_or_none(evidence->summary), "mutation_generation",
				spv_int(evidence->mutation_generation), "result_reference",
				str_or_none(evidence->result_reference), "command",
				str_or_none(evidence->command), "project_bench",
				spv_bool(evidence->project_bench), NULL)))
		return -1;

	/*
	 * Only evidence that says something about the change may be traced as
	 * passed or failed. A command nothing could classify is classified,
	 * which is what it is, whatever its exit status.
	 */

	if (!proves) {
		event_type = EVENT_TYPE_VERIFICATION_CLASSIFIED;
		status = EVENT_STATUS_DETECTED;
	} else if (evidence->outcome == VERIFICATION_OUTCOME_PASSED) {
		event_type = EVENT_TYPE_VERIFICATION_PASSED;
		status = EVENT_STATUS_OK;
	} else if (evidence->outcome == VERIFICATION_OUTCOME_FAILED) {
		event_type = EVENT_TYPE_VERIFICATION_FAILED;
		status = EVENT_STATUS_FAILED;
	} else {
		event_type = EVENT_TYPE_VERIFICATION_CLASSIFIED;
		status = EVENT_STATUS_DETECTED;
	}

	trace_emitter_emit(context->trace, event_type, agent_context_task_id(context),
			   SP_TEMP(struct trace_fields, {
				   .session_id = agent_context_session_id(context),
				   .status = status,
				   .action_id = evidence->action_id,
				   .metadata = spv_dict_of(
					   "category", spv_str(category), "coverage",
					   spv_str(coverage), "outcome", spv_str(outcome),
					   "proves_change", spv_bool(proves), "mutation_generation",
					   spv_int(evidence->mutation_generation), "project_bench",
					   spv_bool(evidence->project_bench), "command_recorded",
					   spv_bool(evidence->command != NULL), NULL),
			   }));

	return recording_mixin_persist_session(
		context, SESSION_EVENT_TYPE_VERIFICATION_RECORDED,
		spv_dict_of("verification_id", spv_str(evidence->verification_id), "category",
			    spv_str(category), "coverage", spv_str(coverage), "outcome",
			    spv_str(outcome), "mutation_generation",
			    spv_int(evidence->mutation_generation), "result_reference",
			    str_or_none(evidence->result_reference), NULL),
		NULL, NULL);
}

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
					      struct agent_result *result)
{
	struct working_state *state = context->working_state;
	struct completion_evaluation *evaluation;
	const struct contract_evaluation *contract_evaluation;

	if (!sp_streq(result->task_id, agent_context_task_id(context))) {
		sp_raise(&ValueError, "AgentResult does not belong to AgentContext");

		return NULL;
	}

	evaluation = verification_policy_evaluate_completion(context->verification_policy, state);

	/*
	 * A mutation whose effect was never verified is a failure of this
	 * generation, whatever the checks that followed it said: the turn is
	 * not a verified completion, and the checkpoint stays active so the
	 * operator can roll it back.
	 */

	if (evaluation->status == COMPLETION_VERIFICATION_STATUS_VERIFIED &&
	    context->failed_effects && context->failed_effects->len)
		evaluation = completion_evaluation_new(
			COMPLETION_VERIFICATION_STATUS_FAILED, evaluation->mutation_generation,
			evaluation->evidence,
			sp_cat("a mutation's effect was not verified: ",
			       sp_join(", ", context->failed_effects), NULL));

	/*
	 * An absent, stale or incomplete declared contract cannot finalize a
	 * checkpoint, even if generic evidence or a later bench passed.
	 */

	contract_evaluation = context->contract_evaluation;

	if (task_contract_integration_contract_prevents_completion(context, contract_evaluation)) {
		result->terminal_status = state->terminal_status;
		result->verification_outcome =
			contract_evaluation && contract_evaluation->outcome == CONTRACT_OUTCOME_FAILED ?
				VERIFICATION_OUTCOME_FAILED :
				VERIFICATION_OUTCOME_NOT_RUN;
		result->completion_deferred = true;

		return result;
	}

	if (context->contract_integration && context->core_verdict &&
	    sp_streq(context->core_verdict->state, "UNVERIFIED"))
		evaluation = completion_evaluation_new(COMPLETION_VERIFICATION_STATUS_UNVERIFIED,
						       evaluation->mutation_generation,
						       evaluation->evidence,
						       "generic verification remains unproven");

	if (context->review_required &&
	    (evaluation->status != COMPLETION_VERIFICATION_STATUS_VERIFIED ||
	     !working_state_current_review_accepted(state))) {
		/*
		 * Review is an additional current-generation gate. Keep the task
		 * and checkpoint open; the controller may repair, resume, or roll
		 * back through its explicit boundaries.
		 */

		result->terminal_status = state->terminal_status;
		result->verification_outcome = working_state_verification_outcome(state);
		result->completion_deferred = true;

		return result;
	}

	/*
	 * A checkpoint is only finalized behind a verified completion; anything
	 * less leaves it active so the work can still be rolled back.
	 */

	if (context->checkpoint && context->checkpoint_manager &&
	    context->checkpoint->status == CHECKPOINT_STATUS_ACTIVE &&
	    evaluation->status == COMPLETION_VERIFICATION_STATUS_VERIFIED) {
		if (checkpoint_manager_finalize(context->checkpoint_manager, context->checkpoint) < 0)
			return NULL;

		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_CHECKPOINT_STATUS_UPDATED, STATE_SOURCE_HARNESS,
			    spv_dict_of("checkpoint_id", spv_str(context->checkpoint->checkpoint_id),
					"status",
					spv_str(checkpoint_status_str(context->checkpoint->status)),
					NULL)))
			return NULL;

		trace_emitter_emit(
			context->trace, EVENT_TYPE_CHECKPOINT_FINALIZED,
			agent_context_task_id(context),
			SP_TEMP(struct trace_fields, {
				.session_id = agent_context_session_id(context),
				.status = EVENT_STATUS_OK,
				.metadata = spv_dict_of(
					"checkpoint_id", spv_str(context->checkpoint->checkpoint_id),
					"mutation_generation", spv_int(state->mutation_generation),
					NULL),
			}));
	}

	if (state->terminal_status == TERMINAL_STATUS_RUNNING &&
	    !agent_context_apply_state_event(context, STATE_EVENT_TYPE_TASK_COMPLETED,
					     STATE_SOURCE_HARNESS,
					     spv_dict_of("summary", spv_str("task turn completed"),
							 NULL)))
		return NULL;

	/*
	 * The result was built before these last transitions, so the counters
	 * it carries are refreshed from the working state that now owns them.
	 */

	result->terminal_status = state->terminal_status;
	result->verification_outcome = working_state_verification_outcome(state);
	result->tool_actions = state->tool_actions;
	result->model_calls = state->model_rounds;
	result->completion_deferred = false;

	trace_emitter_emit(
		context->trace, EVENT_TYPE_TASK_FINISHED, agent_context_task_id(context),
		SP_TEMP(struct trace_fields, {
			.status = EVENT_STATUS_OK,
			.provider = context->provider,
			.model = context->model,
			.metadata = spv_dict_of(
				"tool_call_count",
				spv_int(result->tool_log ? (int64_t)result->tool_log->len : 0),
				"changed_file_count",
				spv_int(result->changed_paths ? (int64_t)result->changed_paths->len :
								0),
				"response_chars",
				spv_int((int64_t)sp_cplen(result->final_response ?
								  result->final_response :
								  "")),
				"round_budget_exhausted", spv_bool(result->budget_exhausted), NULL),
		}));

	if (recording_mixin_persist_session(
		    context, SESSION_EVENT_TYPE_TASK_COMPLETED,
		    spv_dict_of("terminal_reason",
				spv_str(runtime_terminal_reason_str(result->terminal_reason)), NULL),
		    NULL, NULL) < 0)
		return NULL;

	return result;
}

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

int recording_mixin_start_task(struct agent_context *context)
{
	const char *task_id = agent_context_task_id(context);
	sp_val *metadata;
	bool resumed;

	if (context->trace_started)
		return 0;

	context->trace_started = true;

	metadata = spv_is_dict(context->task_trace_metadata) ?
			   spv_copy(context->task_trace_metadata) :
			   spv_dict();
	spv_setdefault(metadata, "raw_content_recorded", spv_bool(false));

	trace_emitter_emit(context->trace, EVENT_TYPE_TASK_STARTED, task_id,
			   SP_TEMP(struct trace_fields, {
				   .session_id = agent_context_session_id(context),
				   .status = EVENT_STATUS_STARTED,
				   .provider = context->provider,
				   .model = context->model,
				   .metadata = metadata,
			   }));

	if (!context->session)
		return 0;

	resumed = spv_truthy(spv_get(context->task_trace_metadata, "resumed"));

	/*
	 * Sequence zero means nothing has ever been appended, which is the one
	 * thing that distinguishes a new session from a resumed one.
	 */

	if (context->session->sequence == 0 &&
	    !session_handle_append(context->session, SESSION_EVENT_TYPE_SESSION_STARTED, task_id,
				   spv_dict_of("provider", str_or_none(context->provider),
					       "model", str_or_none(context->model), NULL)))
		return -1;

	trace_emitter_emit(context->trace,
			   resumed ? EVENT_TYPE_SESSION_RESUMED : EVENT_TYPE_SESSION_STARTED,
			   task_id,
			   SP_TEMP(struct trace_fields, {
				   .session_id = context->session->session_id,
				   .status = resumed ? EVENT_STATUS_OK : EVENT_STATUS_STARTED,
				   .metadata = spv_dict_of("raw_content_recorded",
							   spv_bool(false), NULL),
			   }));

	return recording_mixin_persist_session(context, SESSION_EVENT_TYPE_TASK_STARTED,
					       spv_dict_of("resumed", spv_bool(resumed), NULL),
					       NULL, NULL);
}
