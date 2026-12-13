/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The task an agent runs: its context, its result, and what the runtime is
 * given.
 */

#include <client/agent/integration/agent_context.h>

#include <client/context/context_engine.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/verification.h>
#include <client/exploration/progress_monitor.h>
#include <client/harness/checkpoint.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <client/state/session_replay.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>

static const char *const terminal_reason_names[] = {
	"completed", /* RUNTIME_TERMINAL_REASON_COMPLETED */
	"refusal", /* RUNTIME_TERMINAL_REASON_REFUSAL */
	"model_failure", /* RUNTIME_TERMINAL_REASON_MODEL_FAILURE */
	"invalid_turn", /* RUNTIME_TERMINAL_REASON_INVALID_TURN */
	"round_budget_exhausted", /* RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED */
	"tool_budget_exhausted", /* RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED */
	"interrupted", /* RUNTIME_TERMINAL_REASON_INTERRUPTED */
	"runtime_failure", /* RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE */
	"stalled", /* RUNTIME_TERMINAL_REASON_STALLED */
	"budget_exhausted", /* RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED */
};
static_assert(RUNTIME_TERMINAL_REASON_COMPLETED == 0 &&
	      RUNTIME_TERMINAL_REASON_REFUSAL == 1 && RUNTIME_TERMINAL_REASON_MODEL_FAILURE == 2 &&
	      RUNTIME_TERMINAL_REASON_INVALID_TURN == 3 &&
	      RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED == 4 &&
	      RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED == 5 &&
	      RUNTIME_TERMINAL_REASON_INTERRUPTED == 6 &&
	      RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE == 7 &&
	      RUNTIME_TERMINAL_REASON_STALLED == 8 &&
	      RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED == 9,
	      "the table follows the order of its enum");

/**
 * @brief The reason's wire value, e.g. "round_budget_exhausted".
 *
 * @param reason  Reason to name.
 * @return A static string.
 */

const char *runtime_terminal_reason_str(enum runtime_terminal_reason reason)
{
	if ((size_t)reason >= SP_ARRAY_LEN(terminal_reason_names))
		return "";

	return terminal_reason_names[reason];
}

/**
 * @brief Reads a reason from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param reason  Receives the reason when the text names one.
 * @return false when the text names no reason, and then *reason is untouched.
 */

bool runtime_terminal_reason_parse(const char *value, enum runtime_terminal_reason *reason)
{
	size_t i;

	if (!value)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(terminal_reason_names); i++) {
		if (strcmp(value, terminal_reason_names[i]) == 0) {
			*reason = (enum runtime_terminal_reason)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Opens an activity that shows nothing and counts no token.
 *
 * @param self   Unused.
 * @param label  Unused.
 * @return The activity, without a tick.
 */

static struct runtime_observer_activity *null_model_activity(void *self, const char *label)
{
	return SP_NEW(struct runtime_observer_activity);
}

/**
 * @brief Closes an activity of the silent observer.
 *
 * @param self      Unused.
 * @param activity  Unused.
 */

static void null_model_activity_end(void *self, struct runtime_observer_activity *activity)
{
}

/**
 * @brief Drops text the model wrote before its final answer.
 *
 * @param self  Unused.
 * @param text  Unused.
 */

static void null_intermediate_text(void *self, const char *text)
{
}

/**
 * @brief Drops a harness event.
 *
 * @param self      Unused.
 * @param kind      Unused.
 * @param metadata  Unused.
 */

static void null_notice(void *self, const char *kind, const sp_val *metadata)
{
}

/**
 * @brief An observer that shows nothing.
 *
 * Its activities carry no tick.
 *
 * @return A fresh observer.
 */

struct runtime_observer *null_runtime_observer_new(void)
{
	struct runtime_observer *observer = SP_NEW(struct runtime_observer);

	observer->self = observer;
	observer->model_activity = null_model_activity;
	observer->model_activity_end = null_model_activity_end;
	observer->intermediate_text = null_intermediate_text;
	observer->notice = null_notice;

	return observer;
}

/**
 * @brief A context holding the defaults and nothing else.
 *
 * Members without a default are NULL or 0 and must be set before
 * agent_context_post_init().
 *
 * @return A fresh context.
 */

struct agent_context *agent_context_new(void)
{
	struct agent_context *self = SP_NEW(struct agent_context);

	self->compaction_policy = compaction_policy_new(NULL);
	self->dropped_tool_results = sp_set_new();
	self->execution_core = "legacy";
	self->coding_context = "";
	self->coding_retrieval = "";
	self->trajectory_learning_note = "";
	self->core_source_changed = sp_strv_new();
	self->failed_effects = sp_strv_new();
	self->normative_authority = "";
	self->safety_margin = 768;
	self->observer = null_runtime_observer_new();
	self->task_trace_metadata = spv_dict();
	self->cancellation = CANCELLATION_NEVER_CANCELLED;
	self->retry_policy = retry_policy_new(NULL);
	self->progress_monitor = progress_monitor_new();
	self->result_references = sp_set_new();
	self->session_tool_log = sp_strv_new();
	self->session_trajectory = spv_list();
	self->verification_policy = verification_policy_new(NULL);
	self->role = "main";
	self->exploration_reports = spv_list();
	self->review_results = spv_list();
	self->delegation_results = spv_list();
	self->tool_exposure = spv_dict();
	self->read_only_reason = "";
	self->project_root = "";
	self->clauses_read = sp_strv_new();
	self->prior_clauses = sp_strv_new();
	self->prior_answer = "";
	self->standard_source_ids_used = sp_set_new();
	self->last_compaction_round = -99;

	return self;
}

/**
 * @brief The name a backend's implementation goes by in traces.
 *
 * The backend names its structure in lower case with underscores; traces
 * name it in capitalised words, "OpenAI" keeping its own spelling.
 *
 * @param backend  Backend to name; may be NULL.
 * @return The name; "" when the backend states none.
 */

static const char *backend_type_name(const struct model_backend *backend)
{
	struct sp_strv *words;
	struct sp_buf *name;
	size_t i;

	if (!backend || sp_empty(backend->kind))
		return "";

	words = sp_split(backend->kind, "_");
	name = sp_buf_new();

	for (i = 0; i < words->len; i++) {
		if (strcmp(words->items[i], "openai") == 0)
			sp_buf_add(name, "OpenAI");
		else
			sp_buf_add(name, sp_capitalize(words->items[i]));
	}

	return sp_buf_str(name);
}

/**
 * @brief The model a backend says it serves.
 *
 * @param backend  Backend to ask; may be NULL.
 * @return The name, possibly ""; NULL when the backend states none.
 */

static const char *backend_model(struct model_backend *backend)
{
	sp_val *value = model_backend_attr(backend, "model");
	struct replay_backend *replay;

	if (value)
		return spv_as_str(value);

	replay = replay_backend_cast(backend);

	return replay ? replay->model : NULL;
}

/**
 * @brief Validates a filled context and derives what the caller left out.
 *
 * Names the provider and the model after the backend when they are unset,
 * and builds the budget manager from the two limits when there is none.
 *
 * @param self  Context to finish.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a limit is below 1 or the role is not a simple identifier.
 */

int agent_context_post_init(struct agent_context *self)
{
	if (self->max_model_rounds < 1)
		return SP_RAISE_INT(&ValueError, "max_model_rounds must be positive");

	if (self->max_tool_actions < 1)
		return SP_RAISE_INT(&ValueError, "max_tool_actions must be positive");

	if (self->context_limit < 1)
		return SP_RAISE_INT(&ValueError, "context_limit must be positive");

	if (sp_empty(self->role) || !sp_isalnum(sp_replace(self->role, "_", "")))
		return SP_RAISE_INT(&ValueError, "role must be a simple non-empty identifier");

	/*
	 * Named for tracing when the caller did not say; the backend knows what
	 * it is, and an unlabelled trace is much harder to read afterwards.
	 */

	if (sp_empty(self->provider))
		self->provider = backend_type_name(self->backend);

	if (sp_empty(self->model))
		self->model = backend_model(self->backend);

	if (!self->budget_manager) {
		self->budget_manager = budget_manager_from_legacy(
			self->role, self->max_model_rounds, self->max_tool_actions, 0);

		if (!self->budget_manager)
			return -1;
	}

	return 0;
}

/**
 * @brief Rebuilds a context around durable state.
 *
 * The checkpoint is only reattached when a manager is given to load it with.
 *
 * @param snapshot           State read back from the session.
 * @param session            Handle the snapshot came from.
 * @param backend            Model backend to resume with.
 * @param context_engine     Composer of the model's input.
 * @param trace              Where the task's events go.
 * @param tools              Tools offered, struct tool_definition *.
 * @param tool_executor      Runs the tool calls.
 * @param tool_executor_ctx  State handed back to tool_executor.
 * @param context_limit      Window the runtime plans against.
 * @param opts               Optional parts; NULL for the defaults.
 * @return The context; NULL with a pending error on failure.
 * @exception ValueError when the snapshot and the handle name different sessions.
 */

struct agent_context *agent_context_from_session_snapshot(
	const struct session_snapshot *snapshot, struct session_handle *session,
	struct model_backend *backend, struct context_engine *context_engine,
	struct trace_emitter *trace, struct sp_vec *tools,
	agent_context_tool_executor_fn tool_executor, void *tool_executor_ctx,
	int64_t context_limit, const struct agent_context_from_session_snapshot_opts *opts)
{
	static const struct agent_context_from_session_snapshot_opts defaults = {};
	struct progress_monitor *progress;
	struct checkpoint *checkpoint = NULL;
	struct budget_manager *budget = NULL;
	struct agent_context *self;
	struct sp_buf *system_prompt;
	struct sp_vec *items;
	int64_t max_rounds, max_tools;
	size_t i;

	if (!opts)
		opts = &defaults;

	if (!sp_streq(snapshot->session_id, session->session_id))
		return static_cast<struct agent_context*>(sp_raise(&ValueError, "snapshot and session handle do not match"));

	if (spv_truthy(snapshot->progress_state))
		progress = progress_monitor_from_dict(snapshot->progress_state);
	else
		progress = progress_monitor_new();

	if (!progress)
		return NULL;

	max_rounds = spv_truthy(snapshot->working_state->max_model_rounds)
			     ? spv_as_int(snapshot->working_state->max_model_rounds, 30) : 30;
	max_tools = spv_truthy(snapshot->working_state->max_tool_actions)
			    ? spv_as_int(snapshot->working_state->max_tool_actions, 60) : 60;
	items = snapshot->context_items;

	/*
	 * A checkpoint is only reattached when the caller supplied a manager to
	 * load it with; without one the task resumes unable to roll back.
	 */

	if (!sp_empty(snapshot->checkpoint_id) && opts->checkpoint_manager) {
		checkpoint = checkpoint_manager_load(opts->checkpoint_manager,
						     snapshot->checkpoint_id, snapshot->task_id,
						     snapshot->session_id);

		if (!checkpoint)
			return NULL;
	}

	system_prompt = sp_buf_new();

	for (i = 0; items && i < items->len; i++)
		sp_buf_add(system_prompt, SP_VEC_AT(struct context_item, items, i)->content);

	if (spv_truthy(snapshot->budget_state)) {
		budget = budget_manager_from_val(snapshot->budget_state);

		if (!budget)
			return NULL;
	}

	self = agent_context_new();
	self->working_state = snapshot->working_state;
	self->backend = backend;
	self->context_engine = context_engine;
	self->trace = trace;
	self->system_prompt = sp_strdup(sp_buf_str(system_prompt));
	self->context_items = items;
	self->conversation = snapshot->conversation ? sp_vec_copy(snapshot->conversation)
						    : sp_vec_new();
	self->tools = tools;
	self->tool_executor = tool_executor;
	self->tool_executor_ctx = tool_executor_ctx;
	self->max_model_rounds = max_rounds;
	self->max_tool_actions = max_tools;
	self->context_limit = context_limit;
	self->output_reserve = opts->output_reserve;

	if (opts->compaction_policy)
		self->compaction_policy = opts->compaction_policy;

	self->compaction_artifact = snapshot->compaction_artifact;

	if (opts->observer)
		self->observer = opts->observer;

	self->session = session;
	self->progress_monitor = progress;
	self->result_references = snapshot->result_references
					  ? sp_set_from_strv(snapshot->result_references)
					  : sp_set_new();
	self->session_tool_log = snapshot->tool_log ? sp_strv_copy(snapshot->tool_log)
						    : sp_strv_new();
	self->session_trajectory = snapshot->trajectory ? spv_copy(snapshot->trajectory)
							: spv_list();
	self->task_trace_metadata = spv_dict_of("resumed", spv_bool(true),
						"raw_content_recorded", spv_bool(false), NULL);

	if (opts->verification_policy)
		self->verification_policy = opts->verification_policy;

	self->checkpoint_manager = opts->checkpoint_manager;
	self->checkpoint = checkpoint;
	self->exploration_reports = snapshot->exploration_reports
					    ? spv_copy(snapshot->exploration_reports) : spv_list();
	self->review_results = snapshot->review_results ? spv_copy(snapshot->review_results)
							: spv_list();
	self->budget_manager = budget;
	self->delegation_results = snapshot->delegation_results
					   ? spv_copy(snapshot->delegation_results) : spv_list();
	self->tool_exposure = snapshot->tool_exposure ? spv_copy(snapshot->tool_exposure)
						      : spv_dict();
	self->standard_binding = spv_truthy(snapshot->standard_binding)
					 ? spv_copy(snapshot->standard_binding) : NULL;
	self->standard_source_ids_used =
		snapshot->standard_source_ids_used
			? sp_set_from_strv(snapshot->standard_source_ids_used) : sp_set_new();

	if (agent_context_post_init(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief The identifier of the task the context runs.
 *
 * @param self  Context to read.
 * @return The working state's task identifier.
 */

const char *agent_context_task_id(const struct agent_context *self)
{
	return self->working_state->task_id;
}

/**
 * @brief The identifier of the session the task is persisted in.
 *
 * @param self  Context to read.
 * @return The identifier, or NULL without a session.
 */

const char *agent_context_session_id(const struct agent_context *self)
{
	return self->session ? self->session->session_id : NULL;
}

/**
 * @brief Applies one event to the working state, then traces and persists it.
 *
 * Applied first: the working state validates the transition, so a rejected
 * event is never traced or persisted as if it had happened.
 *
 * @param self        Context whose state changes.
 * @param event_type  Kind of event.
 * @param source      Who reports it; the harness unless stated otherwise.
 * @param data        The event's fields, a dict; NULL for none.
 * @return The applied event; NULL with a pending error when the state refused it.
 */

struct state_event *agent_context_apply_state_event(struct agent_context *self,
						    enum state_event_type event_type,
						    enum state_source source, sp_val *data)
{
	struct working_state *state = self->working_state;
	const char *task_id = agent_context_task_id(self);
	struct trace_fields fields = { 0 };
	struct state_event *event;

	if (!data)
		data = spv_dict();

	event = state_event_create(event_type, task_id, source, data);

	if (!event)
		return NULL;

	/*
	 * Applied first: the working state validates the transition, so a
	 * rejected event is never traced or persisted as if it had happened.
	 */

	if (working_state_apply(state, event) < 0)
		return NULL;

	fields.status = EVENT_STATUS_OK;
	fields.action_id = spv_as_str(spv_get(data, "action_id"));
	fields.metadata = spv_dict_of(
		"state_event_type", spv_str(state_event_type_str(event_type)),
		"source", spv_str(state_source_str(source)),
		"current_round", spv_int(state->current_round),
		"action_count", spv_int((int64_t)state->actions->len),
		"unresolved_failure_count",
		spv_int((int64_t)working_state_unresolved_failures(state)->len),
		"modified_file_count",
		spv_int((int64_t)sp_set_len(
			sp_set_union(state->modified_files, state->created_files))),
		"terminal_status", spv_str(terminal_status_str(state->terminal_status)),
		"raw_content_recorded", spv_bool(false), NULL);
	trace_emitter_emit(self->trace, EVENT_TYPE_WORKING_STATE_UPDATED, task_id, &fields);

	if (self->session) {
		sp_val *payload = spv_dict_of(
			"state_event_id", spv_str(event->event_id),
			"state_event_type", spv_str(state_event_type_str(event_type)),
			"state_event", state_event_to_val(event), NULL);

		if (!session_handle_append(self->session,
					   SESSION_EVENT_TYPE_WORKING_STATE_TRANSITION, task_id,
					   payload))
			return NULL;
	}

	return event;
}

/**
 * @brief Rolls the task's checkpoint back, through the task's own state.
 *
 * A rollback that did not fully succeed is recorded as a failed action, and
 * the outcome is persisted in the session.
 *
 * @param self  Context whose checkpoint is rolled back.
 * @return What the rollback did; NULL with a pending error on failure.
 * @exception RuntimeError when the task has no active checkpoint.
 */

struct rollback_result *agent_context_rollback_checkpoint(struct agent_context *self)
{
	const char *task_id = agent_context_task_id(self);
	struct trace_fields fields = { 0 };
	struct rollback_result *result;
	const char *action_id;
	sp_val *path_results;
	size_t i;

	if (!self->checkpoint_manager || !self->checkpoint)
		return static_cast<struct rollback_result*>(sp_raise(&RuntimeError, "no active task checkpoint"));

	action_id = tracing_new_action_id("rollback");

	fields.session_id = agent_context_session_id(self);
	fields.status = EVENT_STATUS_STARTED;
	fields.action_id = action_id;
	fields.metadata = spv_dict_of("checkpoint_id", spv_str(self->checkpoint->checkpoint_id),
				      NULL);
	trace_emitter_emit(self->trace, EVENT_TYPE_ROLLBACK_STARTED, task_id, &fields);

	result = checkpoint_manager_rollback(self->checkpoint_manager, self->checkpoint, true);

	if (!result)
		return NULL;

	if (!agent_context_apply_state_event(
		    self, STATE_EVENT_TYPE_CHECKPOINT_STATUS_UPDATED, STATE_SOURCE_HARNESS,
		    spv_dict_of("checkpoint_id", spv_str(self->checkpoint->checkpoint_id),
				"status", spv_str(checkpoint_status_str(self->checkpoint->status)),
				NULL)))
		return NULL;

	/*
	 * A rollback that did not fully succeed is itself a failed action, so
	 * the working state carries it rather than only the trace.
	 */

	if (result->status == ROLLBACK_STATUS_CONFLICT || result->status == ROLLBACK_STATUS_FAILED ||
	    result->status == ROLLBACK_STATUS_PARTIAL) {
		enum failure_kind category = result->status == ROLLBACK_STATUS_CONFLICT
						     ? FAILURE_KIND_CHECKPOINT_CONFLICT
						     : FAILURE_KIND_RUNTIME_ERROR;

		if (!agent_context_apply_state_event(
			    self, STATE_EVENT_TYPE_ACTION_FAILED, STATE_SOURCE_HARNESS,
			    spv_dict_of("action_id", spv_str(action_id),
					"kind", spv_str(action_kind_str(ACTION_KIND_TOOL)),
					"name", spv_str("checkpoint_rollback"),
					"observed_status", spv_str("failed"),
					"category", spv_str(failure_kind_str(category)),
					"summary",
					spv_str(sp_fmt("checkpoint rollback %s",
						       rollback_status_str(result->status))),
					"round_number",
					spv_int(self->working_state->current_round), NULL)))
			return NULL;
	}

	fields = (struct trace_fields){ 0 };
	fields.session_id = agent_context_session_id(self);
	fields.status = result->status == ROLLBACK_STATUS_SUCCESS ? EVENT_STATUS_OK
								   : EVENT_STATUS_FAILED;
	fields.action_id = action_id;
	fields.metadata = spv_dict_of(
		"checkpoint_id", spv_str(self->checkpoint->checkpoint_id),
		"rollback_status", spv_str(rollback_status_str(result->status)),
		"path_count", spv_int(result->paths ? (int64_t)result->paths->len : 0), NULL);
	trace_emitter_emit(self->trace,
			   result->status == ROLLBACK_STATUS_CONFLICT ? EVENT_TYPE_ROLLBACK_CONFLICT
								       : EVENT_TYPE_ROLLBACK_FINISHED,
			   task_id, &fields);

	path_results = spv_list();

	for (i = 0; result->paths && i < result->paths->len; i++) {
		struct path_rollback_result *item =
			SP_VEC_AT(struct path_rollback_result, result->paths, i);

		spv_append(path_results, spv_str(path_rollback_status_str(item->status)));
	}

	if (recording_mixin_persist_session(
		    self, SESSION_EVENT_TYPE_ROLLBACK_RECORDED,
		    spv_dict_of("checkpoint_id", spv_str(self->checkpoint->checkpoint_id),
				"status", spv_str(rollback_status_str(result->status)),
				"path_results", path_results, NULL),
		    NULL, NULL) < 0)
		return NULL;

	return result;
}

/**
 * @brief A result holding the defaults and nothing else.
 *
 * @return A fresh result; the caller fills the members that have no default.
 */

struct agent_result *agent_result_new(void)
{
	struct agent_result *self = SP_NEW(struct agent_result);

	self->task_id = "";
	self->final_response = "";
	self->conversation = sp_vec_new();
	self->transcript = sp_strv_new();
	self->tool_log = sp_strv_new();
	self->trajectory = spv_list();
	self->execution_cache = spv_dict();
	self->changed_paths = sp_strv_new();

	return self;
}
