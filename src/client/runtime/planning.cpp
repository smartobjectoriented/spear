/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic planning policy and grounded working-state plan operations.
 */

#include <client/runtime/planning.h>
#include <client/agent/integration/agent_context.h>
#include <client/evidence/agent_recording.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <common/sp_re.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>

static const char COMPLEX[] =
	"\\b(architecture|architectural|migration|migrate|refactor|rework|"
	"multi[ -]?file|across .*files|build.*test|test.*fix|dependencies|"
	"multiple steps|implement .* and .*test)\\b";

static const char KNOWN_FILE[] = "(?:^|\\s)[\\w./-]+\\.[A-Za-z0-9]{1,8}(?=\\s|$|[:,])";

/**
 * @brief The policy holds no state; the member only gives the struct a size.
 */

struct planning_policy {
	char unused;
};

/**
 * @brief The service holds no state; the member only gives the struct a size.
 */

struct planning_service {
	char unused;
};

/**
 * @brief Builds a planning decision.
 *
 * @param should_plan  Whether the task gets a plan.
 * @param reason       Why.
 * @return The decision.
 */

static struct planning_decision *planning_decision_new(bool should_plan, const char *reason)
{
	struct planning_decision *self = SP_NEW(struct planning_decision);

	self->should_plan = should_plan;
	self->reason = reason;

	return self;
}

/**
 * @brief Creates the planning policy.
 *
 * @return The policy; it holds no state.
 */

struct planning_policy *planning_policy_new(void)
{
	return SP_NEW(struct planning_policy);
}

/**
 * @brief Decides whether an objective calls for a plan.
 *
 * Exploration, several acceptance criteria or wording that announces ordered
 * multi-step work trigger a plan; naming a file does not.
 *
 * @param self                  Policy.
 * @param objective             Text of the request.
 * @param acceptance_criteria   Criteria of the task; NULL means none.
 * @param exploration_required  Whether an exploration runs first.
 * @param known_files           Files already identified; NULL means none.
 * @return The decision.
 */

struct planning_decision *planning_policy_decide(const struct planning_policy *self,
						 const char *objective,
						 const struct sp_strv *acceptance_criteria,
						 bool exploration_required,
						 const struct sp_strv *known_files)
{
	if (exploration_required)
		return planning_decision_new(true, "exploration-dependent task");

	if (acceptance_criteria && acceptance_criteria->len >= 2)
		return planning_decision_new(true, "multiple acceptance criteria");

	if (sp_re_search_p(COMPLEX, SP_RE_I | SP_RE_S, objective))
		return planning_decision_new(true, "ordered multi-step task");

	/*
	 * Naming a file means the work has one known location, which needs no
	 * plan; the default below is likewise not to plan.
	 */

	if ((known_files && known_files->len) || sp_re_search_p(KNOWN_FILE, 0, objective))
		return planning_decision_new(false, "simple known-location task");

	return planning_decision_new(false, "no deterministic planning trigger");
}

/**
 * @brief Creates a plan step definition.
 *
 * @param step_id              Identifier, unique in the plan.
 * @param objective            What the step achieves.
 * @param dependencies         Steps that must close first; NULL means none.
 * @param completion_criteria  What closes the step; NULL means none.
 * @param requires_evidence    Whether closing it needs evidence; callers
 *                             without a preference pass true.
 * @return The definition.
 */

struct plan_step_definition *plan_step_definition_new(const char *step_id, const char *objective,
						      const struct sp_strv *dependencies,
						      const struct sp_strv *completion_criteria,
						      bool requires_evidence)
{
	struct plan_step_definition *self = SP_NEW(struct plan_step_definition);

	self->step_id = step_id;
	self->objective = objective;
	self->dependencies = dependencies ? sp_strv_copy(dependencies) : sp_strv_new();
	self->completion_criteria = completion_criteria ? sp_strv_copy(completion_criteria)
							: sp_strv_new();
	self->requires_evidence = requires_evidence;

	return self;
}

/**
 * @brief Builds the outcome of a planning call.
 *
 * @param created  Whether a plan was recorded.
 * @param steps    struct plan_step_definition * items; NULL for none.
 * @param error    Why nothing was recorded; NULL when created.
 * @return The result.
 */

static struct plan_creation_result *plan_creation_result_new(bool created, struct sp_vec *steps,
							     const char *error)
{
	struct plan_creation_result *self = SP_NEW(struct plan_creation_result);

	self->created = created;
	self->steps = steps ? steps : sp_vec_new();
	self->error = error;

	return self;
}

/**
 * @brief Creates the planning service.
 *
 * @return The service; it holds no state.
 */

struct planning_service *planning_service_new(void)
{
	return SP_NEW(struct planning_service);
}

/**
 * @brief Names the type of a decoded JSON value in the wording of type errors.
 *
 * @param v  Any decoded value.
 * @return The type name, e.g. "NoneType" or "dict".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Reads obj[key] from a decoded JSON value, failing as indexing fails.
 *
 * @param obj  Value indexed.
 * @param key  Key looked up.
 * @param out  Receives the value; NULL stands for a JSON null.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when obj is a dict without the key.
 * @exception TypeError when obj cannot be indexed by a string.
 */

static int subscript(const sp_val *obj, const char *key, sp_val **out)
{
	switch (spv_kind(obj)) {
	case SPV_DICT:
		if (!spv_has(obj, key))
			return SP_RAISE_INT(&KeyError, "%s", sp_repr(key));

		*out = spv_get(obj, key);

		return 0;
	case SPV_LIST:
		return SP_RAISE_INT(&TypeError, "list indices must be integers or slices, not str");
	case SPV_STR:
		return SP_RAISE_INT(&TypeError, "string indices must be integers, not 'str'");
	default:
		return SP_RAISE_INT(&TypeError, "'%s' object is not subscriptable",
				    type_name(obj));
	}
}

/**
 * @brief Writes every item of a decoded JSON collection as text.
 *
 * A string yields its characters and a dict its keys, as iterating them does.
 *
 * @param value  Collection read.
 * @return The texts; NULL with a pending error.
 * @exception TypeError when the value cannot be iterated.
 */

static struct sp_strv *texts_of(const sp_val *value)
{
	struct sp_strv *texts = sp_strv_new();
	const char *key, *p;
	sp_val *item;

	switch (spv_kind(value)) {
	case SPV_LIST:
		SPV_LIST_FOREACH(value, item)
			sp_strv_push(texts, spv_to_str(item));

		return texts;
	case SPV_DICT:
		SPV_DICT_FOREACH(value, key, item)
			sp_strv_push(texts, key);

		return texts;
	case SPV_STR:
		for (p = spv_as_str(value); *p;) {
			const char *start = p;

			sp_utf8_next(&p);
			sp_strv_push(texts, sp_strndup(start, (size_t)(p - start)));
		}

		return texts;
	default:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(value)));
	}
}

/**
 * @brief Reads the plan a model returned into step definitions.
 *
 * Every step is read before any is returned, so a fault anywhere fails the
 * whole plan.
 *
 * @param text           The model's answer.
 * @param maximum_steps  Largest plan accepted.
 * @return struct plan_step_definition * items; NULL with a pending error.
 * @exception JSONDecodeError when the answer is not JSON.
 * @exception KeyError, TypeError, ValueError when it is not a valid plan.
 */

static struct sp_vec *parse_plan(const char *text, int64_t maximum_steps)
{
	struct sp_strv *dependencies, *criteria;
	sp_val *raw, *rows, *row, *step_id, *objective, *value;
	struct sp_vec *steps = sp_vec_new();
	bool requires_evidence;

	raw = sp_json_loads(text);
	if (sp_err())
		return NULL;

	if (subscript(raw, "steps", &rows) < 0)
		return NULL;

	if (!spv_is_list(rows) || spv_len(rows) <= 1 || (int64_t)spv_len(rows) > maximum_steps)
		return static_cast<struct sp_vec*>(sp_raise(&ValueError, "plan must contain 2-8 steps"));

	SPV_LIST_FOREACH(rows, row) {
		if (subscript(row, "step_id", &step_id) < 0 ||
		    subscript(row, "objective", &objective) < 0)
			return NULL;

		dependencies = spv_has(row, "dependencies")
			     ? texts_of(spv_get(row, "dependencies")) : sp_strv_new();
		if (!dependencies)
			return NULL;

		criteria = spv_has(row, "completion_criteria")
			 ? texts_of(spv_get(row, "completion_criteria")) : sp_strv_new();
		if (!criteria)
			return NULL;

		value = spv_get(row, "requires_evidence");
		requires_evidence = spv_has(row, "requires_evidence") ? spv_truthy(value) : true;

		sp_vec_push(steps, plan_step_definition_new(spv_to_str(step_id),
							    spv_to_str(objective), dependencies,
							    criteria, requires_evidence));
	}

	return steps;
}

/**
 * @brief Charges the planning call to the budget before it is made.
 *
 * @param budget  Budget of the task; NULL charges nothing.
 * @return 0, or -1 with a pending error.
 * @exception BudgetExceeded when the call does not fit.
 */

static int charge_call(struct budget_manager *budget)
{
	if (!budget)
		return 0;

	if (budget_manager_consume(budget, BUDGET_KIND_PRIMARY_MODEL_CALLS, 1, false) < 0)
		return -1;

	return budget_manager_consume(budget, BUDGET_KIND_MODEL_TURNS, 1, false);
}

/**
 * @brief Charges the tokens of the planning call, estimating unreported ones.
 *
 * @param budget         Budget of the task; NULL charges nothing.
 * @param prompt         The request sent.
 * @param turn           The model's turn.
 * @param input_tokens   Reported prompt tokens, an int, or NULL.
 * @param output_tokens  Reported completion tokens, an int, or NULL.
 * @return 0, or -1 with a pending error.
 * @exception BudgetExceeded when the tokens do not fit.
 */

static int charge_tokens(struct budget_manager *budget, const sp_val *prompt,
			 const struct model_turn *turn, const sp_val *input_tokens,
			 const sp_val *output_tokens)
{
	int64_t amount;

	if (!budget)
		return 0;

	amount = spv_as_int(input_tokens, 0);
	if (!amount)
		amount = (int64_t)strlen(sp_json_dumps(prompt)) / 4 + 1;

	if (budget_manager_consume(budget, BUDGET_KIND_INPUT_TOKENS, amount, !input_tokens) < 0)
		return -1;

	amount = spv_as_int(output_tokens, 0);
	if (!amount)
		amount = (int64_t)sp_cplen(turn->text) / 4 + 1;

	return budget_manager_consume(budget, BUDGET_KIND_OUTPUT_TOKENS, amount, !output_tokens);
}

/**
 * @brief Runs the planning completion inside the observer's model activity.
 *
 * Planning runs with no tools at all: it may propose work, never do it.
 *
 * @param context  Runtime context of the task.
 * @param prompt   The request, sent as sorted JSON.
 * @return The turn; NULL with a pending error.
 */

static struct model_turn *complete_plan(struct agent_context *context, const sp_val *prompt)
{
	struct runtime_observer *observer = context->observer;
	struct runtime_observer_activity *activity;
	struct conversation_message *message;
	struct model_turn *turn = NULL;
	struct sp_err_state *pending;
	struct sp_vec *conversation;

	activity = observer->model_activity(observer->self, "Planning…");
	if (!activity)
		return NULL;

	message = conversation_message_of(
		"user", NULL,
		text_block_new(sp_json_dumps_ex(prompt, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1)),
		NULL);

	if (message) {
		conversation = sp_vec_new();
		sp_vec_push(conversation, message);
		turn = model_backend_complete(
			context->backend,
			"Create a concise implementation plan without mutating anything.",
			conversation, sp_vec_new(), false, activity->tick, activity->tick_ctx);
	}

	pending = sp_err_fetch();
	observer->model_activity_end(observer->self, activity);
	sp_err_restore(pending);

	return turn;
}

/**
 * @brief The first of the given usage counters the provider reported.
 *
 * Each provider spells its counters its own way.
 *
 * @param usage  Dict of counters, or NULL.
 * @param first  Preferred name.
 * @param other  Alternative name.
 * @return The count, an int that is not a bool; NULL when neither is there.
 */

static sp_val *usage_count(const sp_val *usage, const char *first, const char *other)
{
	sp_val *value = spv_get(usage, first);

	if (spv_is_int(value))
		return value;

	value = spv_get(usage, other);

	return spv_is_int(value) ? value : NULL;
}

/**
 * @brief Asks the model for a plan and records it when it validates whole.
 *
 * The call is charged to the context's budget before it is made, traced, and
 * persisted as a session event. Budget exhaustion, a model failure and a
 * malformed plan are reported in the result, never raised.
 *
 * @param self           Service.
 * @param context        Runtime context of the task.
 * @param maximum_steps  Largest plan accepted; see PLANNING_DEFAULT_MAXIMUM_STEPS.
 * @return The result; NULL with a pending error when tracing or persisting
 *         the plan fails.
 */

struct plan_creation_result *planning_service_create(struct planning_service *self,
						     struct agent_context *context,
						     int64_t maximum_steps)
{
	struct working_state *state = context->working_state;
	struct budget_manager *budget = context->budget_manager;
	const char *task_id = agent_context_task_id(context);
	sp_val *prompt, *input_tokens, *output_tokens;
	struct trace_fields fields;
	struct model_turn *turn;
	struct trace_span *span;
	struct sp_vec *steps;
	const char *message;

	if (state->plan_steps->len)
		return plan_creation_result_new(false, NULL, "plan already exists");

	/*
	 * The call is charged before it is made, so an exhausted budget stops
	 * planning rather than being noticed once the tokens are spent.
	 */

	if (charge_call(budget) < 0) {
		if (!sp_err_is(&BudgetExceeded))
			return NULL;

		message = sp_err_msg();
		fields = (struct trace_fields){
			.status = EVENT_STATUS_EXHAUSTED,
			.metadata = spv_dict_of("component", spv_str("planning"),
						"reason", spv_get(sp_err_payload(), "kind"),
						"raw_content_recorded", spv_bool(false), NULL),
		};
		sp_err_clear();
		trace_emitter_emit(context->trace, EVENT_TYPE_BUDGET_EXHAUSTED, task_id, &fields);

		return plan_creation_result_new(false, NULL, message);
	}

	fields = (struct trace_fields){
		.status = EVENT_STATUS_STARTED,
		.metadata = spv_dict_of("phase", spv_str("planning"), "tools_exposed", spv_int(0),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(context->trace, EVENT_TYPE_PLAN_CREATED, task_id, &fields);

	prompt = spv_dict_of(
		"objective", spv_str(state->objective),
		"constraints", spv_from_strv(state->user_constraints),
		"acceptance_criteria", spv_from_strv(state->acceptance_criteria),
		"requirements",
		spv_str("Return JSON only: {steps:[{step_id, objective, dependencies, "
			"completion_criteria, requires_evidence}]}. Use 2-8 ordered, "
			"small steps. Planning is read-only; do not claim work is complete."),
		NULL);

	fields = (struct trace_fields){
		.provider = context->provider,
		.model = context->model,
		.metadata = spv_dict_of("purpose", spv_str("planning"), "use_tools", spv_bool(false),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	span = trace_emitter_start_span(context->trace, EVENT_TYPE_MODEL_CALL_STARTED,
					EVENT_TYPE_MODEL_CALL_FINISHED,
					EVENT_TYPE_MODEL_CALL_FAILED, task_id, &fields);

	turn = complete_plan(context, prompt);
	if (!turn) {
		const struct sp_exc_type *type = sp_err_type();

		if (!sp_err_is(&Exception))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();
		fields = (struct trace_fields){ .provider = context->provider,
						.model = context->model };
		trace_span_fail(span, type, message, &fields);

		return plan_creation_result_new(false, NULL,
						sp_fmt("planning model failed: %s", type->name));
	}

	input_tokens = usage_count(turn->usage, "input_tokens", "prompt_tokens");
	output_tokens = usage_count(turn->usage, "output_tokens", "completion_tokens");

	if (charge_tokens(budget, prompt, turn, input_tokens, output_tokens) < 0) {
		if (!sp_err_is(&BudgetExceeded))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();
		fields = (struct trace_fields){ .error_category = "budget_exhausted" };
		trace_span_fail(span, NULL, message, &fields);

		return plan_creation_result_new(false, NULL, message);
	}

	/*
	 * The span is closed before the outcome is acted on, so a failed
	 * planning call is still a complete, well-formed trace.
	 */

	if (turn->stop_reason == STOP_REASON_ERROR) {
		fields = (struct trace_fields){ .error_category = "model_error" };
		trace_span_fail(span, NULL, sp_or(turn->error, "planning model failed"), &fields);
	} else {
		fields = (struct trace_fields){
			.provider = context->provider,
			.model = context->model,
			.input_tokens = input_tokens,
			.output_tokens = output_tokens,
			.metadata = spv_dict_of("purpose", spv_str("planning"),
						"use_tools", spv_bool(false), NULL),
		};
		trace_span_finish(span, &fields);
	}

	if (turn->stop_reason == STOP_REASON_ERROR)
		return plan_creation_result_new(false, NULL,
						sp_or(turn->error, "planning model failed"));

	/*
	 * A plan is applied only if it parses AND validates whole: a partially
	 * applied plan would leave the working state describing nothing.
	 */

	steps = parse_plan(turn->text, maximum_steps);
	if (!steps || planning_service_apply(context, steps) < 0) {
		if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) && !sp_err_is(&ValueError))
			return NULL;

		message = sp_fmt("malformed plan: %s", sp_err_msg());
		sp_err_clear();

		return plan_creation_result_new(false, NULL, message);
	}

	fields = (struct trace_fields){
		.status = EVENT_STATUS_OK,
		.metadata = spv_dict_of("step_count", spv_int((int64_t)steps->len),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(context->trace, EVENT_TYPE_PLAN_CREATED, task_id, &fields);

	if (recording_mixin_persist_session_event(
		    context, SESSION_EVENT_TYPE_PLAN_RECORDED,
		    spv_dict_of("step_count", spv_int((int64_t)steps->len),
				"planning_mode", spv_str("read_only"), NULL)) < 0)
		return NULL;

	return plan_creation_result_new(true, steps, NULL);
}

/**
 * @brief Validates the whole plan, then records it; never half of it.
 *
 * A dependency is accepted only when it names a step defined earlier, which
 * also rules out cycles.
 *
 * @param context  Runtime context of the task.
 * @param steps    struct plan_step_definition * items, in order.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when an identifier is blank or repeated, a dependency
 *            does not refer to an earlier step, or a completion criterion is
 *            blank.
 */

int planning_service_apply(struct agent_context *context, const struct sp_vec *steps)
{
	struct sp_map *existing = context->working_state->plan_steps;
	struct sp_set *known = sp_set_new();
	size_t i, j;

	/*
	 * `known` grows as the plan is walked, so a dependency is only accepted
	 * if it refers to a step already defined -- which also rules out cycles.
	 */

	for (i = 0; i < steps->len; i++) {
		const struct plan_step_definition *step =
			SP_VEC_AT(struct plan_step_definition, steps, i);

		if (sp_empty(sp_strip(step->step_id)) || sp_empty(sp_strip(step->objective)) ||
		    sp_set_has(known, step->step_id) || sp_map_has(existing, step->step_id))
			return SP_RAISE_INT(&ValueError, "plan step identifiers must be unique");

		for (j = 0; j < step->dependencies->len; j++)
			if (!sp_set_has(known, step->dependencies->items[j]))
				return SP_RAISE_INT(&ValueError,
						    "plan dependencies must refer to earlier steps");

		for (j = 0; j < step->completion_criteria->len; j++)
			if (sp_empty(sp_strip(step->completion_criteria->items[j])))
				return SP_RAISE_INT(&ValueError,
						    "plan completion criteria cannot be empty");

		sp_set_add(known, step->step_id);
	}

	/* Only now, with the whole plan proven consistent, is anything applied. */

	for (i = 0; i < steps->len; i++) {
		const struct plan_step_definition *step =
			SP_VEC_AT(struct plan_step_definition, steps, i);
		sp_val *data = spv_dict_of(
			"step_id", spv_str(step->step_id),
			"description", spv_str(step->objective),
			"dependencies", spv_from_strv(step->dependencies),
			"completion_criteria", spv_from_strv(step->completion_criteria),
			"requires_evidence", spv_bool(step->requires_evidence), NULL);

		if (!agent_context_apply_state_event(context, STATE_EVENT_TYPE_PLAN_STEP_ADDED,
						     STATE_SOURCE_HARNESS, data))
			return -1;
	}

	return 0;
}

/**
 * @brief Marks a plan step active.
 *
 * @param context  Runtime context of the task.
 * @param step_id  Step to start.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_start_step(struct agent_context *context, const char *step_id)
{
	sp_val *data = spv_dict_of("step_id", spv_str(step_id),
				   "status", spv_str(plan_step_status_str(PLAN_STEP_STATUS_ACTIVE)),
				   NULL);

	if (!agent_context_apply_state_event(context, STATE_EVENT_TYPE_PLAN_STEP_UPDATED,
					     STATE_SOURCE_HARNESS, data))
		return -1;

	return 0;
}

/**
 * @brief Marks a plan step completed, with the actions that prove it.
 *
 * @param context   Runtime context of the task.
 * @param step_id   Step to close.
 * @param evidence  Action identifiers; NULL means none.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_complete_step(struct agent_context *context, const char *step_id,
				   const struct sp_strv *evidence)
{
	sp_val *data = spv_dict_of(
		"step_id", spv_str(step_id),
		"status", spv_str(plan_step_status_str(PLAN_STEP_STATUS_COMPLETED)),
		"evidence_action_ids", spv_from_strv(evidence ? evidence : sp_strv_new()), NULL);

	if (!agent_context_apply_state_event(context, STATE_EVENT_TYPE_PLAN_STEP_UPDATED,
					     STATE_SOURCE_HARNESS, data))
		return -1;

	return 0;
}

/**
 * @brief Rewrites a plan step and traces the revision.
 *
 * @param context    Runtime context of the task.
 * @param step_id    Step to revise.
 * @param objective  New description of the step.
 * @param reason     Why it changes.
 * @param status     Status after the revision; callers without a preference
 *                   pass PLAN_STEP_STATUS_PENDING.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_revise_step(struct agent_context *context, const char *step_id,
				 const char *objective, const char *reason,
				 enum plan_step_status status)
{
	const char *status_name = plan_step_status_str(status);
	struct trace_fields fields;
	sp_val *data;

	data = spv_dict_of("step_id", spv_str(step_id), "description", spv_str(objective),
			   "reason", spv_str(reason), "status", spv_str(status_name), NULL);

	if (!agent_context_apply_state_event(context, STATE_EVENT_TYPE_PLAN_STEP_REVISED,
					     STATE_SOURCE_HARNESS, data))
		return -1;

	fields = (struct trace_fields){
		.status = EVENT_STATUS_OK,
		.metadata = spv_dict_of("step_id", spv_str(step_id),
					"status", spv_str(status_name),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(context->trace, EVENT_TYPE_PLAN_REVISED, agent_context_task_id(context),
			   &fields);

	return 0;
}

/**
 * @brief Activates the first pending step whose dependencies are all closed.
 *
 * A skipped dependency counts as closed.
 *
 * @param context  Runtime context of the task.
 * @return The identifier of the step started; NULL when none is ready, or
 *         with a pending error when the state event fails.
 */

const char *planning_service_start_next(struct agent_context *context)
{
	struct sp_map *plan_steps = context->working_state->plan_steps;
	struct trace_fields fields;
	struct plan_step *step;
	const char *step_id;
	size_t i;

	SP_MAP_FOREACH(plan_steps, step_id, step) {
		bool ready = true;

		if (step->status != PLAN_STEP_STATUS_PENDING)
			continue;

		/*
		 * A skipped dependency counts as closed: the step was deliberately
		 * not done, which is a decision, not an obstacle.
		 */

		for (i = 0; i < step->dependencies->len && ready; i++) {
			const char *item = step->dependencies->items[i];
			const struct plan_step *dependency = static_cast<const struct plan_step*>(sp_map_get(plan_steps, item));

			if (!dependency)
				return static_cast<const char*>(sp_raise(&KeyError, "%s", sp_repr(item)));

			ready = dependency->status == PLAN_STEP_STATUS_COMPLETED ||
				dependency->status == PLAN_STEP_STATUS_SKIPPED;
		}

		if (!ready)
			continue;

		/* The plan is keyed by step id, so the key is the step's own id. */

		if (planning_service_start_step(context, step_id) < 0)
			return NULL;

		fields = (struct trace_fields){
			.status = EVENT_STATUS_STARTED,
			.metadata = spv_dict_of("step_id", spv_str(step_id),
						"raw_content_recorded", spv_bool(false), NULL),
		};
		trace_emitter_emit(context->trace, EVENT_TYPE_PLAN_STEP_STARTED,
				   agent_context_task_id(context), &fields);

		return step_id;
	}

	return NULL;
}

/**
 * @brief Closes the active step if this evidence is the kind that step called for.
 *
 * The step's own wording decides what completes it. When it closes, the next
 * ready step is started.
 *
 * @param context        Runtime context of the task.
 * @param evidence_kind  "exploration", "mutation", "verification" or "review".
 * @param evidence       Action identifiers proving the step; NULL means none.
 * @return true when the active step was closed; false otherwise, with a
 *         pending error on failure.
 * @exception KeyError when the evidence kind is not one of the four.
 */

bool planning_service_advance(struct agent_context *context, const char *evidence_kind,
			      const struct sp_strv *evidence)
{
	static const char *const patterns[][2] = {
		{ "exploration", "locat|explor|inspect|discover|analy[sz]|understand" },
		{ "mutation", "implement|edit|modify|change|fix|refactor|migrat|write" },
		{ "verification", "test|verify|build|lint|check" },
		{ "review", "review|accept|final" },
	};
	struct plan_step *step = working_state_current_step(context->working_state);
	const char *pattern = NULL;
	struct trace_fields fields;
	size_t i;

	if (!step)
		return false;

	/*
	 * The step's own wording decides what would complete it, so evidence of
	 * the wrong kind advances nothing.
	 */

	for (i = 0; i < SP_ARRAY_LEN(patterns); i++)
		if (sp_streq(evidence_kind, patterns[i][0]))
			pattern = patterns[i][1];

	if (!pattern) {
		sp_raise(&KeyError, "%s", sp_repr(evidence_kind));

		return false;
	}

	if (!sp_re_search_p(pattern, SP_RE_I, step->description))
		return false;

	if (planning_service_complete_step(context, step->step_id, evidence) < 0)
		return false;

	fields = (struct trace_fields){
		.status = EVENT_STATUS_OK,
		.metadata = spv_dict_of("step_id", spv_str(step->step_id),
					"evidence_kind", spv_str(evidence_kind),
					"evidence_count",
					spv_int(evidence ? (int64_t)evidence->len : 0),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(context->trace, EVENT_TYPE_PLAN_STEP_COMPLETED,
			   agent_context_task_id(context), &fields);

	planning_service_start_next(context);
	if (sp_err())
		return false;

	return true;
}
