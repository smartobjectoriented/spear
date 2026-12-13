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
 * evidence/agent_recording.
 */

#include <client/agent/integration/agent_runtime.h>

#include <common/sp_fs.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_core_turn.h>
#include <client/agent/integration/agent_model_turn.h>
#include <client/agent/integration/agent_notes.h>
#include <client/completion/agent_finalization.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/agent_verification.h>
#include <client/evidence/code_evidence.h>
#include <client/evidence/conformance_guard.h>
#include <client/evidence/conformance_mode.h>
#include <client/evidence/project_build.h>
#include <client/evidence/verification.h>
#include <client/exploration/progress_monitor.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <client/models/model_backend.h>
#include <client/normative/normative_claims.h>
#include <client/normative/requirement_set.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/failure_policy.h>
#include <client/standard/standard_answer_policy.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/work_order.h>
#include <client/task/work_phase.h>
#include <client/task/working_state.h>
#include <client/training/training_data.h>

/**
 * @brief Reads an integer limit from the environment, once per caller.
 *
 * @param name    Variable to read.
 * @param dflt    Its value when unset.
 * @param cache   Holds the value once read.
 * @param loaded  Tells whether it has been read.
 * @return The limit. A value that is not an integer is fatal.
 */

static int64_t env_limit(const char *name, const char *dflt, int64_t *cache, bool *loaded)
{
	if (!*loaded) {
		*cache = sp_to_int(sp_env_get(name, dflt));

		if (sp_err())
			sp_panic("%s: %s", name, sp_err_format());

		*loaded = true;
	}

	return *cache;
}

/**
 * @brief How many times a turn may be sent back to an unfinished work order.
 *
 * Read once from SPEAR_ORDER_REDIRECTS, 4 when unset. Bounded because a
 * redirect costs a round; more than one because a multi-section order is
 * never finished by a single extra one.
 *
 * @return The limit. A value that is not an integer is fatal.
 */

int64_t agent_runtime_order_redirect_limit(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_ORDER_REDIRECTS", "4", &value, &loaded);
}

/**
 * @brief How many times a turn may be sent back to a build it broke.
 *
 * Read once from SPEAR_BUILD_RETRIES, 3 when unset. A build failure is
 * concrete and usually one edit away, but a model that cannot fix it in a
 * few rounds will not fix it in many.
 *
 * @return The limit. A value that is not an integer is fatal.
 */

int64_t agent_runtime_build_reprompt_limit(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_BUILD_RETRIES", "3", &value, &loaded);
}

/**
 * @brief How many times a turn may be sent back to a change it has not made.
 *
 * Read once from SPEAR_WRITE_REDIRECTS, 3 when unset.
 *
 * @return The limit. A value that is not an integer is fatal.
 */

int64_t agent_runtime_write_redirect_limit(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_WRITE_REDIRECTS", "3", &value, &loaded);
}

/**
 * @brief Rounds a turn gets to itself between two write redirects.
 *
 * Read once from SPEAR_WRITE_REDIRECT_SPACING, 6 when unset. Asking again
 * is only useful after the turn has had room to act on the last ask.
 *
 * @return The spacing. A value that is not an integer is fatal.
 */

int64_t agent_runtime_write_redirect_spacing(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_WRITE_REDIRECT_SPACING", "6", &value, &loaded);
}

/**
 * @brief How many times a turn may be sent back to clauses its diff ignores.
 *
 * The clauses are those its own session established. Read once from
 * SPEAR_CLAUSE_REDIRECTS, 3 when unset.
 *
 * @return The limit. A value that is not an integer is fatal.
 */

int64_t agent_runtime_clause_redirect_limit(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_CLAUSE_REDIRECTS", "3", &value, &loaded);
}

/**
 * @brief How many times a turn that stalls having only searched is sent to the files.
 *
 * Read once from SPEAR_READ_REDIRECTS, 1 when unset.
 *
 * @return The limit. A value that is not an integer is fatal.
 */

int64_t agent_runtime_read_redirect_limit(void)
{
	static int64_t value;
	static bool loaded;

	return env_limit("SPEAR_READ_REDIRECTS", "1", &value, &loaded);
}

/**
 * @brief The tools that open a file: bash, terminal, read_file, search_files.
 *
 * @return The shared set.
 */

static const struct sp_set *file_read_tools(void)
{
	static struct sp_set *tools;

	if (!tools)
		tools = sp_set_of("bash", "terminal", "read_file", "search_files", NULL);

	return tools;
}

/**
 * @brief The tool a log entry is about.
 *
 * @param entry  Log entry, starting with the tool's name.
 * @return The text before the first space, or the whole entry.
 */

static const char *entry_name(const char *entry)
{
	return sp_strv_at(sp_split_n(sp_or(entry, ""), " ", 1), 0);
}

/**
 * @brief Tells whether every call this turn was a search and none opened a file.
 *
 * @param tool_log  Tool log of the turn, one entry per call, each starting
 *                  with the tool's name.
 * @return false for an empty log, or when bash, terminal, read_file or
 *         search_files was called.
 */

bool agent_runtime_retrieval_only(const struct sp_strv *tool_log)
{
	size_t i;

	if (!tool_log || !tool_log->len)
		return false;

	for (i = 0; i < tool_log->len; i++) {
		if (sp_set_has(file_read_tools(), entry_name(tool_log->items[i])))
			return false;
	}

	return true;
}

/**
 * @brief Creates a runtime.
 *
 * @return The runtime.
 */

struct agent_runtime *agent_runtime_new(void)
{
	return SP_NEW(struct agent_runtime);
}

/**
 * @brief Everything the legacy loop keeps that its exits need to report.
 */

struct legacy_turn {
	struct agent_runtime *self;
	struct agent_context *context;
	bool defer_completion;
	struct sp_strv *transcript;
	struct sp_strv *tool_log;
	sp_val *trajectory;			/**< A list of dicts. */
	sp_val *cache;				/**< The turn's execution cache, a dict. */
	const char *response;
	struct standard_answer_policy *policy;	/**< NULL on a turn with no bound standard. */
	struct work_phase_ledger *phase;	/**< NULL when the context has none. */
	int64_t build_reprompts;
	bool did_modify;
	bool budget_event_emitted;
	const char *verification_action_id;
	enum runtime_terminal_reason reason;
	const char *failure_stage;		/**< What was being done when it failed. */
	const char *last_build_output;
};

/**
 * @brief The error the loop ended on, set aside so its handler can run.
 */

struct caught {
	const struct sp_exc_type *type;
	const char *message;
	sp_val *payload;
};

/**
 * @brief Takes the pending error off the thread.
 *
 * @return What it was.
 */

static struct caught catch_error(void)
{
	struct caught exc = {
		.type = sp_err_type(),
		.message = sp_strdup(sp_err_msg()),
		.payload = sp_err_payload(),
	};

	sp_err_clear();

	return exc;
}

/**
 * @brief Tells whether a caught error is of a type or one of its subtypes.
 *
 * @param exc   The error.
 * @param type  Type to test against.
 * @return true when it is.
 */

static bool caught_is(const struct caught *exc, const struct sp_exc_type *type)
{
	return exc->type && sp_exc_issubclass(exc->type, type);
}

/**
 * @brief Passes the context the policy's repair question goes through.
 */

struct repair_closure {
	struct agent_runtime *self;
	struct agent_context *context;
};

/**
 * @brief Puts the policy's one repair question to the model.
 *
 * @param ctx   The struct repair_closure.
 * @param text  The question.
 * @return The model's answer.
 */

static const char *repair_ask(void *ctx, const char *text)
{
	struct repair_closure *closure = static_cast<struct repair_closure*>(ctx);

	return finalization_mixin_repair_ask(closure->self, closure->context, text);
}

/**
 * @brief Tells whether a delivery is still in front of the model.
 *
 * @param ctx      The task's context.
 * @param call_id  Tool call that delivered the result.
 * @return false when the result was dropped from the last request.
 */

static bool still_visible(void *ctx, const char *call_id)
{
	struct agent_context *context = static_cast<struct agent_context*>(ctx);

	return !context->dropped_tool_results ||
	       !sp_set_has(context->dropped_tool_results, call_id);
}

/**
 * @brief Reports a harness event to the observer.
 *
 * @param context   Task whose observer is told.
 * @param kind      Kind of event.
 * @param metadata  Its metadata, a dict.
 * @return 0, or -1 with the observer's error pending.
 */

static int notice(struct agent_context *context, const char *kind, sp_val *metadata)
{
	if (context->observer && context->observer->notice)
		context->observer->notice(context->observer->self, kind,
					  metadata ? metadata : spv_dict());

	return sp_err() ? -1 : 0;
}

/**
 * @brief Emits one trace event for the task.
 *
 * @param context     Task the event belongs to.
 * @param event_type  What the event reports.
 * @param fields      Its optional fields.
 */

static void emit(struct agent_context *context, enum event_type event_type,
		 const struct trace_fields *fields)
{
	trace_emitter_emit(context->trace, event_type, agent_context_task_id(context), fields);
}

/**
 * @brief Applies a harness event to the working state.
 *
 * @param context     Task whose state changes.
 * @param event_type  Kind of event.
 * @param data        The event's fields, a dict; NULL for none.
 * @return 0, or -1 with a pending error.
 */

static int apply(struct agent_context *context, enum state_event_type event_type, sp_val *data)
{
	return agent_context_apply_state_event(context, event_type, STATE_SOURCE_HARNESS, data)
		       ? 0 : -1;
}

/**
 * @brief Appends a message the harness writes to the model in the user role.
 *
 * @param context  Task whose conversation grows.
 * @param text     What the harness says.
 * @return 0, or -1 with a pending error.
 */

static int say(struct agent_context *context, const char *text)
{
	struct conversation_message *message =
		conversation_message_of("user", "harness", text_block_new(text), NULL);

	if (!message)
		return -1;

	sp_vec_push(context->conversation, message);

	return 0;
}

/**
 * @brief Appends the model's own text back to the conversation.
 *
 * @param context  Task whose conversation grows.
 * @param text     What the model wrote.
 * @return 0, or -1 with a pending error.
 */

static int echo(struct agent_context *context, const char *text)
{
	struct conversation_message *message =
		conversation_message_of("assistant", NULL, text_block_new(text), NULL);

	if (!message)
		return -1;

	sp_vec_push(context->conversation, message);

	return 0;
}

/**
 * @brief Appends the tool results gathered so far as one user message.
 *
 * @param context  Task whose conversation grows.
 * @param blocks   struct tool_result_block *, copied.
 * @return 0, or -1 with a pending error.
 */

static int append_results(struct agent_context *context, const struct sp_vec *blocks)
{
	struct conversation_message *message =
		conversation_message_new("user", sp_vec_copy(blocks), NULL);

	if (!message)
		return -1;

	sp_vec_push(context->conversation, message);

	return 0;
}

/**
 * @brief Answers every call not yet run with a cancellation, then raises it.
 *
 * The provider is owed one result block per call it was given, or the
 * conversation is malformed for every backend that checks the pairing.
 *
 * @param context  Task that was cancelled.
 * @param blocks   Results so far; receives the others.
 * @param calls    The round's calls, struct model_tool_call *.
 * @param from     Index of the first call not run.
 * @return -1 with OperationCancelled or another error pending; 0 when the
 *         token turned out not to be cancelled.
 */

static int cancel_pending(struct agent_context *context, struct sp_vec *blocks,
			  const struct sp_vec *calls, size_t from)
{
	size_t i;

	for (i = from; i < calls->len; i++)
		sp_vec_push(blocks, tool_result_block_new(
					    SP_VEC_AT(struct model_tool_call, calls, i)->id,
					    "ERROR: task cancellation prevented this tool from starting.",
					    true));

	if (append_results(context, blocks))
		return -1;

	if (cancellation_token_raise_if_cancelled(context->cancellation))
		return -1;

	return 0;
}

/**
 * @brief Opens an observer activity.
 *
 * @param context  Task whose observer shows it.
 * @param label    What is being done.
 * @return The activity, an empty one without observer; NULL with a pending error.
 */

static struct runtime_observer_activity *activity_open(struct agent_context *context,
						       const char *label)
{
	if (!context->observer || !context->observer->model_activity)
		return SP_NEW(struct runtime_observer_activity);

	return context->observer->model_activity(context->observer->self, label);
}

/**
 * @brief Closes an observer activity, keeping any pending error.
 *
 * @param context   Task whose observer shows it.
 * @param activity  What activity_open() returned.
 */

static void activity_close(struct agent_context *context, struct runtime_observer_activity *activity)
{
	struct sp_err_state *saved;

	if (!context->observer || !context->observer->model_activity_end)
		return;

	saved = sp_err_fetch();
	context->observer->model_activity_end(context->observer->self, activity);
	sp_err_restore(saved);
}

/**
 * @brief One model call behind an observer activity.
 *
 * @param t           The turn.
 * @param label       What the observer shows.
 * @param retry       Go through the retry policy rather than a single call.
 * @param use_tools   Whether the tools are offered.
 * @param only_tools  The only tools offered; NULL for all.
 * @param grace       The one uncharged call a spent budget allows.
 * @return The model's turn; NULL with a pending error.
 */

static struct model_turn *complete_in_activity(struct legacy_turn *t, const char *label,
					       bool retry, bool use_tools,
					       const struct sp_strv *only_tools, bool grace)
{
	struct runtime_observer_activity *activity = activity_open(t->context, label);
	struct model_turn_mixin_complete_model_turn_opts opts = { 0 };
	struct model_turn *turn;

	if (!activity)
		return NULL;

	opts.on_token = activity->tick;
	opts.on_token_ctx = activity->tick_ctx;
	opts.only_tools = only_tools;
	opts.grace = grace;

	if (retry)
		turn = model_turn_mixin_complete_with_retry(t->self, t->context, use_tools, &opts);
	else
		turn = model_turn_mixin_complete_model_turn(t->self, t->context, use_tools, &opts);

	activity_close(t->context, activity);

	return turn;
}

/**
 * @brief Every offered tool but the standard's own.
 *
 * @param context  Task whose tools are read.
 * @return The names.
 */

static struct sp_strv *tools_except_standard(const struct agent_context *context)
{
	struct sp_strv *names = sp_strv_new();
	size_t i;

	for (i = 0; context->tools && i < context->tools->len; i++) {
		const struct tool_definition *tool =
			SP_VEC_AT(struct tool_definition, context->tools, i);

		if (!sp_startswith(tool->name, "standard."))
			sp_strv_push(names, tool->name);
	}

	return names;
}

/**
 * @brief The offered tools that open a file.
 *
 * @param context  Task whose tools are read.
 * @return The names.
 */

static struct sp_strv *file_reading_tools(const struct agent_context *context)
{
	struct sp_strv *names = sp_strv_new();
	size_t i;

	for (i = 0; context->tools && i < context->tools->len; i++) {
		const struct tool_definition *tool =
			SP_VEC_AT(struct tool_definition, context->tools, i);

		if (sp_set_has(file_read_tools(), tool->name))
			sp_strv_push(names, tool->name);
	}

	return names;
}

/**
 * @brief The labels of a work order's unfinished sections.
 *
 * @param missing  The sections, a list of dicts.
 * @param ordered  Receives them in order, as a list; may be NULL.
 * @return The labels as a set.
 */

static struct sp_set *section_labels(const sp_val *missing, sp_val **ordered)
{
	struct sp_set *labels = sp_set_new();
	sp_val *list = spv_list();
	size_t i;

	for (i = 0; missing && i < spv_len(missing); i++) {
		sp_val *label = spv_get(spv_at(missing, (int64_t)i), "label");

		sp_set_add(labels, spv_str_or(label, ""));
		spv_append(list, label);
	}

	if (ordered)
		*ordered = list;

	return labels;
}

/**
 * @brief Tells whether a set is a proper subset of another.
 *
 * @param a  Candidate subset.
 * @param b  Candidate superset.
 * @return true when every member of a is in b and b has more.
 */

static bool proper_subset(const struct sp_set *a, const struct sp_set *b)
{
	return sp_set_issubset(a, b) && sp_set_len(a) < sp_set_len(b);
}

/**
 * @brief The keys of up to four requirements, joined by ", ".
 *
 * @param found  struct requirement *.
 * @return The joined keys.
 */

static char *requirement_keys(const struct sp_vec *found)
{
	struct sp_strv *keys = sp_strv_new();
	size_t i;

	for (i = 0; found && i < found->len && i < 4; i++)
		sp_strv_push(keys, SP_VEC_AT(struct requirement, found, i)->key);

	return sp_join(", ", keys);
}

/**
 * @brief The text the user is asking about this turn.
 *
 * @param context  Task to read.
 * @return The operator's last request.
 */

static const char *asked(const struct agent_context *context)
{
	return agent_notes_asked(context->conversation);
}

/**
 * @brief Sends a turn back to a build it broke, as the round budget closes.
 *
 * @param t           The turn.
 * @param round_limit The live round bound; raised by two rounds on a redirect.
 * @param round_index Current round.
 * @param only_tools  Receives the writing tools on a redirect.
 * @param redirected  Receives whether the turn was sent back.
 * @return 0, or -1 with a pending error.
 */

static int build_gate_at_budget(struct legacy_turn *t, int64_t *round_limit, int64_t round_index,
				struct sp_strv **only_tools, bool *redirected)
{
	struct agent_context *context = t->context;
	const char *broken, *output;
	char *demand;

	*redirected = false;

	if (agent_verification_project_build_gap(context, t->tool_log, &broken, &output))
		return -1;

	if (sp_empty(broken))
		return 0;

	t->build_reprompts++;
	*round_limit = round_index + 3;
	*redirected = true;

	/*
	 * The same command failing the same way again is a plan to reconsider,
	 * not a build to retry.
	 */

	demand = project_build_demand(broken, output, t->last_build_output);

	if (t->phase && t->phase->engaged &&
	    work_phase_ledger_validation_exhausted(t->phase, broken)) {
		const char *evidence = sp_empty(output)
			? broken
			: sp_cpslice(sp_strv_at(sp_splitlines(output, false), 0), 0, 200);

		work_phase_ledger_invalidate(t->phase,
					     "the project's own verification keeps failing the same way",
					     "", evidence);

		if (sp_err())
			return -1;

		demand = sp_cat(demand,
				"\n\nThis command has now failed unchanged "
				"more than once. Stop patching against the "
				"current plan: read the failure, then record "
				"what it actually shows with plan_change, "
				"naming the item it replaces.", NULL);
	}

	if (say(context, demand))
		return -1;

	t->last_build_output = output;
	*only_tools = agent_notes_write_round_tools(context);

	return notice(context, "project_build_failed",
		      spv_dict_of("command", spv_str(broken), "retry",
				  spv_int(t->build_reprompts), NULL));
}

/**
 * @brief Builds the envelope of a tool that raised instead of returning.
 *
 * @param call  The call.
 * @param exc   What it raised.
 * @return The failed envelope.
 */

static struct tool_result_envelope *failed_envelope(const struct model_tool_call *call,
						    const struct caught *exc)
{
	struct tool_result_envelope *envelope = tool_result_envelope_new();
	bool cancelled = caught_is(exc, &OperationCancelled);
	char *text = sp_fmt("ERROR: tool '%s' failed: %s", call->name, exc->message);
	const char *summary = sp_cpslice(exc->message, 0, 240);

	envelope->tool_call_id = call->id;
	envelope->action_id = tracing_new_action_id(call->name);
	envelope->tool_name = call->name;
	envelope->success = false;
	envelope->status = cancelled ? TOOL_RESULT_STATUS_CANCELLED : TOOL_RESULT_STATUS_FAILED;
	envelope->text = text;
	envelope->model_content = text;
	envelope->category = "other";
	envelope->duration_seconds = 0.0;
	envelope->output_bytes = (int64_t)strlen(text);
	envelope->error_category = cancelled ? failure_kind_str(FAILURE_KIND_INTERRUPTED)
					     : exc->type->name;
	envelope->error_summary = sp_empty(summary) ? exc->type->name : summary;

	return envelope;
}

/**
 * @brief The paths the policy's ledgers and the envelope say were read.
 *
 * @param policy    The turn's policy, or NULL.
 * @param envelope  The call's result.
 * @return The paths.
 */

static struct sp_strv *implementation_paths(struct standard_answer_policy *policy,
					    const struct tool_result_envelope *envelope)
{
	struct sp_set *paths = sp_set_new();

	if (policy) {
		sp_set_update(paths, policy->code->files);
		sp_set_update(paths, code_evidence_ledger_files(policy->code_evidence));
	}

	sp_set_update(paths, sp_set_from_strv(envelope->read_paths));

	return sp_set_items(paths);
}

/**
 * @brief The sections and source handles the turn has retrieved so far.
 *
 * @param policy   The turn's policy, or NULL.
 * @param context  The task.
 * @return The keys; empty without a policy.
 */

static struct sp_strv *authority_keys(struct standard_answer_policy *policy,
				      const struct agent_context *context)
{
	struct sp_set *keys = sp_set_new();

	if (policy) {
		sp_set_update(keys, policy->clauses->sections);

		if (context->standard_source_ids_used)
			sp_set_update(keys, context->standard_source_ids_used);
	}

	return sp_set_items(keys);
}

/**
 * @brief Runs one tool call of the round and records everything it observed.
 *
 * @param t            The turn.
 * @param call         The call.
 * @param seen         Result digests delivered this turn.
 * @param round_env    Receives the call's envelope.
 * @param blocks       Receives the call's result block.
 * @param repeats      Repeated actions this turn, updated.
 * @param refusals     Refusals this turn, updated.
 * @param plan_reset   Set when an accepted plan resets the nudge clock.
 * @param observation  Receives the progress monitor's observation.
 * @param envelope_out Receives the final envelope.
 * @return 0, or -1 with a pending error.
 */

static int run_call(struct legacy_turn *t, const struct model_tool_call *call, struct sp_map *seen,
		    struct sp_vec *round_env, struct sp_vec *blocks, int64_t *repeats,
		    int64_t *refusals, bool *plan_reset, struct progress_observation **observation,
		    struct tool_result_envelope **envelope_out)
{
	struct agent_context *context = t->context;
	struct standard_answer_policy *policy = t->policy;
	struct work_phase_ledger *phase = t->phase;
	sp_val *arguments = spv_copy(call->arguments ? call->arguments : spv_dict());
	bool command = sp_set_has(tool_registry_command_tools(), call->name);
	bool mutating = sp_strv_contains(agent_notes_write_tools(), call->name);
	struct progress_monitor_observe_action_opts observe = PROGRESS_MONITOR_OBSERVE_ACTION_DEFAULTS;
	struct runtime_observer_activity *activity;
	struct tool_result_envelope *envelope = NULL;
	struct verification_evidence *evidence;
	struct sp_strv *produced;
	int64_t generation_before, same;
	const char *result;
	char *arguments_json;

	if (context->budget_manager) {
		if (budget_manager_consume(context->budget_manager, BUDGET_KIND_TOOL_CALLS, 1, false))
			return -1;

		if (command && budget_manager_ensure_available(context->budget_manager,
							       BUDGET_KIND_COMMAND_EXECUTIONS, 1))
			return -1;
	}

	if (recording_mixin_persist_session(
		    context, SESSION_EVENT_TYPE_TOOL_ACTION_STARTED,
		    spv_dict_of("tool_call_id", spv_str(call->id), "tool_name", spv_str(call->name),
				"mutating", spv_bool(mutating), NULL),
		    in_flight_operation_new("tool", call->id, call->name, mutating), NULL))
		return -1;

	/*
	 * A tool that raises instead of returning is still a result the model
	 * must see, so the exception becomes an envelope. It runs behind the
	 * same indicator as a model call: the operator is waiting the same way.
	 */

	activity = activity_open(context, agent_notes_tool_activity(call->name));

	if (activity) {
		envelope = context->tool_executor(context->tool_executor_ctx, context, call->id,
						  call->name, arguments, t->cache);
		activity_close(context, activity);
	}

	if (!envelope) {
		struct caught exc;
		char *text;

		if (!sp_err_is(&Exception))
			return -1;

		exc = catch_error();
		envelope = failed_envelope(call, &exc);
		text = sp_fmt("ERROR: tool '%s' failed: %s", call->name, exc.message);

		if (notice(context, "tool_exception",
			   spv_dict_of("tool_name", spv_str(call->name), "error_summary",
				       spv_str(text), NULL)))
			return -1;
	}

	generation_before = context->working_state->mutation_generation;

	if (recording_mixin_record_tool_result(context, envelope))
		return -1;

	if (policy && sp_strv_contains(standard_answer_policy_standard_tools(), call->name)) {
		standard_answer_policy_observe_tool_result(policy, call->name,
							   envelope->model_content, NULL,
							   envelope->text);

		if (sp_err())
			return -1;
	}

	/* Every call, for the record of which source files the turn read. */

	if (policy) {
		standard_answer_policy_observe_code_read(policy, call->name, call->arguments,
							 envelope->model_content);

		if (sp_err())
			return -1;
	}

	/* An accepted plan is progress of the same kind as a write. */

	if (sp_streq(call->name, AGENT_NOTES_PLAN_TOOL) && envelope->success && phase &&
	    work_phase_ledger_has_plan(phase))
		*plan_reset = true;

	if (phase && phase->engaged) {
		/*
		 * Three ledgers, because one file can reach the model three ways:
		 * named in a call's arguments, reported read by the command
		 * boundary, or printed line by line by a recursive grep.
		 */

		work_phase_ledger_observe_call(
			phase, authority_keys(policy, context),
			policy ? (int64_t)policy->claim_evidence->units->len : 0,
			implementation_paths(policy, envelope));

		if (envelope->mutation)
			work_phase_ledger_note_write(phase, envelope->affected_paths);

		if (sp_err())
			return -1;
	}

	if (context->budget_manager && command && envelope->status != TOOL_RESULT_STATUS_CACHED) {
		if (budget_manager_consume(context->budget_manager, BUDGET_KIND_COMMAND_EXECUTIONS, 1,
					   false))
			return -1;
	}

	evidence = verification_policy_evidence_for_tool(context->verification_policy, envelope,
							 arguments, context->working_state, false);

	if (sp_err())
		return -1;

	if (evidence && recording_mixin_record_verification(context, evidence))
		return -1;

	/*
	 * Training capture is derived evidence: a failure there detaches the
	 * recorder and never disturbs the turn.
	 */

	if (context->training_recorder) {
		if (training_recorder_record_tool_result(
			    context->training_recorder, envelope, generation_before,
			    context->working_state->mutation_generation,
			    evidence ? spv_int(evidence->mutation_generation) : NULL)) {
			struct caught exc;

			if (!sp_err_is(&Exception))
				return -1;

			exc = catch_error();

			if (notice(context, "training_capture_error",
				   spv_dict_of("stage", spv_str("tool_result"), "error_category",
					       spv_str(exc.type->name), NULL)))
				return -1;

			context->training_recorder = NULL;
		}
	}

	sp_vec_push(round_env, envelope);
	result = sp_or(envelope->text, "");

	if (envelope->status == TOOL_RESULT_STATUS_CACHED)
		(*repeats)++;

	/*
	 * Repetition judged by what came back, not by what was asked: what
	 * tells a loop from progress is that the answer stopped changing.
	 */

	same = agent_notes_repeated_result(seen, envelope, still_visible, context);

	if (same >= AGENT_NOTES_REPEAT_NOTICE) {
		(*repeats)++;
		envelope = agent_notes_with_repeat_note(envelope, same);

		if (same == AGENT_NOTES_REPEAT_NOTICE &&
		    notice(context, "identical_result",
			   spv_dict_of("tool", spv_str(call->name), "count", spv_int(same), NULL)))
			return -1;
	}

	if (sp_set_has(agent_notes_refused(), tool_result_status_str(envelope->status))) {
		(*refusals)++;

		if (*refusals >= AGENT_NOTES_REFUSAL_NOTICE)
			envelope = agent_notes_with_refusal_note(envelope, *refusals);
	}

	/*
	 * The log is the short form the nudges quote back at the model; the
	 * trajectory keeps the fuller record.
	 */

	arguments_json = sp_json_dumps_ex(arguments, SP_JSON_UNICODE, -1);

	if (!arguments_json)
		return -1;

	sp_strv_push(t->tool_log, sp_fmt("%s %s\n%s", call->name, sp_cpslice(arguments_json, 0, 200),
					 sp_cpslice(result, 0, 400)));
	spv_append(t->trajectory,
		   spv_dict_of("tool", spv_str(call->name), "arguments", arguments, "result",
			       spv_str(sp_cpslice(result, 0, 4000)), "action_id",
			       spv_str(envelope->action_id), "status",
			       spv_str(tool_result_status_str(envelope->status)),
			       "result_reference",
			       envelope->result_reference ? spv_str(envelope->result_reference)
							  : NULL,
			       NULL));

	if (!sp_empty(envelope->result_reference))
		sp_set_add(context->result_references, envelope->result_reference);

	sp_vec_push(blocks, tool_result_block_new(call->id, envelope->model_content,
						  !envelope->success));

	/* A result already seen carries no evidence, whatever paths it names. */

	produced = sp_strv_copy(envelope->read_paths);
	sp_strv_extend(produced, envelope->affected_paths);
	observe.evidence = produced;
	observe.mutation = envelope->mutation;
	observe.fruitless = same >= AGENT_NOTES_REPEAT_NOTICE;
	*observation = progress_monitor_observe_action(context->progress_monitor, call->name,
						       arguments, &observe);

	if (!*observation)
		return -1;

	/* A cached result is already counted as a repeat above. */

	if ((*observation)->repeated && envelope->status != TOOL_RESULT_STATUS_CACHED) {
		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_REPEATED_ACTION_RECORDED, STATE_SOURCE_HARNESS,
			    spv_dict_of("action_id", spv_str(envelope->action_id), NULL)))
			return -1;
	}

	{
		struct sp_vec *snapshot = sp_vec_copy(context->conversation);
		struct conversation_message *results =
			conversation_message_new("user", sp_vec_copy(blocks), NULL);

		if (!results)
			return -1;

		sp_vec_push(snapshot, results);

		if (recording_mixin_persist_session(
			    context, SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED,
			    spv_dict_of("tool_call_id", spv_str(call->id), "action_id",
					spv_str(envelope->action_id), "status",
					spv_str(tool_result_status_str(envelope->status)),
					"result_reference",
					envelope->result_reference
						? spv_str(envelope->result_reference) : NULL,
					NULL),
			    NULL, snapshot))
			return -1;
	}

	*envelope_out = envelope;

	return 0;
}

/**
 * @brief Decides what a stalled turn is sent back to, if anything.
 *
 * In order: a broken build, a write request with nothing written, the
 * clauses the session established, the work order's unfinished sections,
 * and a turn that only searched. A turn none of them takes back is reported
 * and ends.
 *
 * @param t                The turn.
 * @param round_index      Current round.
 * @param make_reprompts   Write redirects so far, updated.
 * @param clause_reprompts Clause redirects so far, updated.
 * @param order_reprompts  Work-order redirects so far, updated.
 * @param read_reprompts   Read redirects so far, updated.
 * @param last_write       Round of the last write redirect, updated.
 * @param last_clause      Round of the last clause redirect, updated.
 * @param order_remaining  Labels the last work-order redirect named, updated.
 * @param only_tools       Receives the tools of the next round.
 * @param resumed          Receives whether the turn goes on.
 * @return 0, or -1 with a pending error.
 */

static int after_stall(struct legacy_turn *t, int64_t round_index, int64_t *make_reprompts,
		       int64_t *clause_reprompts, int64_t *order_reprompts, int64_t *read_reprompts,
		       int64_t *last_write, int64_t *last_clause, struct sp_set **order_remaining,
		       struct sp_strv **only_tools, bool *resumed)
{
	struct agent_context *context = t->context;
	const char *order, *broken, *output;
	struct sp_strv *carried;
	struct sp_set *labels;
	sp_val *missing, *ordered;
	bool wants;

	*resumed = false;

	if (agent_verification_work_order_gap(context, t->tool_log, t->cache, &order, &missing))
		return -1;

	/* A broken tree comes first: a stall passes through no other build gate. */

	if (t->build_reprompts < AGENT_RUNTIME_BUILD_REPROMPT_LIMIT &&
	    agent_notes_may_demand_write(context)) {
		if (agent_verification_project_build_gap(context, t->tool_log, &broken, &output))
			return -1;

		if (!sp_empty(broken)) {
			t->build_reprompts++;
			t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;
			progress_monitor_record_progress(context->progress_monitor, "build repair");

			if (say(context, project_build_demand(broken, output, t->last_build_output)))
				return -1;

			t->last_build_output = output;
			*only_tools = agent_notes_write_round_tools(context);

			if (notice(context, "project_build_failed",
				   spv_dict_of("command", spv_str(broken), "retry",
					       spv_int(t->build_reprompts), "after",
					       spv_str("stall"), NULL)))
				return -1;

			emit(context, EVENT_TYPE_RETRY,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_DETECTED,
				     .metadata = spv_dict_of(
					     "reason", spv_str("project_build_failed"), "retry",
					     spv_int(t->build_reprompts), "after", spv_str("stall"),
					     "arguments_recorded", spv_bool(false), NULL),
			     }));
			*resumed = true;

			return 0;
		}
	}

	/* ...and nothing was written: a turn that did edit is not told otherwise. */

	if (*make_reprompts < AGENT_RUNTIME_WRITE_REDIRECT_LIMIT &&
	    agent_notes_may_demand_write(context) && !t->did_modify &&
	    !agent_verification_changed_files(t->tool_log)->len) {
		wants = agent_notes_wants_write(context, asked(context));

		if (sp_err())
			return -1;

		if (wants) {
			(*make_reprompts)++;
			t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;
			progress_monitor_record_progress(context->progress_monitor,
							 "write redirect");

			if (say(context, agent_notes_write_demand(asked(context))))
				return -1;

			*only_tools = agent_notes_write_round_tools(context);
			*last_write = round_index;

			if (notice(context, "write_request_unanswered",
				   spv_dict_of("tool_calls", spv_int((int64_t)t->tool_log->len),
					       "after", spv_str("stall"), NULL)))
				return -1;

			emit(context, EVENT_TYPE_RETRY,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_DETECTED,
				     .metadata = spv_dict_of(
					     "reason", spv_str("write_request_unanswered"), "retry",
					     spv_int(*make_reprompts), "after", spv_str("stall"),
					     "tool_calls", spv_int((int64_t)t->tool_log->len), NULL),
			     }));
			*resumed = true;

			return 0;
		}
	}

	/* The clauses this session established, on the path that had no way of asking. */

	carried = agent_notes_carried_obligations(context, asked(context));

	if (*clause_reprompts < AGENT_RUNTIME_CLAUSE_REDIRECT_LIMIT && carried->len) {
		/*
		 * Everything the turn has said so far: at a stall there is no
		 * final answer yet, and judging an empty one flags every clause.
		 */

		const char *said = !sp_empty(t->response) ? t->response
							  : sp_join("\n", t->transcript);
		struct sp_strv *skipped = conformance_mode_unaddressed_clauses(said, carried);

		if (!skipped)
			return -1;

		if (skipped->len) {
			(*clause_reprompts)++;
			*last_clause = round_index;
			t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;
			progress_monitor_record_progress(context->progress_monitor,
							 "clause redirect");

			if (say(context, conformance_mode_clause_demand(skipped, carried)))
				return -1;

			*only_tools = tools_except_standard(context);

			if (notice(context, "clauses_unaddressed",
				   spv_dict_of("missing", spv_from_strv(skipped), "carried",
					       spv_int((int64_t)carried->len), "after",
					       spv_str("stall"), NULL)))
				return -1;

			*resumed = true;

			return 0;
		}
	}

	labels = section_labels(missing, &ordered);

	if (missing && spv_len(missing) &&
	    (!*order_remaining || proper_subset(labels, *order_remaining)) &&
	    *order_reprompts < AGENT_RUNTIME_ORDER_REDIRECT_LIMIT) {
		*order_remaining = labels;
		(*order_reprompts)++;
		t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;

		/*
		 * The loop that produced the stall is over: leaving the counter
		 * where it is would make the very next action stall again.
		 */

		progress_monitor_record_progress(context->progress_monitor, "work-order redirect");

		if (say(context, work_order_demand(missing)))
			return -1;

		if (notice(context, "work_order_sections_skipped",
			   spv_dict_of("sections", ordered, "after", spv_str("stall"), NULL)))
			return -1;

		*resumed = true;

		return 0;
	}

	/* A question answered from search results alone: offer only reading. */

	if (*read_reprompts < AGENT_RUNTIME_READ_REDIRECT_LIMIT &&
	    agent_runtime_retrieval_only(t->tool_log)) {
		(*read_reprompts)++;
		t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;
		progress_monitor_record_progress(context->progress_monitor, "read redirect");

		if (say(context, AGENT_RUNTIME_READ_DEMAND))
			return -1;

		*only_tools = file_reading_tools(context);

		if (notice(context, "retrieval_loop",
			   spv_dict_of("tool_calls", spv_int((int64_t)t->tool_log->len), NULL)))
			return -1;

		*resumed = true;

		return 0;
	}

	/*
	 * Nothing above took the turn back. Say what was true when the
	 * decision was made, since "stalled" alone cannot be diagnosed.
	 */

	{
		bool wrote = agent_verification_changed_files(t->tool_log)->len || t->did_modify;

		wants = agent_notes_wants_write(context, asked(context));

		if (sp_err())
			return -1;

		return notice(context, "stalled_without_redirect",
			      spv_dict_of("tool_calls", spv_int((int64_t)t->tool_log->len), "wrote",
					  spv_bool(wrote), "write_request", spv_bool(wants),
					  "redirects_spent",
					  spv_dict_of("write", spv_int(*make_reprompts), "build",
						      spv_int(t->build_reprompts), "order",
						      spv_int(*order_reprompts), NULL),
					  "asked", spv_str(sp_cpslice(asked(context), 0, 80)),
					  NULL));
	}
}

/**
 * @brief The legacy loop: model rounds and tool calls until the turn ends.
 *
 * Whatever it raises is turned into the turn's result by the caller.
 *
 * @param t  The turn.
 * @return 0 when the loop ended normally; -1 with a pending error.
 */

static int legacy_loop(struct legacy_turn *t)
{
	struct agent_context *context = t->context;
	struct standard_answer_policy *policy = t->policy;
	struct work_phase_ledger *phase = t->phase;
	struct sp_strv *tool_log = t->tool_log;
	int64_t investigate_rounds = 0, preamble_reprompts = 0, repeats = 0, make_reprompts = 0;
	int64_t refusals = 0, order_reprompts = 0, clause_reprompts = 0, read_reprompts = 0;
	int64_t validation_demands = 0, next_item_demands = 0, rounds_since_nudge = 0;
	int64_t last_write_redirect = -AGENT_RUNTIME_WRITE_REDIRECT_SPACING;
	int64_t last_clause_redirect = -AGENT_RUNTIME_WRITE_REDIRECT_SPACING;
	int64_t round_limit, round_index;
	bool scope_final = false, nudged = false, verify_reprompts = false;
	bool wrap_up_warned = false, landed = false;
	struct sp_set *order_remaining = NULL;
	struct sp_strv *only_tools = NULL;
	struct sp_map *seen_results = sp_map_new();
	struct sp_vec *round_envelopes = sp_vec_new();

	if (recording_mixin_start_task(context))
		return -1;

	if (cancellation_token_raise_if_cancelled(context->cancellation))
		return -1;

	/* A bound turn reads the standard before it reads anything else. */

	if (policy) {
		struct injection *opening = standard_answer_policy_opening(policy);

		if (sp_err())
			return -1;

		if (opening) {
			finalization_mixin_inject_evidence_call(t->self, context, policy, opening,
								t->cache, tool_log);

			if (sp_err())
				return -1;
		}
	}

	/*
	 * A resumed task continues from the round it reached. The bound is a
	 * variable: a turn that leaves the tree not compiling is granted a few
	 * rounds beyond the budget to make it build again.
	 */

	round_limit = context->max_model_rounds;
	round_index = context->working_state->current_round - 1;

	while (round_index + 1 < round_limit) {
		struct sp_strv *narrowed;
		struct model_turn *turn;
		struct sp_vec *calls, *result_blocks, *assistant_blocks, *names_called;
		struct conversation_message *message;
		bool budget_final, concluding, force_final, any_mutation;
		int64_t violations = 0;
		const char *action, *text;
		size_t i;

		if (sp_check_interrupt())
			return -1;

		round_index++;

		if (apply(context, STATE_EVENT_TYPE_ROUND_STARTED,
			  spv_dict_of("round_number", spv_int(round_index + 1), NULL)))
			return -1;

		/*
		 * The nudge to conclude costs exactly one more round. A round the
		 * sandbox refused outright is not a round the turn was given.
		 * round_envelopes still holds the previous round here.
		 */

		if (nudged && !agent_notes_round_was_all_refused(round_envelopes))
			rounds_since_nudge++;

		/*
		 * A budget stop and a turn told to wrap up both close the tool
		 * window; only the first is an exhausted budget. Judged against
		 * the live bound, not the original one.
		 */

		budget_final = (int64_t)tool_log->len >= context->max_tool_actions ||
			       round_index == round_limit - 1;
		concluding = rounds_since_nudge > 1;

		/*
		 * The budget is about to close the tool window. A turn that wrote
		 * and broke the build is repaired here, where the window closes,
		 * since it will never reach the answer boundary.
		 */

		if (budget_final && t->build_reprompts < AGENT_RUNTIME_BUILD_REPROMPT_LIMIT &&
		    agent_notes_may_demand_write(context) &&
		    agent_verification_changed_files(tool_log)->len) {
			bool redirected;

			if (build_gate_at_budget(t, &round_limit, round_index, &only_tools,
						 &redirected))
				return -1;

			if (redirected)
				budget_final = false;
		}

		/*
		 * A second attempt to change a file the user said not to change
		 * closes the tool window.
		 */

		for (i = 0; i < round_envelopes->len; i++) {
			const struct tool_result_envelope *envelope =
				SP_VEC_AT(struct tool_result_envelope, round_envelopes, i);
			int64_t count = spv_get_int(envelope->metadata, "read_only_violations", 0);

			if (count > violations)
				violations = count;
		}

		if (violations >= 2) {
			scope_final = true;

			if (notice(context, "read_only_violation",
				   spv_dict_of("attempts", spv_int(violations), NULL)))
				return -1;
		}

		force_final = budget_final || concluding || scope_final;

		if (force_final) {
			finalization_mixin_enter_finalizing(t->self, context,
							    budget_final  ? "budget"
							    : scope_final ? "read-only scope"
									  : "concluding",
							    true);

			if (sp_err())
				return -1;
		} else if (sp_streq(context->finalization->state, AGENT_FINALIZATION_FINALIZING)) {
			context->finalization->state = AGENT_FINALIZATION_INVESTIGATING;
		}

		if (budget_final && !t->budget_event_emitted) {
			bool commands = (int64_t)tool_log->len >= context->max_tool_actions;
			const char *budget_reason = commands ? "command_budget" : "round_budget";

			t->budget_event_emitted = true;
			t->reason = commands ? RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED
					     : RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED;

			if (apply(context, STATE_EVENT_TYPE_BUDGET_REACHED,
				  spv_dict_of("reason", spv_str(budget_reason), NULL)))
				return -1;

			emit(context, EVENT_TYPE_BUDGET_EXHAUSTED,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_EXHAUSTED,
				     .metadata = spv_dict_of(
					     "round", spv_int(round_index + 1), "tool_call_count",
					     spv_int((int64_t)tool_log->len), "max_tool_rounds",
					     spv_int(context->max_model_rounds), "max_commands",
					     spv_int(context->max_tool_actions), "reason",
					     spv_str(budget_reason), NULL),
			     }));
		}

		/* Said once, at four fifths of the wall-clock budget. */

		if (!wrap_up_warned && agent_notes_past_wall_fraction(context, 0.8)) {
			wrap_up_warned = true;

			if (say(context, "Time budget nearly spent. Stop starting new "
					 "investigation. Finish the change you are on, "
					 "verify it, and report -- or say plainly what is "
					 "left undone."))
				return -1;

			if (notice(context, "wall_time_wrap_up", NULL))
				return -1;
		}

		t->failure_stage = "model";

		/* Narrows exactly one round, and is cleared immediately. */

		narrowed = only_tools;
		only_tools = NULL;
		turn = complete_in_activity(t, round_index == 0 ? "Thinking…" : "Analyzing results…",
					    true, !force_final, narrowed, false);

		if (!turn)
			return -1;

		if (cancellation_token_raise_if_cancelled(context->cancellation))
			return -1;

		t->failure_stage = "turn_validation";

		action = agent_notes_validate_agent_turn(turn);

		if (!action)
			return -1;

		text = sp_strip(agent_notes_strip_fabrications(sp_or(turn->text, "")));
		calls = sp_vec_copy(turn->tool_calls);

		if (sp_streq(action, "refusal")) {
			t->reason = RUNTIME_TERMINAL_REASON_REFUSAL;
			t->response = !sp_empty(text) ? text : "The model declined this request.";

			break;
		}

		/*
		 * A call is executable only when the API returned it as one AND a
		 * tool was offered. Written out as text it is neither: the window
		 * closes and the answer is asked for, once.
		 */

		if ((force_final && calls->len) ||
		    (!calls->len && model_backend_textual_tool_call(turn->text))) {
			finalization_mixin_enter_finalizing(t->self, context,
							    "tool call written as text", false);

			if (sp_err())
				return -1;

			turn = finalization_mixin_finalized(t->self, context, turn);

			if (!turn) {
				if (sp_err())
					return -1;

				t->reason = RUNTIME_TERMINAL_REASON_STALLED;
				t->response = agent_finalization_finalization_failed_note(context);

				break;
			}

			text = sp_strip(agent_notes_strip_fabrications(sp_or(turn->text, "")));
			calls = sp_vec_new();
			force_final = true;
		}

		if (!calls->len) {
			struct completion_evaluation *verification_state;
			struct sp_strv *carried;
			bool native_mutation = false, unanswered;

			/*
			 * A turn that only narrates what it is about to do has not
			 * done it. Bounded, and never on the final round.
			 */

			if (!force_final && preamble_reprompts < 2 &&
			    agent_notes_looks_like_preamble(text)) {
				preamble_reprompts++;

				if (apply(context, STATE_EVENT_TYPE_RETRY_RECORDED,
					  spv_dict_of("reason",
						      spv_str("action_preamble_without_tool_call"),
						      NULL)))
					return -1;

				emit(context, EVENT_TYPE_RETRY,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .metadata = spv_dict_of(
						     "reason",
						     spv_str("action_preamble_without_tool_call"),
						     "retry", spv_int(preamble_reprompts), NULL),
				     }));
				model_turn_mixin_show_intermediate(context, t->transcript, text);

				if (echo(context, turn->text) ||
				    say(context, "Do it now — actually CALL the tool (bash, "
						 "read_file, edit_file, write_file). Don't just say "
						 "what you will do."))
					return -1;

				continue;
			}

			/*
			 * A turn that changed files and stopped without running
			 * anything gets exactly one demand to verify its own work.
			 */

			verification_state = verification_policy_evaluate_completion(
				context->verification_policy, context->working_state);

			if (!verification_state)
				return -1;

			for (i = 0; i < context->working_state->actions->len; i++) {
				const struct action_record *item = SP_VEC_AT(
					struct action_record, context->working_state->actions, i);

				if (sp_strv_contains(agent_notes_write_tools(), item->name) &&
				    sp_streq(action_status_str(item->status), "succeeded")) {
					native_mutation = true;

					break;
				}
			}

			/*
			 * The project's own suite runs before the demand to verify,
			 * because it answers the question that demand would ask.
			 * It is cached per generation.
			 */

			if (native_mutation &&
			    sp_set_has(agent_verification_needs_verification(),
				       completion_verification_status_str(verification_state->status))) {
				struct sp_vec *runs =
					agent_verification_project_build_runs(context, tool_log);

				if (!runs)
					return -1;

				if (agent_verification_record_project_verification(
					    context, context->project_commands, runs))
					return -1;

				verification_state = verification_policy_evaluate_completion(
					context->verification_policy, context->working_state);

				if (!verification_state)
					return -1;
			}

			if (!force_final && !verify_reprompts && native_mutation &&
			    (verification_state->status == COMPLETION_VERIFICATION_STATUS_UNVERIFIED ||
			     verification_state->status ==
				     COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED ||
			     verification_state->status == COMPLETION_VERIFICATION_STATUS_FAILED)) {
				int64_t changed;
				char *demand;

				verify_reprompts = true;

				if (apply(context, STATE_EVENT_TYPE_VERIFICATION_REPROMPT_RECORDED,
					  spv_dict_of("reason", spv_str("unverified_change"), NULL)) ||
				    apply(context, STATE_EVENT_TYPE_RETRY_RECORDED,
					  spv_dict_of("reason", spv_str("unverified_change"), NULL)))
					return -1;

				t->verification_action_id = tracing_new_action_id("verification_nudge");
				changed = (int64_t)agent_verification_changed_files(tool_log)->len;

				emit(context, EVENT_TYPE_VERIFICATION_STARTED,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_STARTED,
					     .action_id = t->verification_action_id,
					     .metadata = spv_dict_of(
						     "kind", spv_str("verification_nudge"),
						     "changed_file_count", spv_int(changed), NULL),
				     }));
				emit(context, EVENT_TYPE_RETRY,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .action_id = t->verification_action_id,
					     .metadata = spv_dict_of(
						     "reason", spv_str("unverified_change"),
						     "retry", spv_int(1), NULL),
				     }));
				model_turn_mixin_show_intermediate(context, t->transcript, text);
				demand = agent_verification_verify_demand(tool_log);

				if (!demand || echo(context, turn->text) || say(context, demand))
					return -1;

				if (notice(context, "verification_nudge",
					   spv_dict_of("changed_file_count",
						       spv_int((int64_t)agent_verification_changed_files(
							       tool_log)->len),
						       NULL)))
					return -1;

				continue;
			}

			/*
			 * About to answer a bound normative question having looked
			 * at nothing: one deterministic retrieval, once per turn.
			 */

			if (policy) {
				struct injection *injected =
					standard_answer_policy_answer_boundary(policy, text);
				bool ran;

				if (sp_err())
					return -1;

				if (injected) {
					ran = finalization_mixin_inject_evidence_call(
						t->self, context, policy, injected, t->cache, tool_log);

					if (sp_err())
						return -1;

					if (ran)
						continue;
				}
			}

			/*
			 * The project's own build and tests, on a turn that wrote.
			 * Not gated on the budget: a round budget says "stop
			 * investigating", not "leave the tree broken".
			 */

			if (t->build_reprompts < AGENT_RUNTIME_BUILD_REPROMPT_LIMIT &&
			    agent_notes_may_demand_write(context)) {
				const char *broken, *output;

				if (agent_verification_project_build_gap(context, tool_log, &broken,
									 &output))
					return -1;

				if (!sp_empty(broken)) {
					t->build_reprompts++;

					if (round_index + 1 >= round_limit)
						round_limit = round_index + 3;

					model_turn_mixin_show_intermediate(context, t->transcript, text);

					if (echo(context, turn->text) ||
					    say(context, project_build_demand(broken, output,
									      t->last_build_output)))
						return -1;

					t->last_build_output = output;
					only_tools = agent_notes_write_round_tools(context);

					if (notice(context, "project_build_failed",
						   spv_dict_of("command", spv_str(broken), "retry",
							       spv_int(t->build_reprompts), NULL)))
						return -1;

					emit(context, EVENT_TYPE_RETRY,
					     SP_TEMP(struct trace_fields, {
						     .status = EVENT_STATUS_DETECTED,
						     .metadata = spv_dict_of(
							     "reason", spv_str("project_build_failed"),
							     "retry", spv_int(t->build_reprompts),
							     "arguments_recorded", spv_bool(false),
							     NULL),
					     }));

					/* Keep what it just said, in case the extra round says nothing. */

					t->response = text;

					continue;
				}
			}

			/*
			 * Every clause this session established, accounted for --
			 * spaced like the write ask, and only for a turn that was
			 * asked to change the code.
			 */

			carried = agent_notes_carried_obligations(context, asked(context));

			if (clause_reprompts < AGENT_RUNTIME_CLAUSE_REDIRECT_LIMIT &&
			    round_index - last_clause_redirect >= AGENT_RUNTIME_WRITE_REDIRECT_SPACING &&
			    carried->len) {
				struct sp_strv *skipped =
					conformance_mode_unaddressed_clauses(text, carried);

				if (!skipped)
					return -1;

				if (skipped->len) {
					clause_reprompts++;
					last_clause_redirect = round_index;

					/* What it needs here is the code, not the rulebook. */

					only_tools = tools_except_standard(context);

					if (round_index + 1 >= round_limit)
						round_limit = round_index + 3;

					model_turn_mixin_show_intermediate(context, t->transcript, text);

					if (echo(context, turn->text) ||
					    say(context, conformance_mode_clause_demand(skipped, carried)))
						return -1;

					if (notice(context, "clauses_unaddressed",
						   spv_dict_of("missing",
							       spv_from_strv(sp_strv_slice(skipped,
											   0, 8)),
							       "carried",
							       spv_int((int64_t)carried->len), NULL)))
						return -1;

					t->response = text;

					continue;
				}
			}

			/*
			 * A work order with sections the turn never wrote to. Gated
			 * on the budget, not on the nudge, and redirected while the
			 * failing set keeps shrinking.
			 */

			if (!budget_final && order_reprompts < AGENT_RUNTIME_ORDER_REDIRECT_LIMIT) {
				const char *order;
				struct sp_set *labels;
				sp_val *missing, *ordered;

				if (agent_verification_work_order_gap(context, tool_log, t->cache,
								      &order, &missing))
					return -1;

				labels = section_labels(missing, &ordered);

				if (missing && spv_len(missing) &&
				    (!order_remaining || proper_subset(labels, order_remaining))) {
					order_remaining = labels;
					order_reprompts++;

					model_turn_mixin_show_intermediate(context, t->transcript, text);

					if (echo(context, turn->text) ||
					    say(context, work_order_demand(missing)))
						return -1;

					if (notice(context, "work_order_sections_skipped",
						   spv_dict_of("sections", ordered, NULL)))
						return -1;

					t->response = text;

					continue;
				}
			}

			/*
			 * A writing request answered with an empty diff. It outlives
			 * the round budget and the nudge: on a write request the
			 * nudge itself says the turn is not finished until a file
			 * changes. The conclusion is kept either way.
			 */

			unanswered = false;

			if (make_reprompts < AGENT_RUNTIME_WRITE_REDIRECT_LIMIT &&
			    agent_notes_may_demand_write(context) &&
			    round_index - last_write_redirect >= AGENT_RUNTIME_WRITE_REDIRECT_SPACING) {
				const char *question = asked(context);
				bool wants = agent_notes_wants_write(context, asked(context));

				if (sp_err())
					return -1;

				unanswered = agent_verification_asked_to_write_and_did_not(
					question, tool_log, t->did_modify, spv_bool(wants));
			}

			if (unanswered) {
				make_reprompts++;

				/*
				 * Reopen the tool window: a demand for an edit in a
				 * round that offers no tool reads as the model refusing.
				 */

				nudged = false;
				rounds_since_nudge = 0;
				investigate_rounds = 0;

				if (round_index + 1 >= round_limit)
					round_limit = round_index + 3;

				model_turn_mixin_show_intermediate(context, t->transcript, text);

				if (echo(context, turn->text) ||
				    say(context, agent_notes_write_demand(asked(context))))
					return -1;

				/* The demand is a request; the tool list is not. */

				only_tools = agent_notes_write_round_tools(context);
				last_write_redirect = round_index;

				if (notice(context, "write_request_unanswered",
					   spv_dict_of("tool_calls", spv_int((int64_t)tool_log->len),
						       NULL)))
					return -1;

				emit(context, EVENT_TYPE_RETRY,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .metadata = spv_dict_of(
						     "reason", spv_str("write_request_unanswered"),
						     "retry", spv_int(make_reprompts), "tool_calls",
						     spv_int((int64_t)tool_log->len), NULL),
				     }));
				t->response = text;

				continue;
			}

			/*
			 * An announcement is the model's own words, so the request
			 * decides whether it may be held to it.
			 */

			if (!force_final && !make_reprompts && agent_notes_may_demand_write(context) &&
			    agent_notes_announced_but_unmade_change(text, tool_log, t->did_modify)) {
				make_reprompts++;

				model_turn_mixin_show_intermediate(context, t->transcript, text);

				if (echo(context, turn->text) ||
				    say(context, agent_notes_make_it_demand(text)))
					return -1;

				if (notice(context, "announced_change_not_made",
					   spv_dict_of("tool_calls", spv_int((int64_t)tool_log->len),
						       NULL)))
					return -1;

				emit(context, EVENT_TYPE_RETRY,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .metadata = spv_dict_of(
						     "reason", spv_str("announced_change_not_made"),
						     "retry", spv_int(1), NULL),
				     }));
				t->response = text;

				continue;
			}

			t->response = text;

			break;
		}

		model_turn_mixin_show_intermediate(context, t->transcript, text);

		assistant_blocks = sp_vec_new();
		sp_vec_push(assistant_blocks, text_block_new(turn->text));

		for (i = 0; i < calls->len; i++) {
			const struct model_tool_call *call =
				SP_VEC_AT(struct model_tool_call, calls, i);

			sp_vec_push(assistant_blocks,
				    tool_use_block_new(call->id, call->name, call->arguments));
		}

		message = conversation_message_new("assistant", assistant_blocks, NULL);

		if (!message)
			return -1;

		sp_vec_push(context->conversation, message);

		result_blocks = sp_vec_new();
		round_envelopes = sp_vec_new();

		t->failure_stage = "tool";

		for (i = 0; i < calls->len; i++) {
			const struct model_tool_call *call =
				SP_VEC_AT(struct model_tool_call, calls, i);
			struct progress_observation *observation = NULL;
			struct tool_result_envelope *envelope = NULL;
			bool plan_reset = false;

			if (sp_check_interrupt())
				return -1;

			if (cancellation_token_is_cancelled(context->cancellation))
				if (cancel_pending(context, result_blocks, calls, i))
					return -1;

			if (run_call(t, call, seen_results, round_envelopes, result_blocks, &repeats,
				     &refusals, &plan_reset, &observation, &envelope))
				return -1;

			if (plan_reset) {
				nudged = false;
				rounds_since_nudge = 0;
				investigate_rounds = 0;
			}

			if (cancellation_token_is_cancelled(context->cancellation))
				if (cancel_pending(context, result_blocks, calls, i + 1))
					return -1;

			if (observation->stalled) {
				t->reason = RUNTIME_TERMINAL_REASON_STALLED;

				emit(context, EVENT_TYPE_STALLED_DETECTED,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .action_id = envelope->action_id,
					     .metadata = spv_dict_of(
						     "repeat_count",
						     spv_int(observation->consecutive_without_progress),
						     "arguments_recorded", spv_bool(false), NULL),
				     }));
			}

			/*
			 * The router says when a repetition has become terminal: it
			 * told the model once, and the model asked again.
			 */

			if (spv_truthy(spv_get(envelope->metadata, "terminal_repeat"))) {
				sp_val *suppressed = spv_has(envelope->metadata, "repeat_count")
							     ? spv_get(envelope->metadata, "repeat_count")
							     : spv_int(0);
				sp_val *kind = spv_has(envelope->metadata, "repeat_kind")
						       ? spv_get(envelope->metadata, "repeat_kind")
						       : spv_str("repeated_action");

				t->reason = RUNTIME_TERMINAL_REASON_STALLED;

				emit(context, EVENT_TYPE_STALLED_DETECTED,
				     SP_TEMP(struct trace_fields, {
					     .status = EVENT_STATUS_DETECTED,
					     .action_id = envelope->action_id,
					     .metadata = spv_dict_of(
						     "kind", kind, "tool_name",
						     spv_str(envelope->tool_name), "repeat_count",
						     suppressed, "arguments_recorded", spv_bool(false),
						     NULL),
				     }));
			}
		}

		if (append_results(context, result_blocks))
			return -1;

		/* One round of retrieval is over: did it establish anything new? */

		if (policy) {
			standard_answer_policy_close_round(policy, round_index + 1);

			if (sp_err())
				return -1;
		}

		if (t->reason == RUNTIME_TERMINAL_REASON_STALLED) {
			bool resumed;

			if (after_stall(t, round_index, &make_reprompts, &clause_reprompts,
					&order_reprompts, &read_reprompts, &last_write_redirect,
					&last_clause_redirect, &order_remaining, &only_tools, &resumed))
				return -1;

			if (resumed)
				continue;

			break;
		}

		names_called = calls;
		any_mutation = false;

		for (i = 0; i < round_envelopes->len; i++) {
			if (SP_VEC_AT(struct tool_result_envelope, round_envelopes, i)->mutation)
				any_mutation = true;
		}

		if (any_mutation) {
			t->did_modify = true;

			/*
			 * A turn that is writing is not the failure the nudge
			 * stops, and its clock must not keep running.
			 */

			nudged = false;
			rounds_since_nudge = 0;
			investigate_rounds = 0;
		} else if (names_called->len) {
			investigate_rounds++;
		}

		/*
		 * Exploration that has stopped paying: a few barren calls in a
		 * row, and the turn is asked to say what it has.
		 */

		if (phase && phase->engaged && work_phase_ledger_repeating(phase)) {
			enum phase reached = work_phase_ledger_force_synthesis(phase);
			const char *where = !sp_empty(context->project_root)
				? sp_fmt(" The code this session is about is under "
					 "%s; a path outside it is "
					 "not the implementation you were asked about.",
					 context->project_root)
				: "";

			if (say(context,
				sp_cat("The last few calls added no requirement and "
				       "opened no file that was not already read. Stop "
				       "searching. State what you have established so "
				       "far on both sides -- what the source requires "
				       "and what the code does -- and then either record "
				       "the plan with plan_change, or name the one thing "
				       "you still need and go straight to it.",
				       where, agent_notes_turn_evidence(tool_log), NULL)))
				return -1;

			emit(context, EVENT_TYPE_RETRY,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_DETECTED,
				     .metadata = spv_dict_of(
					     "reason", spv_str("exploration_without_evidence"),
					     "phase", spv_str(phase_str(reached)), "retry",
					     spv_int(phase->syntheses_forced), NULL),
			     }));

			if (notice(context, "exploration_without_evidence",
				   spv_dict_of("phase", spv_str(phase_str(reached)), "forced",
					       spv_int(phase->syntheses_forced), NULL)))
				return -1;
		}

		/* Source changed, proof still owed: steer to the planned validation. */

		if (phase && phase->engaged && !force_final) {
			struct sp_vec *owed = work_phase_ledger_awaiting_validation(phase);
			const char *broken, *output;

			if (agent_verification_project_build_gap(context, tool_log, &broken, &output))
				return -1;

			if (!sp_empty(broken) && owed->len && validation_demands < 2) {
				validation_demands++;

				if (say(context,
					sp_cat(sp_fmt("The project does not build after this "
						      "change, so nothing it was meant to prove is "
						      "proved: `%s` fails. Go back to "
						      "the work item that broke it and repair it "
						      "before anything else -- ",
						      sp_cpslice(broken, 0, 90)),
					       requirement_keys(owed),
					       ". Do not open new ground while the build "
					       "is down.", NULL)))
					return -1;

				only_tools = agent_notes_write_round_tools(context);

				if (notice(context, "build_broken_work_item",
					   spv_dict_of("command", spv_str(sp_cpslice(broken, 0, 60)),
						       "requirements", spv_int((int64_t)owed->len),
						       NULL)))
					return -1;
			} else if (owed->len && sp_empty(broken) && validation_demands < 2) {
				validation_demands++;

				if (say(context,
					sp_cat("The source is changed and the validation you "
					       "planned for it does not exist yet: ",
					       requirement_keys(owed),
					       ". Write that test now, in the project's own "
					       "test files, following the fixtures, helpers "
					       "and registration the neighbouring tests "
					       "use. Then run the project's build and "
					       "tests. Do not start new investigation "
					       "until the change you already made is "
					       "proved.", NULL)))
					return -1;

				only_tools = agent_notes_write_round_tools(context);

				if (notice(context, "validation_owed",
					   spv_dict_of("requirements", spv_int((int64_t)owed->len),
						       NULL)))
					return -1;
			}
		}

		/* One change is finished and others are still open: point at the next. */

		if (phase && phase->engaged && !force_final &&
		    !work_phase_ledger_contract_closed(phase) && phase->work_items &&
		    phase->work_items->len && !work_phase_ledger_open_work_items(phase)->len &&
		    next_item_demands < 2) {
			struct sp_vec *pending = work_phase_ledger_next_open_requirements(phase);

			if (pending->len) {
				next_item_demands++;

				if (say(context,
					sp_cat("That change is made, built and proved. It is "
					       "finished -- do not revisit it. ",
					       sp_fmt("%lld requirement(s) carried into "
						      "this turn are still open and nothing has "
						      "been planned for them: ",
						      (long long)pending->len),
					       requirement_keys(pending),
					       ". Take the next one: read what the code "
					       "does about it, then plan that change on "
					       "its own.", NULL)))
					return -1;

				if (notice(context, "next_work_item",
					   spv_dict_of("open", spv_int((int64_t)pending->len), NULL)))
					return -1;
			}
		}

		/* The contract is closed and validated: nothing is left to establish. */

		if (phase && phase->engaged && work_phase_ledger_contract_closed(phase) && !landed &&
		    !force_final) {
			landed = true;

			if (say(context, "Every requirement carried into this turn now has "
					 "a disposition, nothing is left open, and the "
					 "changes are covered by validation that ran. "
					 "There is nothing further to establish. Report "
					 "what was done and stop."))
				return -1;

			if (notice(context, "contract_closed", NULL))
				return -1;
		}

		/* Both halves in hand, nothing planned, and the reading goes on. */

		if (phase && work_phase_ledger_owes_a_plan(phase, WORK_PHASE_PLAN_PATIENCE)) {
			if (say(context, "You have now read both the requirements and the "
					 "implementation. Before any file changes, record "
					 "the plan with plan_change: one entry per "
					 "requirement you intend to satisfy, each naming "
					 "the provision and where you read it, what the "
					 "code does now and in which file, the gap, the "
					 "change you intend, and the test that will prove "
					 "it. The tools that modify files stay refused "
					 "until one entry is accepted."))
				return -1;

			emit(context, EVENT_TYPE_RETRY,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_DETECTED,
				     .metadata = spv_dict_of("reason", spv_str("plan_owed"), "retry",
							     spv_int(phase->plan_demands), NULL),
			     }));

			if (notice(context, "plan_owed",
				   spv_dict_of("demand", spv_int(phase->plan_demands), NULL)))
				return -1;

			/* The last time of asking: narrow the round to the plan tool. */

			if (work_phase_ledger_plan_demand_ignored(phase))
				only_tools = sp_strv_of(AGENT_NOTES_PLAN_TOOL, NULL);
		}

		/*
		 * Reading forever without changing anything: a round that only
		 * investigates counts towards a single nudge to conclude, after a
		 * fraction of the round budget.
		 */

		if (!t->did_modify && !nudged && !force_final &&
		    (repeats >= 2 ||
		     investigate_rounds >= agent_notes_investigation_ceiling(round_limit))) {
			const char *question, *demand = NULL;
			bool write;

			nudged = true;
			question = asked(context);
			write = agent_notes_wants_write(context, question);

			if (sp_err())
				return -1;

			if (write)
				demand = agent_notes_gated_conclude_demand(phase);

			if (!demand)
				demand = agent_notes_conclude_demand(question, spv_bool(write));

			if (say(context, sp_cat(demand, agent_notes_turn_evidence(tool_log), NULL)))
				return -1;

			emit(context, EVENT_TYPE_RETRY,
			     SP_TEMP(struct trace_fields, {
				     .status = EVENT_STATUS_DETECTED,
				     .metadata = spv_dict_of(
					     "reason", spv_str("investigation_nudge"), "retry",
					     spv_int(1), "investigate_rounds",
					     spv_int(investigate_rounds), NULL),
			     }));

			if (notice(context, "investigation_nudge",
				   spv_dict_of("investigate_rounds", spv_int(investigate_rounds),
					       "repeated_actions", spv_int(repeats), NULL)))
				return -1;
		}
	}

	/*
	 * The loop can run out of rounds with work done but nothing said. One
	 * tool-free turn turns that into an answer for the user.
	 */

	if (sp_empty(t->response) && (t->transcript->len || tool_log->len)) {
		struct runtime_observer_activity *activity;
		struct model_turn_mixin_complete_model_turn_opts opts = { 0 };
		struct model_turn *final_turn = NULL;

		if (say(context, sp_cat("Now summarize your findings and give the final answer / fix. "
					"No tool is available for this turn: do not call or write one.",
					agent_notes_turn_evidence(tool_log), NULL)))
			return -1;

		finalization_mixin_enter_finalizing(t->self, context, "rounds exhausted", false);

		if (sp_err())
			return -1;

		t->failure_stage = "model";
		activity = activity_open(context, "Concluding…");

		if (!activity)
			return -1;

		opts.on_token = activity->tick;
		opts.on_token_ctx = activity->tick_ctx;

		{
			struct model_turn *completed =
				model_turn_mixin_complete_with_retry(t->self, context, false, &opts);

			if (completed)
				final_turn = finalization_mixin_finalized(t->self, context, completed);
		}

		activity_close(context, activity);

		if (sp_err())
			return -1;

		t->failure_stage = "turn_validation";

		if (!final_turn) {
			t->reason = RUNTIME_TERMINAL_REASON_STALLED;
			t->response = agent_finalization_finalization_failed_note(context);
		} else {
			if (!agent_notes_validate_agent_turn(final_turn))
				return -1;

			t->response = sp_strip(agent_notes_strip_fabrications(
				sp_or(final_turn->text, "")));
		}

		/* Even the conclusion can come back empty; the tool log is then all there is. */

		if (sp_empty(t->response)) {
			if (notice(context, "empty_final_synthesis",
				   spv_dict_of("tool_call_count", spv_int((int64_t)tool_log->len),
					       NULL)))
				return -1;

			t->response = agent_finalization_no_conclusion_note(tool_log);
		}
	}

	return 0;
}

/**
 * @brief Ends a turn a budget overran, with at most a repair and a summary.
 *
 * A tree left broken gets one round outside the budget with only the
 * writing tools, once; a turn that did work and said nothing gets one
 * tool-less call to say what it did. Both are courtesies: their failure
 * never replaces the budget's own account of the turn.
 *
 * @param t    The turn.
 * @param exc  The BudgetExceeded that ended it.
 * @return The result; NULL with a pending error.
 */

static struct agent_result *on_budget_exceeded(struct legacy_turn *t, const struct caught *exc)
{
	struct agent_context *context = t->context;
	const char *kind = spv_str_or(spv_get(exc->payload, "kind"), "");
	const char *component = spv_str_or(spv_get(exc->payload, "component"), "");
	struct finalization_mixin_result_opts opts = {
		.error_category = "budget_exhausted",
		.error_summary = exc->message,
	};
	const char *broken, *output;

	t->budget_event_emitted = true;

	if (context->working_state->terminal_status == TERMINAL_STATUS_RUNNING &&
	    apply(context, STATE_EVENT_TYPE_BUDGET_EXHAUSTED,
		  spv_dict_of("summary", spv_str(exc->message), "reason", spv_str(kind), NULL)))
		return NULL;

	emit(context, EVENT_TYPE_BUDGET_EXHAUSTED,
	     SP_TEMP(struct trace_fields, {
		     .session_id = agent_context_session_id(context),
		     .status = EVENT_STATUS_EXHAUSTED,
		     .metadata = spv_dict_of("component", spv_str(component), "reason",
					     spv_str(kind), "raw_content_recorded",
					     spv_bool(false), NULL),
	     }));

	if (recording_mixin_persist_session(
		    context, SESSION_EVENT_TYPE_BUDGET_UPDATED,
		    spv_dict_of("component", spv_str(component), "reason", spv_str(kind),
				"exhausted", spv_bool(true), NULL),
		    NULL, NULL))
		return NULL;

	if (agent_verification_project_build_gap(context, t->tool_log, &broken, &output))
		return NULL;

	if (!sp_empty(broken) && t->build_reprompts < AGENT_RUNTIME_BUILD_REPROMPT_LIMIT) {
		struct model_turn *repair;

		t->build_reprompts++;

		if (say(context, project_build_demand(broken, output, t->last_build_output)))
			return NULL;

		if (notice(context, "project_build_failed",
			   spv_dict_of("command", spv_str(broken), "retry",
				       spv_int(t->build_reprompts), "after", spv_str("budget"),
				       NULL)))
			return NULL;

		repair = complete_in_activity(t, "Repairing the build…", false, true,
					      agent_notes_write_round_tools(context), true);

		if (repair) {
			size_t i;

			for (i = 0; i < repair->tool_calls->len; i++) {
				const struct model_tool_call *call =
					SP_VEC_AT(struct model_tool_call, repair->tool_calls, i);
				struct tool_result_envelope *envelope;
				char *arguments;

				envelope = context->tool_executor(context->tool_executor_ctx,
								  context, call->id, call->name,
								  call->arguments, t->cache);

				if (!envelope)
					break;

				arguments = sp_json_dumps(call->arguments);

				if (!arguments)
					break;

				sp_strv_push(t->tool_log, sp_fmt("%s %s", call->name,
								 sp_cpslice(arguments, 0, 200)));

				if (envelope->mutation)
					t->did_modify = true;
			}
		}

		if (sp_err()) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
		}
	}

	if (sp_empty(sp_strip(sp_or(t->response, ""))) && t->tool_log->len) {
		struct model_turn *summary;

		if (say(context, sp_cat("You have run out of room for this turn. Do not call "
					"any tool. Say what you changed, what you verified, "
					"and what remains -- briefly, and only what actually "
					"happened.",
					agent_notes_turn_evidence(t->tool_log), NULL)))
			return NULL;

		finalization_mixin_enter_finalizing(t->self, context, "budget exhausted", false);

		if (sp_err())
			return NULL;

		summary = complete_in_activity(t, "Wrapping up…", false, false, NULL, true);

		/* A written tool call in the grace call is a missing summary, not one to retry. */

		if (summary && !summary->tool_calls->len &&
		    !model_backend_textual_tool_call(summary->text)) {
			const char *said = sp_strip(agent_notes_strip_fabrications(
				sp_or(summary->text, "")));

			if (!sp_empty(said))
				t->response = said;
		}

		if (sp_err()) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_err_clear();
		}
	}

	return finalization_mixin_result(context, RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED,
					 t->response, t->transcript, t->tool_log, t->trajectory,
					 t->did_modify, true, t->verification_action_id, t->cache,
					 &opts);
}

/**
 * @brief Ends a turn the user interrupted or the task cancelled.
 *
 * Cancellation stays truthful even when durable persistence is unavailable:
 * the session is detached and the interruption applied in memory.
 *
 * @param t    The turn.
 * @param exc  The KeyboardInterrupt or OperationCancelled that ended it.
 * @return The result; NULL with a pending error.
 */

static struct agent_result *on_interrupt(struct legacy_turn *t, const struct caught *exc)
{
	struct agent_context *context = t->context;
	bool cancelled = caught_is(exc, &OperationCancelled);
	const char *summary = cancelled ? spv_str_or(spv_get(exc->payload, "reason"), exc->message)
					: "interrupted by user";
	const char *scope = cancelled ? spv_str_or(spv_get(exc->payload, "scope"), "task") : "task";
	struct finalization_mixin_result_opts opts = {
		.error_category = failure_kind_str(FAILURE_KIND_INTERRUPTED),
		.error_summary = summary,
	};

	if (apply(context, STATE_EVENT_TYPE_TASK_INTERRUPTED,
		  spv_dict_of("summary", spv_str(summary), NULL))) {
		if (!sp_err_is(&SessionError))
			return NULL;

		sp_err_clear();
		context->session = NULL;

		if (context->working_state->terminal_status == TERMINAL_STATUS_RUNNING &&
		    apply(context, STATE_EVENT_TYPE_TASK_INTERRUPTED,
			  spv_dict_of("summary", spv_str(summary), NULL)))
			return NULL;
	}

	emit(context, EVENT_TYPE_TASK_INTERRUPTED,
	     SP_TEMP(struct trace_fields, {
		     .session_id = agent_context_session_id(context),
		     .status = EVENT_STATUS_CANCELLED,
		     .provider = context->provider,
		     .model = context->model,
		     .metadata = spv_dict_of("tool_call_count",
					     spv_int((int64_t)t->tool_log->len), NULL),
	     }));
	emit(context, EVENT_TYPE_CANCELLATION_OBSERVED,
	     SP_TEMP(struct trace_fields, {
		     .session_id = agent_context_session_id(context),
		     .status = EVENT_STATUS_CANCELLED,
		     .error_category = failure_kind_str(FAILURE_KIND_INTERRUPTED),
		     .error_summary = summary,
		     .metadata = spv_dict_of("scope", spv_str(scope), NULL),
	     }));

	if (recording_mixin_persist_session(context, SESSION_EVENT_TYPE_TASK_INTERRUPTED,
					    spv_dict_of("reason", spv_str(summary), NULL), NULL,
					    NULL))
		return NULL;

	return finalization_mixin_result(context, RUNTIME_TERMINAL_REASON_INTERRUPTED, t->response,
					 t->transcript, t->tool_log, t->trajectory, t->did_modify,
					 t->budget_event_emitted, t->verification_action_id,
					 t->cache, &opts);
}

/**
 * @brief Ends a turn on any other failure, naming the stage that broke.
 *
 * A persistence failure detaches the session, so the in-memory task can be
 * terminated truthfully without retrying the same broken store. An error
 * with no message is named by its type.
 *
 * @param t    The turn.
 * @param exc  The error that ended it.
 * @return The result; NULL with a pending error.
 */

static struct agent_result *on_failure(struct legacy_turn *t, const struct caught *exc)
{
	struct agent_context *context = t->context;
	const char *detail = sp_strip(exc->message);
	struct finalization_mixin_result_opts opts = { .error_category = exc->type->name };
	enum runtime_terminal_reason reason;

	if (caught_is(exc, &SessionError))
		context->session = NULL;

	if (sp_empty(detail))
		detail = exc->type->name;

	detail = sp_cpslice(detail, 0, 240);
	opts.error_summary = detail;

	if (context->working_state->terminal_status == TERMINAL_STATUS_RUNNING &&
	    apply(context, STATE_EVENT_TYPE_TASK_FAILED,
		  spv_dict_of("summary", spv_str(detail), NULL)))
		return NULL;

	if (sp_streq(t->failure_stage, "model"))
		reason = RUNTIME_TERMINAL_REASON_MODEL_FAILURE;
	else if (sp_streq(t->failure_stage, "turn_validation"))
		reason = RUNTIME_TERMINAL_REASON_INVALID_TURN;
	else
		reason = RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE;

	emit(context, EVENT_TYPE_TASK_FINISHED,
	     SP_TEMP(struct trace_fields, {
		     .status = EVENT_STATUS_FAILED,
		     .provider = context->provider,
		     .model = context->model,
		     .error_category = exc->type->name,
		     .error_summary = detail,
		     .metadata = spv_dict_of("tool_call_count",
					     spv_int((int64_t)t->tool_log->len), "failure_stage",
					     spv_str(t->failure_stage), NULL),
	     }));

	if (recording_mixin_persist_session(
		    context, SESSION_EVENT_TYPE_TASK_FAILED,
		    spv_dict_of("failure_stage", spv_str(t->failure_stage), "error_category",
				spv_str(exc->type->name), NULL),
		    NULL, NULL))
		return NULL;

	return finalization_mixin_result(context, reason, t->response, t->transcript, t->tool_log,
					 t->trajectory, t->did_modify, t->budget_event_emitted,
					 t->verification_action_id, t->cache, &opts);
}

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

struct agent_result *agent_runtime_run(struct agent_runtime *self, struct agent_context *context,
				       bool defer_completion)
{
	struct legacy_turn *t;
	struct repair_closure *closure;
	struct finalization_mixin_result_opts opts = { .completion_deferred = defer_completion };
	struct agent_result *result;

	if (sp_streq(context->execution_core, "coding"))
		return coding_core_mixin_run_core(self, context, defer_completion);

	t = SP_NEW(struct legacy_turn);
	t->self = self;
	t->context = context;
	t->defer_completion = defer_completion;
	t->transcript = sp_strv_new();
	t->tool_log = context->session_tool_log;
	t->trajectory = context->session_trajectory;
	t->cache = spv_dict();
	t->response = "";
	t->reason = RUNTIME_TERMINAL_REASON_COMPLETED;
	t->failure_stage = "runtime";
	t->last_build_output = "";

	/*
	 * One deterministic policy per standard-bound turn; NULL for every
	 * other turn, which then takes exactly the path it took before.
	 */

	closure = SP_NEW(struct repair_closure);
	closure->self = self;
	closure->context = context;
	t->policy = agent_notes_standard_policy_for(context, repair_ask, closure);

	if (sp_err())
		return NULL;

	context->standard_policy = t->policy;

	/*
	 * And one lifecycle, engaged from two facts already established: the
	 * turn is bound to an authoritative document, and the user asked for
	 * the code to change. The session's prior clauses count as authority;
	 * the project root says what counts as the implementation.
	 */

	t->phase = context->work_phase;

	if (t->phase) {
		bool write = agent_notes_wants_write(context, asked(context));

		if (sp_err())
			return NULL;

		work_phase_ledger_engage(t->phase, t->policy != NULL, write,
					 sp_or(context->project_root, ""), context->prior_clauses,
					 context->carried_requirements);

		if (sp_err())
			return NULL;
	}

	context->finalization = finalization_new();
	finalization_mixin_normative_event(
		self, context, EVENT_TYPE_NORMATIVE_INVESTIGATION_STARTED,
		spv_dict_of("tools",
			    spv_int(context->tools ? (int64_t)context->tools->len : 0), NULL));

	if (sp_err())
		return NULL;

	if (legacy_loop(t)) {
		struct caught exc;

		if (sp_err_is(&BudgetExceeded)) {
			exc = catch_error();

			return on_budget_exceeded(t, &exc);
		}

		if (sp_err_is(&KeyboardInterrupt) || sp_err_is(&OperationCancelled)) {
			exc = catch_error();

			return on_interrupt(t, &exc);
		}

		if (!sp_err_is(&Exception))
			return NULL;

		exc = catch_error();

		return on_failure(t, &exc);
	}

	/* A stall leaves the loop normally, so the task is failed here. */

	if (t->reason == RUNTIME_TERMINAL_REASON_STALLED &&
	    context->working_state->terminal_status == TERMINAL_STATUS_RUNNING) {
		if (apply(context, STATE_EVENT_TYPE_TASK_FAILED,
			  spv_dict_of("summary",
				      spv_str("stalled after repeated actions without grounded "
					      "progress"),
				      NULL)))
			return NULL;

		if (recording_mixin_persist_session(
			    context, SESSION_EVENT_TYPE_TASK_FAILED,
			    spv_dict_of("failure_kind", spv_str(failure_kind_str(FAILURE_KIND_STALLED)),
					NULL),
			    NULL, NULL))
			return NULL;
	}

	result = finalization_mixin_result(context, t->reason, t->response, t->transcript,
					   t->tool_log, t->trajectory, t->did_modify,
					   t->budget_event_emitted, t->verification_action_id,
					   t->cache, &opts);

	if (!result)
		return NULL;

	/*
	 * A deferred completion leaves the task and its checkpoint open for the
	 * controller to review, repair or roll back before closing them.
	 */

	if (!defer_completion && !recording_mixin_complete(self, context, result))
		return NULL;

	return result;
}
