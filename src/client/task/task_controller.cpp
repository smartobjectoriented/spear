/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * UI-free orchestration for one agent task: pins a bound standard, selects
 * the tool view, plans, explores, runs the agent, verifies, reviews and
 * repairs once, completes the task and derives the training artifacts.
 */

#include <client/task/task_controller.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_notes.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/context/context_engine.h>
#include <client/context/context_selection.h>
#include <client/context/workspace_context.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/conformance_mode.h>
#include <client/evidence/diff_evidence.h>
#include <client/evidence/verification.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/checkpoint.h>
#include <client/harness/tool_exposure.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_selection.h>
#include <client/learning/trajectory_learning.h>
#include <client/models/model_backend.h>
#include <client/normative/mixed/mixed_orchestration.h>
#include <client/normative/normative_precedence.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <client/runtime/orchestration.h>
#include <client/runtime/planning.h>
#include <client/runtime/reviewer.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/classification/answer_scope.h>
#include <client/task/working_state.h>
#include <client/training/preference_dataset.h>
#include <client/training/sft_dataset.h>
#include <client/training/training_data.h>
#include <client/training/training_readiness.h>
#include <client/training/training_store.h>

static const char *const task_status_names[] = {
	"completed", "failed", "interrupted", "blocked", "budget_exhausted",
};

/**
 * @brief The wire value of a task status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "budget_exhausted".
 */

const char *task_status_str(enum task_status status)
{
	return task_status_names[status];
}

/**
 * @brief Builds a task request and validates it.
 *
 * A standard binding given here is copied onto the context.
 *
 * @param objective      What the user asked for.
 * @param context        The task's agent context.
 * @param project_scope  Project roots, the workspace first.
 * @param opts           Optional fields; NULL for the defaults.
 * @return The request; NULL with a pending error.
 * @exception ValueError when the objective is blank, the context and its
 *            working state name different tasks, or the context already
 *            carries a different standard binding.
 */

TaskRequest *TaskRequest::create(const char *objective, AgentContext *context,
					 const Strv *project_scope,
					 const struct task_request_opts *opts)
{
	static const struct task_request_opts defaults = TASK_REQUEST_OPTS_INIT;
	TaskRequest *self;

	if (!opts)
		opts = &defaults;

	if (sp_empty(sp_strip(objective ? objective : "")))
		return static_cast<TaskRequest*>(sp_raise(&ValueError, "task objective must not be empty"));

	if (!sp_streq(context->task_id(), context->working_state->task_id))
		return static_cast<TaskRequest*>(sp_raise(&ValueError, "task context identity mismatch"));

	if (opts->standard_binding) {
		if (context->standard_binding &&
		    !spv_eq(context->standard_binding, opts->standard_binding))
			return static_cast<TaskRequest*>(sp_raise(&ValueError, "task request standard binding mismatch"));

		context->standard_binding = spv_copy(opts->standard_binding);
	}

	self = SP_NEW(TaskRequest);
	self->objective = objective;
	self->context = context;
	self->project_scope = project_scope ? project_scope->copy() : Strv::create();
	self->project_rules = opts->project_rules ? opts->project_rules->copy() :
						    Strv::create();
	self->web_enabled = opts->web_enabled;
	self->memory_write_enabled = opts->memory_write_enabled;
	self->enable_explorer = opts->enable_explorer;
	self->enable_reviewer = opts->enable_reviewer;
	self->enable_planning = opts->enable_planning;
	self->enable_compaction = opts->enable_compaction;
	self->selected_memory = opts->selected_memory;
	self->role_aware_tools = opts->role_aware_tools;
	self->coding_core = opts->coding_core;
	self->retrieval_available = opts->retrieval_available;
	self->gitlab_merge_enabled = opts->gitlab_merge_enabled;
	self->gitlab_api_enabled = opts->gitlab_api_enabled;
	self->github_merge_enabled = opts->github_merge_enabled;
	self->browser_enabled = opts->browser_enabled;
	self->editor_enabled = opts->editor_enabled;
	self->enable_review_repair = opts->enable_review_repair;
	self->standard_binding = opts->standard_binding;

	return self;
}

/**
 * @brief An empty task result with no warnings.
 *
 * @return The result, for the caller to fill.
 */

TaskResult *TaskResult::create()
{
	TaskResult *self = SP_NEW(TaskResult);

	self->budget = spv_dict();
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Creates a controller.
 *
 * @param runtime            Runtime that runs the agent loop.
 * @param registry           Registry the tool views are selected from.
 * @param tool_executor      Executes the tool calls of child agents.
 * @param tool_executor_ctx  State handed to tool_executor.
 * @param opts               Optional collaborators; NULL for none.
 * @return The controller.
 */

TaskController *TaskController::create(AgentRuntime *runtime,
					       ToolRegistry *registry,
					       task_controller_tool_executor_fn tool_executor,
					       void *tool_executor_ctx,
					       const struct task_controller_opts *opts)
{
	static const struct task_controller_opts none = {};
	TaskController *self = SP_NEW(TaskController);

	if (!opts)
		opts = &none;

	self->runtime = runtime ? runtime : AgentRuntime::create();
	self->registry = registry;
	self->tool_executor = tool_executor;
	self->tool_executor_ctx = tool_executor_ctx;
	self->child_session_factory = opts->child_session_factory;
	self->child_session_factory_ctx = opts->child_session_factory_ctx;
	self->verification_runner = opts->verification_runner;
	self->verification_runner_ctx = opts->verification_runner_ctx;
	self->bench_observer = opts->bench_observer;
	self->bench_observer_ctx = opts->bench_observer_ctx;
	self->diff_provider = opts->diff_provider;
	self->diff_provider_ctx = opts->diff_provider_ctx;
	self->compatibility_mutation = opts->compatibility_mutation;
	self->compatibility_mutation_ctx = opts->compatibility_mutation_ctx;
	self->planning_policy = opts->planning_policy ? opts->planning_policy :
							PlanningPolicy::create();
	self->exploration_policy = opts->exploration_policy ? opts->exploration_policy :
							      ExplorationPolicy::create();
	self->review_policy = opts->review_policy ? opts->review_policy : ReviewPolicy::create();
	self->tool_exposure_policy = opts->tool_exposure_policy ? opts->tool_exposure_policy :
								  ToolExposurePolicy::create();
	self->review_repair_policy = opts->review_repair_policy;
	self->training_store = opts->training_store;
	self->standard_store = opts->standard_store;
	self->_provision_universe = NULL;

	return self;
}

/**
 * @brief Builds a validated context item pinned in the system rules.
 *
 * @param item_id           Identifier of the item.
 * @param source            Where it comes from.
 * @param content           Its text.
 * @param inclusion_reason  Why it is shown.
 * @return The item, protected, current, priority 100 and not truncatable;
 *         NULL with a pending error.
 */

static ContextItem *pinned_rule(const char *item_id, const char *source,
					const char *content, const char *inclusion_reason)
{
	ContextItem *item = ContextItem::create();

	item->item_id = item_id;
	item->layer = CONTEXT_LAYER_SYSTEM_RULES;
	item->source = source;
	item->content = content;
	item->priority = 100;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = true;
	item->inclusion_reason = inclusion_reason;
	item->truncatable = false;

	if (item->validate() < 0)
		return NULL;

	return item;
}

/**
 * @brief The context items without the one carrying an identifier.
 *
 * @param items    Vector of ContextItem *; may be NULL.
 * @param item_id  Identifier to drop.
 * @return A new vector.
 */

static Vec *items_without(const Vec *items, const char *item_id)
{
	Vec *kept = Vec::create();
	size_t i;

	for (i = 0; items && i < items->len; i++) {
		ContextItem *item = SP_VEC_AT(ContextItem, items, i);

		if (!sp_streq(item->item_id, item_id))
			kept->push(item);
	}

	return kept;
}

/**
 * @brief A fingerprint of the retrieval a binding was built with.
 *
 * @param binding  The binding.
 * @return Its retrieval fingerprint, else its index fingerprint.
 */

static const char *retrieval_of(const StandardBinding *binding)
{
	return sp_or(binding->retrieval_fingerprint, binding->index_fingerprint);
}

/**
 * @brief Rechecks a persisted binding against the store and follows a rebuilt retrieval.
 *
 * The canonical source must not have changed. A retrieval rebuilt over the
 * same source replaces the binding, keeping its companions, and is recorded
 * in the session.
 *
 * @param self       Controller holding the standard store.
 * @param context    Task carrying the binding.
 * @param persisted  The binding as the session recorded it.
 * @return The binding that holds now; NULL with a pending error.
 * @exception ValueError when the canonical normative source changed.
 */

static StandardBinding *recheck_binding(TaskController *self,
						AgentContext *context,
						StandardBinding *persisted)
{
	StandardBinding *current;
	sp_val *companions;

	current = self->standard_store->binding(persisted->standard_id,
					 persisted->revision, persisted->bound_at);
	if (!current)
		return NULL;

	if (!sp_streq(persisted->pdf_sha256, current->pdf_sha256) ||
	    !sp_streq(persisted->corpus_manifest_sha256, current->corpus_manifest_sha256))
		return static_cast<StandardBinding*>(sp_raise(&ValueError, "canonical normative source changed; task blocked"));

	if (sp_streq(retrieval_of(persisted), retrieval_of(current)))
		return persisted;

	companions = spv_get(context->standard_binding, "companions");
	context->standard_binding = current->to_val();

	if (spv_truthy(companions))
		spv_set(context->standard_binding, "companions", companions);

	if (context->session) {
		if (recording_mixin_persist_session_event(
			    context, SESSION_EVENT_TYPE_STANDARD_RETRIEVAL_CHANGED,
			    spv_dict_of("old_retrieval_fingerprint",
					spv_str(retrieval_of(persisted)),
					"new_retrieval_fingerprint", spv_str(retrieval_of(current)),
					"canonical_source_unchanged", spv_bool(true),
					"cached_retrieval_invalidated", spv_bool(true), NULL)) < 0)
			return NULL;

		if (!sp_streq(persisted->index_fingerprint, current->index_fingerprint) &&
		    recording_mixin_persist_session_event(
			    context, SESSION_EVENT_TYPE_STANDARD_INDEX_CHANGED,
			    spv_dict_of("old_index_fingerprint",
					spv_str(persisted->index_fingerprint),
					"new_index_fingerprint", spv_str(current->index_fingerprint),
					"canonical_source_unchanged", spv_bool(true),
					"cached_retrieval_invalidated", spv_bool(true), NULL)) < 0)
			return NULL;
	}

	return current;
}

/**
 * @brief The identity of a bound standard, as the turn is told it.
 *
 * Names the standard and its companions, what outranks what and what may
 * speak for the standard, the per-clause form of a conformance question, and
 * what earlier turns of the session already established.
 *
 * @param context    Task carrying the binding.
 * @param persisted  The binding that holds.
 * @return The text.
 */

static char *binding_identity(AgentContext *context,
			      const StandardBinding *persisted)
{
	Buf *identity = Buf::create();
	Strv *lines, *prior, *cited;
	sp_val *companions = spv_list(), *item;
	const char *asked, *answered;
	size_t i;

	lines = Strv::of("\nBOUND STANDARD", persisted->standard_id,
			   sp_fmt("revision %s", persisted->revision),
			   sp_fmt("PDF sha256 %s", persisted->pdf_sha256),
			   sp_fmt("corpus sha256 %s", persisted->corpus_manifest_sha256),
			   "Normative claims must use retrieved canonical sources and "
			   "deterministic citations.",
			   "Distinguish requirements, recommendations, informative text, and "
			   "examples.",
			   "Do not invent values or silently switch revisions; report insufficient "
			   "or conflicting sources.",
			   NULL);
	identity->add(sp_join("\n", lines));
	identity->add("\n");

	/* Companions are cited like the bound standard; the model is told which they are. */

	SPV_LIST_FOREACH(spv_get(context->standard_binding, "companions"), item) {
		if (spv_is_dict(item))
			spv_append(companions, item);
	}

	if (spv_len(companions)) {
		lines = Strv::of("\nCOMPANION STANDARDS (bound beside it; standard.search covers "
				   "them too)",
				   NULL);

		SPV_LIST_FOREACH(companions, item)
			lines->push(sp_fmt("%s revision %s",
						   spv_to_str(spv_get(item, "standard_id")),
						   spv_to_str(spv_get(item, "revision"))));

		lines->push("Cite each clause with the standard it comes from.");
		identity->add(sp_join("\n", lines));
		identity->add("\n");
	}

	/*
	 * What outranks what, and what may speak for the standard, are attached
	 * to the binding: the one place a rule reaches every bound turn.
	 */

	identity->add(NORMATIVE_PRECEDENCE_PRECEDENCE_RULE "\n");
	identity->add(NORMATIVE_PRECEDENCE_EVIDENCE_RULE "\n");

	asked = agent_notes_asked(context->conversation);

	if (conformance_mode_is_conformance_turn(asked))
		identity->add(CONFORMANCE_MODE_FORMAT_RULE "\n");

	/*
	 * Clauses carried from an earlier turn are this turn's obligations only
	 * when this turn was asked to change the code: the same question the
	 * completion gate asks.
	 */

	prior = agent_notes_carried_obligations(context, asked);
	answered = sp_or(context->prior_answer, "");

	if (*answered && agent_notes_is_write_request(asked)) {
		lines = Strv::of("\nWHAT THIS SESSION ALREADY ESTABLISHED", sp_strip(answered),
				   "That is the specification for the change you are now asked to "
				   "make. Every rule stated above must hold in the code when you are "
				   "done, or you must say which does not and why.",
				   NULL);
		identity->add(sp_join("\n", lines));
		identity->add("\n");
	}

	if (prior && prior->len) {
		cited = Strv::create();
		for (i = 0; i < prior->len && i < 16; i++)
			cited->push(sp_cat("\xC2\xA7", prior->items[i], NULL));

		lines = Strv::of("\nCLAUSES ALREADY ESTABLISHED THIS SESSION", sp_join(", ", cited),
				   "These are what the change must satisfy. Before editing, state for "
				   "each one what the code does today, with file and line. Retrieve "
				   "any clause you intend to cite that is not in this list; do not "
				   "cite one you have not read.",
				   NULL);
		identity->add(sp_join("\n", lines));
		identity->add("\n");
	}

	return identity->str();
}

/**
 * @brief Pins the bound standard's identity in the context and records the binding once.
 *
 * @param self     Controller.
 * @param context  Task carrying a standard binding.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the canonical normative source changed.
 */

static int pin_standard(TaskController *self, AgentContext *context)
{
	StandardBinding *persisted = StandardBinding::from_val(context->standard_binding);
	ContextItem *item;
	Vec *events;
	size_t i;

	if (!persisted)
		return -1;

	if (self->standard_store) {
		persisted = recheck_binding(self, context, persisted);
		if (!persisted)
			return -1;
	}

	item = pinned_rule("standard:binding", "standard_binding",
			   binding_identity(context, persisted),
			   "operator-pinned normative source identity");
	if (!item)
		return -1;

	context->context_items = items_without(context->context_items, "standard:binding");
	context->context_items->push(item);

	if (!context->session)
		return 0;

	events = context->session->store->events(context->session->session_id, 0);
	if (!events)
		return -1;

	for (i = 0; i < events->len; i++) {
		if (SP_VEC_AT(SessionEvent, events, i)->event_type ==
		    SESSION_EVENT_TYPE_STANDARD_BINDING_SET)
			return 0;
	}

	return recording_mixin_persist_session_event(
		context, SESSION_EVENT_TYPE_STANDARD_BINDING_SET,
		spv_dict_of("standard_id", spv_str(persisted->standard_id),
			    "revision", spv_str(persisted->revision),
			    "pdf_sha256", spv_str(persisted->pdf_sha256),
			    "corpus_manifest_sha256", spv_str(persisted->corpus_manifest_sha256),
			    "index_fingerprint", spv_str(persisted->index_fingerprint), NULL));
}

/**
 * @brief Attaches a training recorder to a task that has none.
 *
 * @param self     Controller holding the training store.
 * @param request  The task.
 * @return 0; -1 with a pending error.
 * @exception IndexError when the request has no project scope.
 */

static int attach_training_recorder(TaskController *self, TaskRequest *request)
{
	static const char *const keys[] = { "temperature", "max_tokens" };
	AgentContext *context = request->context;
	struct training_recorder_opts opts = { 0 };
	sp_val *generation = spv_dict(), *meta = context->task_trace_metadata, *value;
	const char *project, *conversation = NULL;
	size_t i;

	for (i = 0; i < 2; i++) {
		value = context->backend ? ModelBackend::get_attr(context->backend, keys[i]) : NULL;

		if (value && !spv_is_none(value))
			spv_set(generation, keys[i], value);
	}

	if (!request->project_scope->len) {
		sp_raise(&IndexError, "tuple index out of range");

		return -1;
	}

	project = spv_truthy(spv_get(meta, "project")) ? spv_to_str(spv_get(meta, "project")) : "";
	if (spv_truthy(spv_get(meta, "conversation")))
		conversation = spv_to_str(spv_get(meta, "conversation"));

	opts.project = *project ? project : NULL;
	opts.data_origin = sp_upper(spv_truthy(spv_get(meta, "data_origin")) ?
					    spv_to_str(spv_get(meta, "data_origin")) :
					    "NORMAL_USAGE");
	opts.provider = context->provider;
	opts.model = context->model;
	opts.generation_config = generation;
	opts.harness_commit = training_data_discover_git_commit(sp_app_root());
	opts.conversation = conversation;
	opts.standard_binding = context->standard_binding;

	context->training_recorder = TrainingRecorder::create(
		self->training_store, context->task_id(),
		context->session_id(), request->objective,
		request->project_scope->items[0], &opts);

	return context->training_recorder ? 0 : -1;
}

/**
 * @brief The whole registry as one view, for the ablation of role-aware exposure.
 *
 * An explicit "do not change anything" is an instruction, not part of the
 * comparison, so it holds here too.
 *
 * @param self     Controller.
 * @param request  The task.
 * @return The view; NULL with a pending error.
 */

static ToolView *full_registry_view(TaskController *self,
					    TaskRequest *request)
{
	AgentContext *context = request->context;
	sp_val *visible = spv_bool(true);
	struct tool_registry_list_specs_opts filter = { .model_visible = visible };
	Vec *specs, *definitions = Vec::create();
	Strv *names = Strv::create();
	ToolView *view;
	int64_t chars = 0;
	bool read_only;
	size_t i;

	read_only = ToolExposurePolicy::read_only_intent(request->objective);
	if (sp_err())
		return NULL;

	specs = self->registry->list_specs(&filter);

	for (i = 0; i < specs->len; i++) {
		const ToolSpec *spec = SP_VEC_AT(ToolSpec, specs, i);
		ToolDefinition *definition;

		if (!context->standard_binding && sp_startswith(spec->name, "standard."))
			continue;

		if (read_only && spec->mutability == TOOL_MUTABILITY_MUTATING)
			continue;

		if (!request->gitlab_merge_enabled && sp_streq(spec->name, "gitlab_mr_merge"))
			continue;

		if (!request->gitlab_api_enabled && tool_exposure_gitlab_api_tool(spec->name))
			continue;

		if (!request->github_merge_enabled && sp_streq(spec->name, "github_mr_merge"))
			continue;

		if (!request->browser_enabled &&
		    (sp_streq(spec->name, "browser_list") || sp_streq(spec->name, "browser_call")))
			continue;

		if (!request->editor_enabled && sp_streq(spec->name, "editor"))
			continue;

		definition = ToolDefinition::create(spec->name, spec->description,
						 spv_copy(spec->input_schema));
		definitions->push(definition);
		names->push(definition->name);
		chars += (int64_t)(sp_cplen(definition->name) + sp_cplen(definition->description) +
				   sp_cplen(spv_repr(definition->input_schema)));
	}

	view = ToolView::create(AGENT_ROLE_MAIN, names, definitions, chars / 4 + (chars ? 1 : 0));
	view->approximate = true;
	view->reason = "full registry ablation";
	view->read_only = read_only;
	view->advisory = false;

	if (read_only) {
		view->advisory = ToolExposurePolicy::advisory_intent(request->objective);
		if (sp_err())
			return NULL;
	}

	return view;
}

/**
 * @brief Selects the tool view for the main role from the request.
 *
 * @param self     Controller.
 * @param request  The task.
 * @return The view; NULL with a pending error.
 */

static ToolView *select_view(TaskController *self, TaskRequest *request)
{
	AgentContext *context = request->context;
	struct tool_exposure_policy_select_opts opts = { 0 };
	bool bound = context->standard_binding != NULL;
	bool coding = request->coding_core && !bound;

	if (!request->role_aware_tools)
		return full_registry_view(self, request);

	context->execution_core = coding ? "coding" : "legacy";

	opts.objective = request->objective;
	opts.web_enabled = request->web_enabled;
	opts.memory_write_enabled = request->memory_write_enabled;
	opts.standard_bound = bound;

	/* What the turn before was about, for a message that refers back. */

	opts.prior_scope = answer_scope_prior_scope(context->conversation, bound, false);
	opts.toolset = coding ? "coding" : NULL;
	opts.retrieval_unavailable = !request->retrieval_available;
	opts.gitlab_merge_enabled = request->gitlab_merge_enabled;
	opts.gitlab_api_enabled = request->gitlab_api_enabled;
	opts.github_merge_enabled = request->github_merge_enabled;
	opts.browser_enabled = request->browser_enabled;
	opts.editor_enabled = request->editor_enabled;

	return self->tool_exposure_policy->select(self->registry,
					   AGENT_ROLE_MAIN, NULL, &opts);
}

static int record_toolset(TaskController *self, TaskRequest *request,
			  AgentContext *context, const ToolView *view);
static ExplorationReport *explore(TaskController *self,
					  TaskRequest *request);
static int review(TaskController *self, TaskRequest *request,
		  PlanningService *planning, AgentResult **agent_result,
		  CompletionEvaluation **verification, ReviewResult **result);
static sp_val *verify(TaskController *self, AgentContext *context,
		      AgentResult *result, const char *source);
static int advance_verification(PlanningService *planning, AgentContext *context,
				const CompletionEvaluation *verification);
static AgentResult *merge(AgentResult *original, AgentResult *newer);

/**
 * @brief Applies the view to the context: tools, read-only boundary, its rule and its record.
 *
 * The boundary is enforced and the model still has to understand its
 * mission, so a read-only view also pins the rule that says so.
 *
 * @param self     Controller.
 * @param request  The task.
 * @param view     The selected view.
 * @return 0; -1 with a pending error.
 */

static int apply_view(TaskController *self, TaskRequest *request,
		      const ToolView *view)
{
	AgentContext *context = request->context;
	struct trace_fields fields = { 0 };

	context->tools = view->definitions;
	context->read_only = view->read_only;
	context->advisory = view->advisory;
	context->read_only_reason = "";

	if (view->read_only) {
		context->read_only_reason =
			ToolExposurePolicy::read_only_reason(request->objective);
		if (!context->read_only_reason)
			return -1;
	}

	if (request->role_aware_tools && record_toolset(self, request, context, view) < 0)
		return -1;

	context->context_items = items_without(context->context_items,
					       TOOL_EXPOSURE_READ_ONLY_RULE_ID);

	if (view->read_only) {
		ContextItem *item = pinned_rule(
			TOOL_EXPOSURE_READ_ONLY_RULE_ID, "tool_exposure",
			view->advisory ? TOOL_EXPOSURE_ADVISORY_RULE : TOOL_EXPOSURE_READ_ONLY_RULE,
			view->advisory ? "the request asked about a change, not for one" :
					 "the request forbade changing anything");

		if (!item)
			return -1;

		context->context_items->push(item);
	}

	context->tool_exposure = spv_dict_of(
		"policy_version", spv_int(1), "role", spv_str(agent_role_str(view->role)),
		"names", spv_from_strv(view->names),
		"schema_token_estimate", spv_int(view->schema_token_estimate),
		"approximate", spv_bool(view->approximate),
		"read_only", spv_bool(view->read_only), NULL);

	/*
	 * The names, not only how many: a count cannot tell "never offered" from
	 * "offered and ignored".
	 */

	fields.session_id = context->session_id();
	fields.status = EVENT_STATUS_OK;
	fields.metadata = spv_dict_of(
		"role", spv_str("main"), "tool_count", spv_int((int64_t)view->names->len),
		"selected_tool_names", spv_from_strv(view->names),
		"read_only", spv_bool(view->read_only),
		"schema_token_estimate", spv_int(view->schema_token_estimate),
		"approximate", spv_bool(view->approximate),
		"raw_content_recorded", spv_bool(false), NULL);
	context->trace->emit(EVENT_TYPE_TOOL_VIEW_SELECTED,
			   context->task_id(), &fields);

	return 0;
}

/**
 * @brief Whether the task's cancellation was requested.
 *
 * @param context  Task.
 * @return True when its token is cancelled.
 */

static bool cancelled(const AgentContext *context)
{
	return context->cancellation && CancellationToken::is_cancelled(context->cancellation);
}

/**
 * @brief The sorted identifiers of the task's mutating actions.
 *
 * @param context  Task.
 * @return The identifiers.
 */

static Strv *mutation_ids(const AgentContext *context)
{
	return context->working_state->mutation_action_ids->sorted();
}

/**
 * @brief Appends a harness message to the conversation.
 *
 * @param context  Task.
 * @param text     What the harness says.
 * @return 0; -1 with a pending error.
 */

static int harness_says(AgentContext *context, const char *text)
{
	ConversationMessage *message =
		ConversationMessage::of("user", "harness", TextBlock::create(text), NULL);

	if (!message)
		return -1;

	context->conversation->push(message);

	return 0;
}

/**
 * @brief Runs the project bench and, when it fails, one bounded repair.
 *
 * @param self          Controller.
 * @param context       Task.
 * @param agent_result  The agent's result; replaced by the merged one after a repair.
 * @return 0; -1 with a pending error.
 */

static int bench(TaskController *self, AgentContext *context,
		 AgentResult **agent_result)
{
	AgentResult *repair;
	sp_val *verdict;

	verdict = verify(self, context, *agent_result, "bench");
	if (!verdict && sp_err())
		return -1;

	if (!spv_is_bool(verdict) || spv_truthy(verdict) || context->contract_integration ||
	    context->working_state->current_round >= context->max_model_rounds ||
	    cancelled(context))
		return 0;

	if (!context->apply_state_event(STATE_EVENT_TYPE_RETRY_RECORDED,
					     STATE_SOURCE_HARNESS,
					     spv_dict_of("reason", spv_str("project_bench_failed"),
							 NULL)))
		return -1;

	if (harness_says(context, "The harness acceptance bench failed. Inspect the grounded "
				  "verification failure in current task state, make one bounded "
				  "repair attempt, and verify again.") < 0)
		return -1;

	repair = self->runtime->run(context, true);
	if (!repair)
		return -1;

	if (repair->terminal_status != TERMINAL_STATUS_FAILED && !sp_empty(repair->final_response)) {
		*agent_result = merge(*agent_result, repair);

		verdict = verify(self, context, *agent_result, "bench_retry");
		if (!verdict && sp_err())
			return -1;
	}

	return 0;
}

/**
 * @brief Adds the gate warnings to the answer: an unsatisfied review, insufficient verification.
 *
 * A coding turn's answer already carries the agent core path's verdict.
 *
 * @param self          Controller.
 * @param context       Task.
 * @param agent_result  The answer to qualify.
 * @param verification  Completion evaluation.
 * @param result        The review, or NULL.
 * @param warnings      Receives the warnings.
 */

static void warn(TaskController *self, AgentContext *context,
		 AgentResult *agent_result, const CompletionEvaluation *verification,
		 const ReviewResult *result, Strv *warnings)
{
	enum completion_verification_status status = verification->status;

	if (context->review_required &&
	    !self->review_policy->completion_allowed(context->working_state,
					      verification)) {
		const char *verdict = result ? review_verdict_str(result->verdict) : "not_run";

		warnings->push(sp_cat("review:", verdict, NULL));
		agent_result->final_response =
			sp_cat("\xE2\x9A\xA0 REVIEW ", sp_upper(verdict),
			       " \xE2\x80\x94 current-generation verification/review gates are not "
			       "satisfied. The task checkpoint remains active.\n\n",
			       sp_or(agent_result->final_response, ""), NULL);
	}

	if (!sp_empty(agent_result->final_response) &&
	    !sp_streq(context->execution_core, "coding") &&
	    (status == COMPLETION_VERIFICATION_STATUS_UNVERIFIED ||
	     status == COMPLETION_VERIFICATION_STATUS_PARTIALLY_VERIFIED ||
	     status == COMPLETION_VERIFICATION_STATUS_FAILED)) {
		Set *changed = context->working_state->modified_files->union_(
						      context->working_state->created_files);

		changed->update(context->working_state->deleted_files);
		warnings->push(
			     sp_cat("verification:", completion_verification_status_str(status),
				    NULL));
		agent_result->final_response =
			sp_cat("\xE2\x9A\xA0 UNVERIFIED \xE2\x80\x94 ",
			       sp_join(", ", changed->sorted()),
			       " changed without sufficient current verification.\n\n",
			       agent_result->final_response, NULL);
	}
}

/**
 * @brief Runs one task to its terminal status.
 *
 * Pins a bound standard's identity, selects the tool view, plans, optionally
 * explores, runs the agent, verifies, optionally reviews and repairs once,
 * then completes the task and derives the training artifacts.
 *
 * @param request  The task.
 * @return The result; NULL with a pending error.
 * @exception ValueError when the bound standard's canonical source changed.
 */

TaskResult *TaskController::run(TaskRequest *request)
{
	AgentContext *context = request->context;
	PlanningService *planning;
	struct exploration_decision *exploration_decision;
	struct planning_decision *planning_decision;
	ExplorationReport *exploration = NULL;
	ReviewResult *result = NULL;
	CompletionEvaluation *verification;
	AgentResult *agent_result;
	Strv *warnings = Strv::create();
	ToolView *view;
	size_t i;

	if (context->standard_binding && pin_standard(this, context) < 0)
		return NULL;

	if (this->training_store && !context->training_recorder &&
	    attach_training_recorder(this, request) < 0)
		return NULL;

	if (!request->enable_compaction) {
		/* A context-local override for an ablation run; the production policy is untouched. */

		CompactionPolicy copy = *context->compaction_policy;

		copy.minimum_compactable_tokens = 1000000000;
		context->compaction_policy = CompactionPolicy::create(&copy);
		if (!context->compaction_policy)
			return NULL;
	}

	if (!request->selected_memory) {
		Vec *kept = Vec::create();

		for (i = 0; context->context_items && i < context->context_items->len; i++) {
			ContextItem *item =
				SP_VEC_AT(ContextItem, context->context_items, i);

			if (item->layer != CONTEXT_LAYER_DURABLE_MEMORY)
				kept->push(item);
		}

		context->context_items = kept;
	}

	planning = PlanningService::create_();
	exploration_decision = this->exploration_policy->decide(
							 request->objective, NULL, NULL);
	planning_decision = this->planning_policy->decide(request->objective,
		context->working_state->acceptance_criteria,
		request->enable_explorer && exploration_decision->should_explore, NULL);

	view = select_view(this, request);
	if (!view)
		return NULL;

	/*
	 * A bound change takes the three passes of a mixed turn; every other
	 * turn takes the path it always took.
	 */

	if (request->role_aware_tools &&
	    mixed_orchestration_applies(this, request, context, view))
		return (MixedOrchestrator::create(this))->run(request, context);

	if (sp_err())
		return NULL;

	if (apply_view(this, request, view) < 0)
		return NULL;

	if (request->enable_planning && planning_decision->should_plan) {
		struct plan_creation_result *created =
			planning->create(context, PLANNING_DEFAULT_MAXIMUM_STEPS);

		if (!created)
			return NULL;

		if (created->created && !PlanningService::start_next(context) && sp_err())
			return NULL;
	}

	exploration_decision = this->exploration_policy->decide(
							 request->objective, NULL,
							 context->exploration_reports);

	if (request->enable_explorer && exploration_decision->should_explore) {
		exploration = explore(this, request);
		if (!exploration && sp_err())
			return NULL;

		for (i = 0; exploration && i < context->working_state->discoveries->len; i++) {
			const Discovery *item =
				SP_VEC_AT(Discovery, context->working_state->discoveries, i);

			if (sp_streq(item->action_id, exploration->exploration_id)) {
				if (!PlanningService::advance(context, "exploration",
							      Strv::of(exploration->exploration_id,
									 NULL)) &&
				    sp_err())
					return NULL;

				break;
			}
		}
	}

	agent_result = this->runtime->run(context, true);
	if (!agent_result)
		return NULL;

	if (agent_result->terminal_reason == RUNTIME_TERMINAL_REASON_INTERRUPTED)
		return TaskController::result(request, TASK_STATUS_INTERRUPTED, agent_result, NULL,
					      NULL, exploration, NULL);

	if (agent_result->budget_exhausted)
		return TaskController::result(request, TASK_STATUS_BUDGET_EXHAUSTED, agent_result,
					      NULL, NULL, exploration, NULL);

	if (agent_result->terminal_status == TERMINAL_STATUS_FAILED)
		return TaskController::result(request, TASK_STATUS_FAILED, agent_result, NULL, NULL,
					      exploration, NULL);

	if (this->compatibility_mutation && !agent_result->did_modify) {
		agent_result = this->compatibility_mutation(this->compatibility_mutation_ctx,
							    context, agent_result);
		if (!agent_result)
			return NULL;
	}

	if (agent_result->did_modify && Set::len(context->working_state->mutation_action_ids) &&
	    !PlanningService::advance(context, "mutation", mutation_ids(context)) && sp_err())
		return NULL;

	if (!sp_empty(agent_result->final_response) && context->working_state->mutation_generation &&
	    this->verification_runner && bench(this, context, &agent_result) < 0)
		return NULL;

	verification = context->verification_policy->evaluate_completion(
							       context->working_state);
	if (!verification || advance_verification(planning, context, verification) < 0)
		return NULL;

	if (request->enable_reviewer) {
		struct review_decision *decision =
			this->review_policy->decide(context->working_state);

		context->review_required = decision->should_review;

		if (decision->should_review &&
		    review(this, request, planning, &agent_result, &verification, &result) < 0)
			return NULL;
	}

	warn(this, context, agent_result, verification, result, warnings);

	agent_result = this->runtime->complete_task(context, agent_result);
	if (!agent_result)
		return NULL;

	return TaskController::result(request,
				      agent_result->completion_deferred ? TASK_STATUS_BLOCKED :
									  TASK_STATUS_COMPLETED,
				      agent_result, verification, result, exploration, warnings);
}

/**
 * @brief Names the tool family this turn is offered, holds the view to the tool contract,
 *        and records it.
 *
 * The members are the exposure policy's; the family is named from the
 * request's phase.
 *
 * @param self     Controller.
 * @param request  The task.
 * @param context  Its context.
 * @param view     The selected view.
 * @return 0; -1 with a pending error.
 * @exception tool_selection_ToolContractError when the view breaks the tool contract.
 */

static int record_toolset(TaskController *self, TaskRequest *request,
			  AgentContext *context, const ToolView *view)
{
	bool bound = context->standard_binding != NULL;
	bool coding = sp_streq(context->execution_core, "coding");
	bool project = context->workspace_context &&
		       context->workspace_context->is_project_bound();
	const Gateway *gateway = context->capability_gateway;
	const Strv *external = NULL;
	Strv *names = Strv::create();
	struct trace_fields fields = { 0 };
	ToolSelection *selection;
	const char *scope, *phase;
	size_t i;

	scope = answer_scope_of(request->objective,
				answer_scope_prior_scope(context->conversation, bound, project),
				bound, project);
	phase = ContextSelection::primary_phase(scope, bound);

	for (i = 0; i < view->definitions->len; i++)
		names->push(SP_VEC_AT(ToolDefinition, view->definitions, i)->name);

	if (gateway && gateway->items && Map::get_len(gateway->items))
		external = gateway->providers;

	selection = (DeterministicToolSelector::create())->select(phase, names, coding, external);
	if (!selection)
		return -1;

	if (ToolSelection::check_contract(view->definitions, self->registry, coding) < 0)
		return -1;

	fields.session_id = context->session_id();
	fields.status = EVENT_STATUS_OK;
	fields.metadata = selection->to_val();
	context->trace->emit(EVENT_TYPE_TOOLSET_SELECTED,
			   context->task_id(), &fields);

	return 0;
}

/**
 * @brief A value held within bounds.
 *
 * @param low    Smallest value allowed.
 * @param high   Largest value allowed.
 * @param value  The value.
 * @return value, raised to low or lowered to high.
 */

static int64_t bounded(int64_t low, int64_t high, int64_t value)
{
	if (value > high)
		value = high;

	return value < low ? low : value;
}

/**
 * @brief Opens an explorer child's session through the controller's factory.
 *
 * @param ctx     The controller.
 * @param parent  Delegating task.
 * @param state   The child's working state.
 * @return The session; NULL with a pending error.
 */

static SessionHandle *explorer_session(void *ctx, AgentContext *parent,
					       WorkingState *state)
{
	TaskController *self = static_cast<TaskController*>(ctx);

	return self->child_session_factory(self->child_session_factory_ctx, AGENT_ROLE_EXPLORER,
					   parent, state);
}

/**
 * @brief Opens a reviewer child's session through the controller's factory.
 *
 * @param ctx     The controller.
 * @param parent  Delegating task.
 * @param state   The child's working state.
 * @return The session; NULL with a pending error.
 */

static SessionHandle *reviewer_session(void *ctx, AgentContext *parent,
					       WorkingState *state)
{
	TaskController *self = static_cast<TaskController*>(ctx);

	return self->child_session_factory(self->child_session_factory_ctx, AGENT_ROLE_REVIEWER,
					   parent, state);
}

/**
 * @brief What the explorer's delegation handler works with.
 */

struct explore_job {
	TaskController *controller;
	ExplorationService *service;
	ExplorationRequest *typed;
	AgentContext *context;
	Vec *tools; /**< ToolDefinition * */
};

/**
 * @brief Runs the explorer inside its delegated budget.
 *
 * @param ctx            The struct explore_job.
 * @param child_request  The delegation served.
 * @param child_budget   Budget carved out for the child.
 * @return The delegation result; NULL with a pending error.
 */

static DelegationResult *explore_handler(void *ctx,
						 const DelegationRequest *child_request,
						 BudgetManager *child_budget)
{
	struct explore_job *job = static_cast<struct explore_job*>(ctx);
	ExplorationReport *report;
	enum delegation_status status;

	report = job->service->explore(job->typed, job->context, job->tools,
					     job->controller->tool_executor,
					     job->controller->tool_executor_ctx, child_budget);
	if (!report)
		return NULL;

	switch (report->status) {
	case EXPLORATION_STATUS_COMPLETED:
		status = DELEGATION_STATUS_COMPLETED;
		break;
	case EXPLORATION_STATUS_PARTIAL:
		status = DELEGATION_STATUS_PARTIAL;
		break;
	case EXPLORATION_STATUS_BUDGET_EXHAUSTED:
		status = DELEGATION_STATUS_BUDGET_EXHAUSTED;
		break;
	case EXPLORATION_STATUS_CANCELLED:
		status = DELEGATION_STATUS_CANCELLED;
		break;
	default:
		status = DELEGATION_STATUS_FAILED;
	}

	return DelegationResult::create(child_request->delegation_id, AGENT_ROLE_EXPLORER, status,
				     spv_ptr(report, "exploration_report"),
				     report->evidence_references,
				     DelegationUsage::create(report->model_calls, report->tool_calls, 0,
							  0),
				     report->terminal_reason, report->uncertainties, NULL);
}

/**
 * @brief Delegates repository discovery to a read-only explorer child.
 *
 * The explorer's budgets are bounded by the parent's, and its context by the
 * trusted role's child context.
 *
 * @param self     Controller.
 * @param request  The task.
 * @return The report, or NULL when the child produced none; test sp_err().
 */

static ExplorationReport *explore(TaskController *self,
					  TaskRequest *request)
{
	AgentContext *context = request->context;
	struct agent_roles_explorer_role_opts role_opts = { 0 };
	struct exploration_request_opts typed_opts = { 0 };
	struct delegation_request_opts generic_opts = DELEGATION_REQUEST_OPTS_DEFAULT;
	struct explore_job *job = SP_NEW(struct explore_job);
	DelegationRequest *generic;
	DelegationManager *manager;
	DelegationResult *delegated;
	AgentRoleSpec *role;

	role_opts.max_model_turns = bounded(2, 8, context->max_model_rounds);
	role_opts.max_tool_calls = bounded(4, 16, context->max_tool_actions);
	role_opts.context_limit = bounded(INT64_MIN, 32768, context->context_limit);

	role = agent_roles_explorer_role(&role_opts);
	if (!role || role->validate_registry(self->registry) < 0)
		return NULL;

	job->controller = self;
	job->context = context;
	job->service = ExplorationService::create(self->runtime, role,
					       self->child_session_factory ? explorer_session :
									     NULL,
					       self, NULL, NULL);

	typed_opts.scope = request->project_scope;
	typed_opts.expected_deliverable = "Locate relevant implementation, call chains, and tests";
	job->typed = ExplorationRequest::create(context->task_id(), request->objective,
					     &typed_opts);
	if (!job->typed)
		return NULL;

	job->tools = self->registry->definitions_for_model("explorer",
							 role->allowed_tool_names, NULL);

	generic_opts.context_budget = role->context_limit;
	generic_opts.model_turn_budget = role->max_model_turns;
	generic_opts.tool_call_budget = role->max_tool_calls;
	generic = DelegationRequest::create(context->task_id(), AGENT_ROLE_EXPLORER,
					 request->objective, request->project_scope,
					 Strv::of("objective", "project_rules",
						    "selected_known_facts", NULL),
					 "ExplorationReport", &generic_opts);
	if (!generic)
		return NULL;

	manager = DelegationManager::create(NULL);
	if (manager->register_(AGENT_ROLE_EXPLORER, explore_handler, job) < 0)
		return NULL;

	delegated = manager->delegate(generic, context);
	if (!delegated)
		return NULL;

	return static_cast<ExplorationReport*>(spv_as_ptr(delegated->deliverable));
}

/**
 * @brief What the reviewer's delegations work with.
 */

struct review_job {
	TaskController *controller;
	TaskRequest *request;
	ReviewService *service;
	AgentContext *context;
	Vec *tools;		/**< ToolDefinition * */
	ReviewRequest *typed;	/**< the request of the delegation running */
};

/**
 * @brief Runs the reviewer inside its delegated budget.
 *
 * @param ctx            The struct review_job.
 * @param child_request  The delegation served.
 * @param child_budget   Budget carved out for the child.
 * @return The delegation result; NULL with a pending error.
 */

static DelegationResult *review_handler(void *ctx,
						const DelegationRequest *child_request,
						BudgetManager *child_budget)
{
	struct review_job *job = static_cast<struct review_job*>(ctx);
	ReviewResult *result;
	enum delegation_status status;

	result = job->service->review(job->typed, job->context, job->tools,
				       job->controller->tool_executor,
				       job->controller->tool_executor_ctx, child_budget);
	if (!result)
		return NULL;

	if (result->status == REVIEW_EXECUTION_STATUS_COMPLETED)
		status = DELEGATION_STATUS_COMPLETED;
	else if (result->status == REVIEW_EXECUTION_STATUS_BUDGET_EXHAUSTED)
		status = DELEGATION_STATUS_BUDGET_EXHAUSTED;
	else if (result->status == REVIEW_EXECUTION_STATUS_CANCELLED)
		status = DELEGATION_STATUS_CANCELLED;
	else if (result->verdict == REVIEW_VERDICT_BLOCKED)
		status = DELEGATION_STATUS_BLOCKED;
	else
		status = DELEGATION_STATUS_FAILED;

	return DelegationResult::create(
		child_request->delegation_id, AGENT_ROLE_REVIEWER, status,
		spv_ptr(result, "review_result"), result->evidence_references,
		DelegationUsage::create(result->model_calls, result->tool_calls, 0, 0),
		result->terminal_reason, NULL,
		status == DELEGATION_STATUS_COMPLETED ? NULL :
							Strv::of(result->terminal_reason, NULL));
}

/**
 * @brief Delegates one independent review of the current generation.
 *
 * @param job                   The reviewer's job.
 * @param current_verification  Completion evaluation the review sees.
 * @return The review, or NULL when the child produced none; test sp_err().
 */

static ReviewResult *delegate_review(struct review_job *job,
					     const CompletionEvaluation *current_verification)
{
	TaskController *self = job->controller;
	AgentContext *context = job->context;
	struct delegation_request_opts generic_opts = DELEGATION_REQUEST_OPTS_DEFAULT;
	DelegationRequest *generic;
	DelegationManager *manager;
	DelegationResult *delegated;
	DiffEvidence *diff;

	if (self->diff_provider) {
		diff = self->diff_provider(self->diff_provider_ctx, context);
		if (!diff)
			return NULL;
	} else {
		diff = DiffEvidence::create(
			"unavailable",
			context->working_state->relevant_files()->sorted(), "", 0,
			false);
		diff->limitation = "no diff provider configured";
	}

	job->typed = reviewer_review_request_from_parent(context, diff, current_verification,
							 job->request->project_rules);
	if (!job->typed)
		return NULL;

	generic_opts.context_budget = job->typed->context_limit;
	generic_opts.model_turn_budget = job->typed->max_model_turns;
	generic_opts.tool_call_budget = job->typed->max_tool_calls;
	generic = DelegationRequest::create(context->task_id(), AGENT_ROLE_REVIEWER,
					 "Independently review current-generation implementation",
					 job->typed->changed_files(),
					 Strv::of("requirements", "grounded_diff",
						    "verification_evidence", NULL),
					 "ReviewResult", &generic_opts);
	if (!generic)
		return NULL;

	manager = DelegationManager::create(NULL);
	if (manager->register_(AGENT_ROLE_REVIEWER, review_handler, job) < 0)
		return NULL;

	delegated = manager->delegate(generic, context);
	if (!delegated)
		return NULL;

	return static_cast<ReviewResult*>(spv_as_ptr(delegated->deliverable));
}

/**
 * @brief Has an independent reviewer judge the change, with at most one bounded repair.
 *
 * @param self          Controller.
 * @param request       The task.
 * @param planning      The task's planning service.
 * @param agent_result  The agent's result; replaced by the merged one after a repair.
 * @param verification  Completion evaluation; replaced by the final one.
 * @param result        Receives the review, or NULL when none was produced.
 * @return 0; -1 with a pending error.
 */

static int review(TaskController *self, TaskRequest *request,
		  PlanningService *planning, AgentResult **agent_result,
		  CompletionEvaluation **verification, ReviewResult **result)
{
	AgentContext *context = request->context;
	struct agent_roles_reviewer_role_opts role_opts = { 0 };
	struct review_job *job = SP_NEW(struct review_job);
	ReviewRepairPolicy *repair_policy;
	AgentRoleSpec *role;
	ReviewResult *current;

	*result = NULL;
	role_opts.max_model_turns = bounded(2, 8, context->max_model_rounds);
	role_opts.max_tool_calls = bounded(4, 16, context->max_tool_actions);
	role_opts.context_limit = bounded(INT64_MIN, 32768, context->context_limit);

	role = agent_roles_reviewer_role(&role_opts);
	if (!role || role->validate_registry(self->registry) < 0)
		return -1;

	job->controller = self;
	job->request = request;
	job->context = context;
	job->service = ReviewService::create(self->runtime, role,
					  self->child_session_factory ? reviewer_session : NULL,
					  self, NULL, NULL);
	job->tools = self->registry->definitions_for_model("reviewer",
							 role->allowed_tool_names, NULL);

	current = delegate_review(job, *verification);
	if (!current && sp_err())
		return -1;

	repair_policy = self->review_repair_policy ?
				self->review_repair_policy :
				ReviewRepairPolicy::create(request->enable_review_repair ? 1 : 0);
	if (!repair_policy)
		return -1;

	if (current && repair_policy->allows(0, current) &&
	    !cancelled(context) &&
	    context->working_state->current_round < context->max_model_rounds) {
		PlanStep *active = context->working_state->current_step();
		int64_t generation;
		AgentResult *repair;

		if (active &&
		    PlanningService::revise_step(
			    context, active->step_id, "Independent review after bounded repair",
			    "independent reviewer requested current-generation repair",
			    active->status != PLAN_STEP_STATUS_COMPLETED ?
				    active->status :
				    PLAN_STEP_STATUS_ACTIVE) < 0)
			return -1;

		generation = context->working_state->mutation_generation;

		if (harness_says(context, "Address the blocking findings in the current structured "
					  "review feedback. Make one bounded repair, then run "
					  "meaningful verification. Do not address non-blocking style "
					  "preferences.") < 0)
			return -1;

		repair = self->runtime->run(context, true);
		if (!repair)
			return -1;

		if (repair->terminal_status != TERMINAL_STATUS_FAILED &&
		    !sp_empty(repair->final_response))
			*agent_result = merge(*agent_result, repair);

		if (context->working_state->mutation_generation > generation) {
			if (!PlanningService::advance(context, "mutation", mutation_ids(context)) &&
			    sp_err())
				return -1;

			if (self->verification_runner &&
			    !verify(self, context, *agent_result, "review_repair") && sp_err())
				return -1;

			*verification = context->verification_policy->evaluate_completion(context->working_state);
			if (!*verification ||
			    advance_verification(planning, context, *verification) < 0)
				return -1;

			current = delegate_review(job, *verification);
			if (!current && sp_err())
				return -1;
		}
	}

	*verification = context->verification_policy->evaluate_completion(
								context->working_state);
	if (!*verification)
		return -1;

	if (current && self->review_policy->completion_allowed(
							context->working_state, *verification) &&
	    !PlanningService::advance(context, "review", Strv::of(current->review_id, NULL)) &&
	    sp_err())
		return -1;

	*result = current;

	return 0;
}

/**
 * @brief Runs the acceptance bench and tells the observer its verdict.
 *
 * @param self     Controller.
 * @param context  Task whose tree is judged.
 * @param result   The agent result the verdict applies to.
 * @param source   Which pass runs it.
 * @return The verdict as a bool value, or NULL when nothing ran; test sp_err().
 */

static sp_val *verify(TaskController *self, AgentContext *context,
		      AgentResult *result, const char *source)
{
	sp_val *verdict = NULL;

	if (self->verification_runner) {
		verdict = self->verification_runner(self->verification_runner_ctx, context);
		if (!verdict && sp_err())
			return NULL;
	}

	if (verdict && !spv_is_none(verdict) && self->bench_observer)
		self->bench_observer(self->bench_observer_ctx, context, result, spv_truthy(verdict),
				     source);

	return spv_is_none(verdict) ? NULL : verdict;
}

/**
 * @brief Closes the verification step with the passing checks of the current generation.
 *
 * @param planning      The task's planning service.
 * @param context       Task.
 * @param verification  Completion evaluation; only VERIFIED advances.
 * @return 0; -1 with a pending error.
 */

static int advance_verification(PlanningService *planning, AgentContext *context,
				const CompletionEvaluation *verification)
{
	const WorkingState *state = context->working_state;
	Strv *evidence = Strv::create();
	size_t i;

	if (verification->status != COMPLETION_VERIFICATION_STATUS_VERIFIED)
		return 0;

	for (i = 0; i < state->verifications->len; i++) {
		const VerificationRecord *item =
			SP_VEC_AT(VerificationRecord, state->verifications, i);

		if (item->mutation_generation == state->mutation_generation &&
		    item->outcome == VERIFICATION_OUTCOME_PASSED)
			evidence->push(item->verification_id);
	}

	if (evidence->len && !PlanningService::advance(context, "verification", evidence) &&
	    sp_err())
		return -1;

	return 0;
}

/**
 * @brief Carries the first run's transcript and modifications into a repair's result.
 *
 * @param original  The first run's result.
 * @param newer     The repair's result.
 * @return newer.
 */

static AgentResult *merge(AgentResult *original, AgentResult *newer)
{
	Strv *transcript = Strv::create();

	if (original->transcript)
		transcript->extend(original->transcript);

	if (newer->transcript)
		transcript->extend(newer->transcript);

	newer->transcript = transcript;
	newer->did_modify = original->did_modify || newer->did_modify;

	return newer;
}

/**
 * @brief Reports a training capture failure to the observer and clears it.
 *
 * Only ordinary errors are absorbed; an interruption stays pending.
 *
 * @param context  Task.
 * @param stage    Which capture step failed.
 * @return True when the error was absorbed.
 */

static bool capture_failed(AgentContext *context, const char *stage)
{
	const char *category;

	if (!sp_err_is(&Exception))
		return false;

	category = sp_err_type()->name;
	sp_err_clear();

	if (context->observer)
		context->observer->notice("training_capture_error",
					  spv_dict_of("stage", spv_str(stage),
						      "error_category", spv_str(category), NULL));

	return true;
}

/**
 * @brief Finalises the training episode and derives its artifacts.
 *
 * Candidate artifacts are small and immutable; trainer files remain a
 * separate job. Each step's failure is reported and the next one still runs.
 *
 * @param context       Task with a training recorder.
 * @param status        How it ended.
 * @param result        The agent's result.
 * @param verification  Completion evaluation.
 * @param review        The review, or NULL.
 * @return 0; -1 with an interruption pending.
 */

static int capture_training(AgentContext *context, enum task_status status,
			    AgentResult *result,
			    const CompletionEvaluation *verification,
			    const ReviewResult *review)
{
	TrainingStore *store = context->training_recorder->store;
	TrainingEpisode *episode;
	bool export_prohibited;

	episode = context->training_recorder->finalize(context->working_state, task_status_str(status),
		runtime_terminal_reason_str(result->terminal_reason),
		completion_verification_status_str(verification->status),
		context->checkpoint ? Checkpoint::status_str(context->checkpoint->status) : NULL,
		result->final_response, review ? review_verdict_str(review->verdict) : NULL,
		context->budget_manager ? context->budget_manager->to_val() : spv_dict(),
		context->standard_source_ids_used ? context->standard_source_ids_used->sorted() :
						    Strv::create());

	if (!episode) {
		if (sp_err() && !capture_failed(context, "finalize"))
			return -1;

		return 0;
	}

	export_prohibited = spv_truthy(spv_get(episode->training_metadata,
					       "standard_export_prohibited"));

	if (!export_prohibited) {
		SftDatasetBuilder *sft = SftDatasetBuilder::create(store, NULL, NULL, NULL);

		if ((!sft || !sft->persist_episode_candidates(episode)) &&
		    sp_err() && !capture_failed(context, "sft_derivation"))
			return -1;
	}

	if (!export_prohibited) {
		PreferenceDatasetBuilder *preference =
			PreferenceDatasetBuilder::create(store, NULL, NULL, NULL);

		if ((!preference || preference->index_episode(episode) < 0) &&
		    sp_err() && !capture_failed(context, "preference_derivation"))
			return -1;
	}

	{
		TrainingReadinessIndex *readiness = TrainingReadinessIndex::create(store->root);

		if ((!readiness || readiness->update_episode(episode) < 0) &&
		    sp_err() && !capture_failed(context, "readiness_update"))
			return -1;
	}

	return 0;
}

/**
 * @brief Assembles a task result and finalises learning and training capture.
 *
 * Failures of the training capture are reported to the observer and never
 * fail the task.
 *
 * @param request       The task.
 * @param status        How it ended.
 * @param result        The agent's result.
 * @param verification  Completion evaluation; NULL evaluates the working state now.
 * @param review        Review result; may be NULL.
 * @param exploration   Exploration report; may be NULL.
 * @param warnings      Gate warnings; NULL for none.
 * @return The result; NULL with a pending error.
 */

TaskResult *TaskController::result(TaskRequest *request, enum task_status status,
					   AgentResult *result,
					   CompletionEvaluation *verification,
					   ReviewResult *review,
					   ExplorationReport *exploration,
					   const Strv *warnings)
{
	AgentContext *context = request->context;
	TaskResult *task_result;

	if (!verification) {
		verification = context->verification_policy->evaluate_completion(
								       context->working_state);
		if (!verification)
			return NULL;
	}

	task_result = TaskResult::create();
	task_result->task_id = context->task_id();
	task_result->session_id = context->session_id();
	task_result->status = status;
	task_result->final_response = result->final_response;
	task_result->working_state = context->working_state;
	task_result->agent_result = result;
	task_result->verification = verification;
	task_result->review = review;
	task_result->exploration = exploration;
	task_result->checkpoint_status =
		context->checkpoint ? Checkpoint::status_str(context->checkpoint->status) : NULL;
	task_result->budget = context->budget_manager ?
				      context->budget_manager->to_val() :
				      spv_dict();
	task_result->terminal_reason = runtime_terminal_reason_str(result->terminal_reason);
	if (warnings)
		task_result->warnings = warnings->copy();

	if (context->trajectory_learning_collector)
		trajectory_learning_finalize_context(context, result, task_status_str(status));

	if (context->training_recorder &&
	    capture_training(context, status, result, verification, review) < 0)
		return NULL;

	return task_result;
}
