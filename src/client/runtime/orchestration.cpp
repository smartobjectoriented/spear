/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Constrained synchronous orchestration for the trusted explorer and
 * reviewer roles.
 *
 * The generic delegation contract wraps, rather than erases, their typed
 * deliverables. It supports no arbitrary role, no recursion, no parallelism
 * and never hands a child transcript to the parent.
 */

#include <time.h>

#include <client/runtime/orchestration.h>
#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/context/context_engine.h>
#include <client/evidence/agent_recording.h>
#include <client/exploration/progress_monitor.h>
#include <client/harness/tool_exposure.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <client/runtime/reviewer.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>

static const char *const delegation_status_names[] = {
	"completed", /* DELEGATION_STATUS_COMPLETED */
	"partial", /* DELEGATION_STATUS_PARTIAL */
	"failed", /* DELEGATION_STATUS_FAILED */
	"cancelled", /* DELEGATION_STATUS_CANCELLED */
	"blocked", /* DELEGATION_STATUS_BLOCKED */
	"budget_exhausted", /* DELEGATION_STATUS_BUDGET_EXHAUSTED */
};
static_assert(DELEGATION_STATUS_COMPLETED == 0 && DELEGATION_STATUS_PARTIAL == 1 &&
	      DELEGATION_STATUS_FAILED == 2 && DELEGATION_STATUS_CANCELLED == 3 &&
	      DELEGATION_STATUS_BLOCKED == 4 && DELEGATION_STATUS_BUDGET_EXHAUSTED == 5,
	      "the table follows the order of its enum");

static const char *const exploration_status_names[] = {
	"completed", /* EXPLORATION_STATUS_COMPLETED */
	"partial", /* EXPLORATION_STATUS_PARTIAL */
	"blocked", /* EXPLORATION_STATUS_BLOCKED */
	"failed", /* EXPLORATION_STATUS_FAILED */
	"cancelled", /* EXPLORATION_STATUS_CANCELLED */
	"stalled", /* EXPLORATION_STATUS_STALLED */
	"budget_exhausted", /* EXPLORATION_STATUS_BUDGET_EXHAUSTED */
};
static_assert(EXPLORATION_STATUS_COMPLETED == 0 && EXPLORATION_STATUS_PARTIAL == 1 &&
	      EXPLORATION_STATUS_BLOCKED == 2 && EXPLORATION_STATUS_FAILED == 3 &&
	      EXPLORATION_STATUS_CANCELLED == 4 && EXPLORATION_STATUS_STALLED == 5 &&
	      EXPLORATION_STATUS_BUDGET_EXHAUSTED == 6,
	      "the table follows the order of its enum");

/** The list fields of a report, in field order. */

static const char *const report_list_fields[] = {
	"key_findings", "relevant_files", "entry_points", "symbols",
	"call_chains", "tests", "architecture", "uncertainties",
	"unanswered_questions", "evidence_references", "files_inspected",
};

static const char REPOSITORY_INTENT[] =
	"\\b(architecture|codebase|repository|call[ -]?chain|entry point|"
	"across (?:multiple|several) files|where (?:is|are).*(?:implemented|defined))\\b";

static const char KNOWN_FILE[] = "(?:^|\\s)[\\w./-]+\\.[A-Za-z0-9]{1,8}(?=\\s|$|[:,])";

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary fixed point.
 */

static double monotonic_seconds(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Gives the serialized name of a delegation status.
 *
 * @param status  Delegation status.
 * @return The name used in records and traces, e.g. "budget_exhausted".
 */

const char *delegation_status_str(enum delegation_status status)
{
	if ((size_t)status >= SP_ARRAY_LEN(delegation_status_names))
		return NULL;

	return delegation_status_names[status];
}

/**
 * @brief Reads a delegation status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool delegation_status_parse(const char *text, enum delegation_status *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(delegation_status_names); i++) {
		if (sp_streq(text, delegation_status_names[i])) {
			*out = (enum delegation_status)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Creates a validated delegation request.
 *
 * @param parent_task_id             Task delegating the work.
 * @param role                       Trusted role to run.
 * @param objective                  What the child is asked.
 * @param scope                      Paths the work is limited to; NULL means none.
 * @param context_manifest           Names of what the child is given; NULL means none.
 * @param expected_deliverable_type  Name of the typed deliverable.
 * @param opts                       Optional fields; NULL means the defaults.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the role is neither explorer nor reviewer, the
 *            mode is not "safe", recursion is asked for, or a budget is not
 *            positive.
 */

struct delegation_request *delegation_request_new(const char *parent_task_id,
						  enum agent_role role, const char *objective,
						  const struct sp_strv *scope,
						  const struct sp_strv *context_manifest,
						  const char *expected_deliverable_type,
						  const struct delegation_request_opts *opts)
{
	static const struct delegation_request_opts defaults = DELEGATION_REQUEST_OPTS_DEFAULT;
	struct delegation_request *self = SP_NEW(struct delegation_request);
	int64_t smallest;

	if (!opts)
		opts = &defaults;

	self->parent_task_id = parent_task_id;
	self->role = role;
	self->objective = objective;
	self->scope = scope ? sp_strv_copy(scope) : sp_strv_new();
	self->context_manifest = context_manifest ? sp_strv_copy(context_manifest)
						  : sp_strv_new();
	self->expected_deliverable_type = expected_deliverable_type;
	self->tool_policy = opts->tool_policy ? opts->tool_policy : "trusted_role_default";
	self->execution_mode = opts->execution_mode ? opts->execution_mode : "safe";
	self->model_override = opts->model_override;
	self->context_budget = opts->context_budget;
	self->model_turn_budget = opts->model_turn_budget;
	self->tool_call_budget = opts->tool_call_budget;
	self->wall_time_ms = opts->wall_time_ms;
	self->cancellation_relationship = opts->cancellation_relationship
					? opts->cancellation_relationship : "parent_to_child";
	self->recursion_allowed = opts->recursion_allowed;
	self->delegation_id = opts->delegation_id ? opts->delegation_id
						  : sp_cat("delegate_", sp_uuid4_hex(), NULL);

	if (role != AGENT_ROLE_EXPLORER && role != AGENT_ROLE_REVIEWER)
		return static_cast<struct delegation_request*>(sp_raise(&ValueError, "delegation role is not trusted/supported"));

	if (!sp_streq(self->execution_mode, "safe") || self->recursion_allowed)
		return static_cast<struct delegation_request*>(sp_raise(&ValueError, "delegated roles must be safe and non-recursive"));

	smallest = self->context_budget;
	if (self->model_turn_budget < smallest)
		smallest = self->model_turn_budget;
	if (self->tool_call_budget < smallest)
		smallest = self->tool_call_budget;

	if (smallest < 1)
		return static_cast<struct delegation_request*>(sp_raise(&ValueError, "delegation budgets must be positive"));

	return self;
}

/**
 * @brief Creates a usage record.
 *
 * @param model_turns    Model turns spent.
 * @param tool_calls     Tool calls made.
 * @param input_tokens   Input tokens spent.
 * @param output_tokens  Output tokens spent.
 * @return The record.
 */

struct delegation_usage *delegation_usage_new(int64_t model_turns, int64_t tool_calls,
					      int64_t input_tokens, int64_t output_tokens)
{
	struct delegation_usage *self = SP_NEW(struct delegation_usage);

	self->model_turns = model_turns;
	self->tool_calls = tool_calls;
	self->input_tokens = input_tokens;
	self->output_tokens = output_tokens;

	return self;
}

/**
 * @brief Creates a delegation result.
 *
 * @param delegation_id        Identifier of the request answered.
 * @param role                 Role that ran.
 * @param status               How it ended.
 * @param deliverable          spv_ptr() of the typed deliverable, tagged with
 *                             its struct name; may be NULL.
 * @param evidence_references  References the deliverable cites; NULL means none.
 * @param usage                What was consumed.
 * @param terminal_reason      Why the child stopped.
 * @param uncertainties        What the child could not settle; NULL means none.
 * @param errors               Error texts; NULL means none.
 * @return The result.
 */

struct delegation_result *delegation_result_new(const char *delegation_id, enum agent_role role,
						enum delegation_status status,
						sp_val *deliverable,
						const struct sp_strv *evidence_references,
						struct delegation_usage *usage,
						const char *terminal_reason,
						const struct sp_strv *uncertainties,
						const struct sp_strv *errors)
{
	struct delegation_result *self = SP_NEW(struct delegation_result);

	self->delegation_id = delegation_id;
	self->role = role;
	self->status = status;
	self->deliverable = deliverable;
	self->evidence_references = evidence_references ? sp_strv_copy(evidence_references)
							: sp_strv_new();
	self->usage = usage ? usage : delegation_usage_new(0, 0, 0, 0);
	self->terminal_reason = terminal_reason;
	self->uncertainties = uncertainties ? sp_strv_copy(uncertainties) : sp_strv_new();
	self->errors = errors ? sp_strv_copy(errors) : sp_strv_new();

	return self;
}

/**
 * @brief Renders what the parent keeps of a delegation.
 *
 * Only a reference to the deliverable is recorded, never the deliverable
 * itself.
 *
 * @param self  Result.
 * @return A dict with the identifiers, status, deliverable reference,
 *         evidence references, usage, terminal reason and the two counts.
 */

sp_val *delegation_result_persistence_record(const struct delegation_result *self)
{
	const struct delegation_usage *usage = self->usage;
	const char *reference = NULL;
	const sp_val *deliverable = self->deliverable;

	/*
	 * Only a reference to the deliverable is persisted, never the
	 * deliverable itself: a child's transcript never reaches the parent.
	 */

	if (deliverable && sp_streq(deliverable->tag, "exploration_report"))
		reference = ((const struct exploration_report *)spv_as_ptr(deliverable))
				    ->exploration_id;
	else if (deliverable && sp_streq(deliverable->tag, "review_result"))
		reference = ((const struct review_result *)spv_as_ptr(deliverable))->review_id;

	return spv_dict_of(
		"delegation_id", spv_str(self->delegation_id),
		"role", spv_str(agent_role_str(self->role)),
		"status", spv_str(delegation_status_str(self->status)),
		"deliverable_reference", spv_str(sp_empty(reference) ? NULL : reference),
		"evidence_references", spv_from_strv(self->evidence_references),
		"usage", spv_dict_of("model_turns", spv_int(usage->model_turns),
				     "tool_calls", spv_int(usage->tool_calls),
				     "input_tokens", spv_int(usage->input_tokens),
				     "output_tokens", spv_int(usage->output_tokens), NULL),
		"terminal_reason", spv_str(self->terminal_reason),
		"uncertainty_count", spv_int((int64_t)self->uncertainties->len),
		"error_count", spv_int((int64_t)self->errors->len), NULL);
}

/**
 * @brief The registry holds no state: the trusted roles are fixed in code.
 */

struct trusted_role_registry {
	char unused;
};

/**
 * @brief Creates the registry of the explorer and reviewer roles.
 *
 * @return The registry.
 */

struct trusted_role_registry *trusted_role_registry_new(void)
{
	return SP_NEW(struct trusted_role_registry);
}

/**
 * @brief Gives the specification of a trusted role.
 *
 * @param self  Registry.
 * @param role  Role named by a request.
 * @return A fresh specification with the role's defaults; NULL with a pending
 *         error on failure.
 * @exception ValueError when the role is not a trusted one.
 */

struct agent_role_spec *trusted_role_registry_resolve(const struct trusted_role_registry *self,
						      enum agent_role role)
{
	switch (role) {
	case AGENT_ROLE_EXPLORER:
		return agent_roles_explorer_role(NULL);
	case AGENT_ROLE_REVIEWER:
		return agent_roles_reviewer_role(NULL);
	default:
		return static_cast<struct agent_role_spec*>(sp_raise(&ValueError, "untrusted delegation role"));
	}
}

/**
 * @brief A handler registered for a role, with its context.
 */

struct registered_handler {
	orchestration_delegation_handler_fn fn;
	void *ctx;
};

/**
 * @brief Creates a delegation manager.
 *
 * @param roles  Registry to trust; NULL creates the default one.
 * @return The manager, with no handler.
 */

struct delegation_manager *delegation_manager_new(struct trusted_role_registry *roles)
{
	struct delegation_manager *self = SP_NEW(struct delegation_manager);

	self->roles = roles ? roles : trusted_role_registry_new();
	self->handlers = sp_map_new();

	return self;
}

/**
 * @brief Wires a trusted role to the code that runs it.
 *
 * @param self     Manager.
 * @param role     Role served.
 * @param handler  Function running the role.
 * @param ctx      Passed to the handler.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the role is not trusted or already has a handler.
 */

int delegation_manager_register(struct delegation_manager *self, enum agent_role role,
				orchestration_delegation_handler_fn handler, void *ctx)
{
	struct registered_handler *entry;

	/*
	 * Resolving first refuses an untrusted role before it can be wired to a
	 * handler at all.
	 */

	if (!trusted_role_registry_resolve(self->roles, role))
		return -1;

	if (sp_map_has(self->handlers, agent_role_str(role)))
		return SP_RAISE_INT(&ValueError, "delegation handler already registered");

	entry = SP_NEW(struct registered_handler);
	entry->fn = handler;
	entry->ctx = ctx;
	sp_map_set(self->handlers, agent_role_str(role), entry);

	return 0;
}

/**
 * @brief Records a delegation outcome on the parent: kept, then persisted.
 *
 * @param parent  Runtime context of the delegating task.
 * @param result  Outcome to record.
 * @return 0, or -1 with a pending error when the session could not be written.
 */

static int record_result(struct agent_context *parent, const struct delegation_result *result)
{
	spv_append(parent->delegation_results, delegation_result_persistence_record(result));

	return recording_mixin_persist_session_event(parent, SESSION_EVENT_TYPE_DELEGATION_COMPLETED,
						     delegation_result_persistence_record(result));
}

/**
 * @brief Checks that a request only narrows what its trusted role allows.
 *
 * @param request  Delegation asked for.
 * @param role     Specification of the role.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the request tries to widen the role.
 */

static int check_request(const struct delegation_request *request,
			 const struct agent_role_spec *role)
{
	if (!sp_streq(role->execution_mode, request->execution_mode) || role->recursive_delegation)
		return SP_RAISE_INT(&ValueError, "delegation cannot override trusted role policy");

	if (!sp_streq(request->tool_policy, "trusted_role_default"))
		return SP_RAISE_INT(&ValueError, "delegation cannot override trusted tool policy");

	if (!sp_streq(request->cancellation_relationship, "parent_to_child"))
		return SP_RAISE_INT(&ValueError,
				    "delegation cannot override cancellation relationship");

	if (request->model_turn_budget > role->max_model_turns ||
	    request->tool_call_budget > role->max_tool_calls ||
	    request->context_budget > role->context_limit)
		return SP_RAISE_INT(&ValueError,
				    "delegation allocation exceeds trusted role limits");

	if (!sp_empty(request->model_override) &&
	    !sp_streq(request->model_override, role->model_override))
		return SP_RAISE_INT(&ValueError, "delegation cannot select an unconfigured model");

	return 0;
}

/**
 * @brief Builds the allowance a delegation request asks for.
 *
 * @param request  Delegation asked for.
 * @return Budget kind name -> struct budget_limit *.
 */

static struct sp_map *child_limits(const struct delegation_request *request)
{
	struct sp_map *limits = sp_map_new();

	sp_map_set(limits, budget_kind_str(BUDGET_KIND_MODEL_TURNS),
		   budget_limit_new(request->model_turn_budget, false));
	sp_map_set(limits, budget_kind_str(BUDGET_KIND_PRIMARY_MODEL_CALLS),
		   budget_limit_new(request->model_turn_budget, false));
	sp_map_set(limits, budget_kind_str(BUDGET_KIND_TOOL_CALLS),
		   budget_limit_new(request->tool_call_budget, false));
	sp_map_set(limits, budget_kind_str(BUDGET_KIND_INPUT_TOKENS),
		   budget_limit_new(request->context_budget, true));

	if (request->wall_time_ms)
		sp_map_set(limits, budget_kind_str(BUDGET_KIND_WALL_TIME_MS),
			   budget_limit_new(spv_as_int(request->wall_time_ms, 0), false));

	return limits;
}

/**
 * @brief Records a delegation the parent could not fund.
 *
 * A parent with nothing left to allocate is a completed delegation with a
 * budget-exhausted status, not an error the parent has to handle.
 *
 * @param request  Delegation asked for.
 * @param parent   Runtime context of the delegating task.
 * @return The result; NULL with a pending error when it could not be persisted.
 */

static struct delegation_result *unfunded(const struct delegation_request *request,
					  struct agent_context *parent)
{
	const char *role = agent_role_str(request->role);
	const char *task_id = agent_context_task_id(parent);
	const char *kind = spv_get_str(sp_err_payload(), "kind");
	const char *message = sp_err_msg();
	struct delegation_result *result;
	struct trace_fields fields;

	sp_err_clear();
	result = delegation_result_new(request->delegation_id, request->role,
				       DELEGATION_STATUS_BUDGET_EXHAUSTED, NULL, NULL, NULL, kind,
				       NULL, sp_strv_of(message, NULL));

	if (record_result(parent, result) < 0)
		return NULL;

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = EVENT_STATUS_EXHAUSTED,
		.metadata = spv_dict_of("delegation_id", spv_str(request->delegation_id),
					"role", spv_str(role), "reason", spv_str(kind),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_BUDGET_EXHAUSTED, task_id, &fields);

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = EVENT_STATUS_FAILED,
		.metadata = spv_dict_of("delegation_id", spv_str(request->delegation_id),
					"role", spv_str(role),
					"status", spv_str(delegation_status_str(result->status)),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_DELEGATION_FINISHED, task_id, &fields);

	return result;
}

/**
 * @brief Runs a delegation and records its outcome on the parent.
 *
 * The child's budget is carved out of the parent's. However the child ends,
 * budget exhaustion and handler failures included, the parent gets a result;
 * it is appended to the parent's delegation results, persisted and traced.
 *
 * @param self     Manager.
 * @param request  Delegation to run.
 * @param parent   Runtime context of the delegating task.
 * @return The result; NULL with a pending error on failure.
 * @exception ValueError when the request belongs to another task, tries to
 *            widen the trusted role, or names a role without a handler.
 */

struct delegation_result *delegation_manager_delegate(struct delegation_manager *self,
						      const struct delegation_request *request,
						      struct agent_context *parent)
{
	const char *task_id = agent_context_task_id(parent);
	const char *role_name = agent_role_str(request->role);
	struct budget_manager *parent_budget, *child_budget;
	const struct registered_handler *handler;
	struct agent_role_spec *role;
	struct delegation_result *result;
	struct trace_fields fields;

	if (!sp_streq(request->parent_task_id, task_id))
		return static_cast<struct delegation_result*>(sp_raise(&ValueError, "delegation parent task does not match runtime context"));

	/*
	 * The request may only ever narrow what the trusted role already allows.
	 * Every check refuses a request trying to widen it instead.
	 */

	role = trusted_role_registry_resolve(self->roles, request->role);
	if (!role || check_request(request, role) < 0)
		return NULL;

	handler = static_cast<const struct registered_handler*>(sp_map_get(self->handlers, role_name));
	if (!handler)
		return static_cast<struct delegation_result*>(sp_raise(&ValueError, "no trusted handler for delegation role"));

	/*
	 * The child's budget is carved out of the parent's, so a delegation can
	 * never spend more than the parent still has.
	 */

	parent_budget = parent->budget_manager;

	if (!parent_budget) {
		parent_budget = budget_manager_from_legacy("main", parent->max_model_rounds,
							   parent->max_tool_actions, 0);
		if (!parent_budget)
			return NULL;

		parent->budget_manager = parent_budget;
	}

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = EVENT_STATUS_OK,
		.metadata = spv_dict_of("delegation_id", spv_str(request->delegation_id),
					"component", spv_str(role_name),
					"model_turns", spv_int(request->model_turn_budget),
					"tool_calls", spv_int(request->tool_call_budget),
					"context_tokens", spv_int(request->context_budget),
					"context_tokens_approximate", spv_bool(true),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_BUDGET_ALLOCATED, task_id, &fields);

	child_budget = budget_manager_allocate_child(parent_budget, request->delegation_id,
						     role_name, child_limits(request));
	if (!child_budget) {
		if (!sp_err_is(&BudgetExceeded))
			return NULL;

		return unfunded(request, parent);
	}

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = EVENT_STATUS_STARTED,
		.metadata = spv_dict_of("delegation_id", spv_str(request->delegation_id),
					"role", spv_str(role_name), "recursion", spv_bool(false),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_DELEGATION_STARTED, task_id, &fields);

	/*
	 * However the child ends, the parent gets a result rather than an error:
	 * a failed delegation is an outcome, not a parent failure.
	 */

	result = handler->fn(handler->ctx, request, child_budget);

	if (!result && sp_err_is(&BudgetExceeded)) {
		const sp_val *consumed = child_budget->consumed;
		const char *kind = spv_get_str(sp_err_payload(), "kind");
		const char *message = sp_err_msg();

		sp_err_clear();
		result = delegation_result_new(
			request->delegation_id, request->role, DELEGATION_STATUS_BUDGET_EXHAUSTED,
			NULL, NULL,
			delegation_usage_new(
				spv_get_int(consumed, budget_kind_str(BUDGET_KIND_MODEL_TURNS), 0),
				spv_get_int(consumed, budget_kind_str(BUDGET_KIND_TOOL_CALLS), 0),
				spv_get_int(consumed, budget_kind_str(BUDGET_KIND_INPUT_TOKENS), 0),
				spv_get_int(consumed, budget_kind_str(BUDGET_KIND_OUTPUT_TOKENS), 0)),
			kind, NULL, sp_strv_of(message, NULL));
	} else if (!result) {
		const char *type;

		if (!sp_err_is(&Exception))
			return NULL;

		type = sp_err_type()->name;
		result = delegation_result_new(request->delegation_id, request->role,
					       DELEGATION_STATUS_FAILED, NULL, NULL, NULL, type, NULL,
					       sp_strv_of(sp_cpslice(sp_err_msg(), 0, 240), NULL));
		sp_err_clear();
	}

	if (record_result(parent, result) < 0)
		return NULL;

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = result->status == DELEGATION_STATUS_COMPLETED ? EVENT_STATUS_OK
									: EVENT_STATUS_FAILED,
		.metadata = spv_dict_of("delegation_id", spv_str(request->delegation_id),
					"role", spv_str(role_name),
					"status", spv_str(delegation_status_str(result->status)),
					"model_turns", spv_int(result->usage->model_turns),
					"tool_calls", spv_int(result->usage->tool_calls),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_DELEGATION_FINISHED, task_id, &fields);

	return result;
}

/**
 * @brief Gives the serialized name of an exploration status.
 *
 * @param status  Exploration status.
 * @return The name used in reports and traces, e.g. "partial".
 */

const char *exploration_status_str(enum exploration_status status)
{
	if ((size_t)status >= SP_ARRAY_LEN(exploration_status_names))
		return NULL;

	return exploration_status_names[status];
}

/**
 * @brief Reads an exploration status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool exploration_status_parse(const char *text, enum exploration_status *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(exploration_status_names); i++) {
		if (sp_streq(text, exploration_status_names[i])) {
			*out = (enum exploration_status)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Makes a new exploration identifier.
 *
 * @return "explore_" followed by 32 random hexadecimal digits.
 */

char *orchestration_new_exploration_id(void)
{
	return sp_cat("explore_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Copies an optional list of strings.
 *
 * @param v  List, or NULL.
 * @return A copy; an empty list for NULL.
 */

static struct sp_strv *strv_or_empty(const struct sp_strv *v)
{
	return v ? sp_strv_copy(v) : sp_strv_new();
}

/**
 * @brief Creates a validated exploration request.
 *
 * @param parent_task_id  Task asking for the exploration.
 * @param objective       What to explore.
 * @param opts            Optional fields; NULL means the defaults.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the parent task is empty or the objective blank.
 */

struct exploration_request *exploration_request_new(const char *parent_task_id,
						    const char *objective,
						    const struct exploration_request_opts *opts)
{
	static const struct exploration_request_opts defaults = {};
	struct exploration_request *self = SP_NEW(struct exploration_request);

	if (!opts)
		opts = &defaults;

	self->parent_task_id = parent_task_id;
	self->objective = objective;
	self->scope = strv_or_empty(opts->scope);
	self->known_files = strv_or_empty(opts->known_files);
	self->project_rules = strv_or_empty(opts->project_rules);
	self->known_facts = strv_or_empty(opts->known_facts);
	self->exclusions = strv_or_empty(opts->exclusions);
	self->questions = strv_or_empty(opts->questions);
	self->expected_deliverable = opts->expected_deliverable
				   ? opts->expected_deliverable
				   : "repository architecture and relevant file map";
	self->exploration_id = opts->exploration_id ? opts->exploration_id
						    : orchestration_new_exploration_id();
	self->deduplication_key = opts->deduplication_key ? opts->deduplication_key
							  : "initial_repository_exploration";

	if (sp_empty(parent_task_id) || sp_empty(sp_strip(sp_or(objective, ""))))
		return static_cast<struct exploration_request*>(sp_raise(&ValueError, "exploration requires parent task and objective"));

	return self;
}

/**
 * @brief Creates a report with its lists empty.
 *
 * The counters start at zero and the terminal reason reads "completed"; the
 * caller fills the other fields.
 *
 * @param exploration_id     Identifier of the request answered.
 * @param parent_task_id     Task that asked.
 * @param child_task_id      Task the explorer ran as.
 * @param child_session_id   Session of the explorer; may be NULL.
 * @param deduplication_key  Key under which the parent keeps the report.
 * @param status             How the exploration ended.
 * @param summary            Narrative summary.
 * @return The report.
 */

struct exploration_report *exploration_report_new(const char *exploration_id,
						  const char *parent_task_id,
						  const char *child_task_id,
						  const char *child_session_id,
						  const char *deduplication_key,
						  enum exploration_status status,
						  const char *summary)
{
	struct exploration_report *self = SP_NEW(struct exploration_report);

	self->exploration_id = exploration_id;
	self->parent_task_id = parent_task_id;
	self->child_task_id = child_task_id;
	self->child_session_id = child_session_id;
	self->deduplication_key = deduplication_key;
	self->status = status;
	self->summary = summary;
	self->key_findings = sp_strv_new();
	self->relevant_files = sp_strv_new();
	self->entry_points = sp_strv_new();
	self->symbols = sp_strv_new();
	self->call_chains = sp_strv_new();
	self->tests = sp_strv_new();
	self->architecture = sp_strv_new();
	self->uncertainties = sp_strv_new();
	self->unanswered_questions = sp_strv_new();
	self->evidence_references = sp_strv_new();
	self->files_inspected = sp_strv_new();
	self->terminal_reason = "completed";

	return self;
}

/**
 * @brief Gives the address of a report's list field by name.
 *
 * @param self  Report.
 * @param name  One of report_list_fields.
 * @return The address of the field; NULL for another name.
 */

static struct sp_strv **report_list(struct exploration_report *self, const char *name)
{
	struct sp_strv **fields[] = {
		&self->key_findings, &self->relevant_files, &self->entry_points, &self->symbols,
		&self->call_chains, &self->tests, &self->architecture, &self->uncertainties,
		&self->unanswered_questions, &self->evidence_references, &self->files_inspected,
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(report_list_fields); i++)
		if (sp_streq(name, report_list_fields[i]))
			return fields[i];

	return NULL;
}

/**
 * @brief Renders a report as the dict kept on the parent and persisted.
 *
 * @param self  Report.
 * @return A dict with one entry per field, in field order; the status is its
 *         serialized name.
 */

sp_val *exploration_report_to_val(const struct exploration_report *self)
{
	return spv_dict_of(
		"exploration_id", spv_str(self->exploration_id),
		"parent_task_id", spv_str(self->parent_task_id),
		"child_task_id", spv_str(self->child_task_id),
		"child_session_id", spv_str(self->child_session_id),
		"deduplication_key", spv_str(self->deduplication_key),
		"status", spv_str(exploration_status_str(self->status)),
		"summary", spv_str(self->summary),
		"key_findings", spv_from_strv(self->key_findings),
		"relevant_files", spv_from_strv(self->relevant_files),
		"entry_points", spv_from_strv(self->entry_points),
		"symbols", spv_from_strv(self->symbols),
		"call_chains", spv_from_strv(self->call_chains),
		"tests", spv_from_strv(self->tests),
		"architecture", spv_from_strv(self->architecture),
		"uncertainties", spv_from_strv(self->uncertainties),
		"unanswered_questions", spv_from_strv(self->unanswered_questions),
		"evidence_references", spv_from_strv(self->evidence_references),
		"files_inspected", spv_from_strv(self->files_inspected),
		"model_calls", spv_int(self->model_calls),
		"tool_calls", spv_int(self->tool_calls),
		"terminal_reason", spv_str(self->terminal_reason), NULL);
}

/**
 * @brief Writes every item of a stored sequence as text.
 *
 * A string yields its characters and a dict its keys, as iterating them does.
 *
 * @param value  Sequence read.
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
	case SPV_NONE:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'NoneType' object is not iterable"));
	case SPV_BOOL:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'bool' object is not iterable"));
	case SPV_INT:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'int' object is not iterable"));
	case SPV_FLOAT:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'float' object is not iterable"));
	default:
		return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'object' object is not iterable"));
	}
}

/**
 * @brief Joins quoted names as an argument-count error lists them.
 *
 * @param names  Names to list.
 * @return "'a'", "'a' and 'b'", or "'a', 'b', and 'c'".
 */

static char *quoted_list(const struct sp_strv *names)
{
	struct sp_strv *quoted = sp_strv_new();
	const char *last;
	size_t i;

	for (i = 0; i < names->len; i++)
		sp_strv_push(quoted, sp_fmt("'%s'", names->items[i]));

	if (quoted->len < 2)
		return sp_join("", quoted);

	last = sp_strv_pop(quoted, -1);

	if (quoted->len == 1)
		return sp_fmt("%s and %s", quoted->items[0], last);

	return sp_fmt("%s, and %s", sp_join(", ", quoted), last);
}

/**
 * @brief Reads a report back from its dict.
 *
 * @param raw  Dict written by exploration_report_to_val().
 * @return The report; NULL with a pending error on failure.
 * @exception KeyError when the status is missing.
 * @exception ValueError when the status is not a known one.
 * @exception TypeError when a required field is missing or an unknown one is
 *            present.
 */

struct exploration_report *exploration_report_from_val(const sp_val *raw)
{
	static const char *const required[] = {
		"exploration_id", "parent_task_id", "child_task_id", "child_session_id",
		"deduplication_key", "status", "summary",
	};
	static const char *const scalars[] = { "model_calls", "tool_calls", "terminal_reason" };
	struct exploration_report *self;
	enum exploration_status status;
	struct sp_strv *missing = sp_strv_new();
	struct sp_strv *keys = spv_keys(raw);
	const char *key, *status_text;
	size_t i, k;

	if (!spv_has(raw, "status"))
		return static_cast<struct exploration_report*>(sp_raise(&KeyError, "'status'"));

	status_text = spv_to_str(spv_get(raw, "status"));
	if (!exploration_status_parse(status_text, &status))
		return static_cast<struct exploration_report*>(sp_raise(&ValueError, "%s is not a valid ExplorationStatus",
				sp_repr(status_text)));

	/*
	 * JSON has no tuples, so every sequence field comes back as a list and
	 * is restored as text items; any other field is passed through as found.
	 */

	for (k = 0; k < keys->len; k++) {
		bool known = false;

		key = keys->items[k];

		for (i = 0; i < SP_ARRAY_LEN(required); i++)
			known = known || sp_streq(key, required[i]);

		for (i = 0; i < SP_ARRAY_LEN(scalars); i++)
			known = known || sp_streq(key, scalars[i]);

		for (i = 0; i < SP_ARRAY_LEN(report_list_fields); i++)
			known = known || sp_streq(key, report_list_fields[i]);

		if (!known)
			return static_cast<struct exploration_report*>(sp_raise(&TypeError, "ExplorationReport.__init__() got an unexpected "
					"keyword argument %s", sp_repr(key)));
	}

	for (i = 0; i < SP_ARRAY_LEN(required); i++)
		if (!spv_has(raw, required[i]))
			sp_strv_push(missing, required[i]);

	if (missing->len)
		return static_cast<struct exploration_report*>(sp_raise(&TypeError,
				"ExplorationReport.__init__() missing %zu required positional "
				"argument%s: %s", missing->len, missing->len == 1 ? "" : "s",
				quoted_list(missing)));

	self = exploration_report_new(spv_str_or(spv_get(raw, "exploration_id"), NULL),
				      spv_str_or(spv_get(raw, "parent_task_id"), NULL),
				      spv_str_or(spv_get(raw, "child_task_id"), NULL),
				      spv_str_or(spv_get(raw, "child_session_id"), NULL),
				      spv_str_or(spv_get(raw, "deduplication_key"), NULL), status,
				      spv_str_or(spv_get(raw, "summary"), NULL));

	for (i = 0; i < SP_ARRAY_LEN(report_list_fields); i++) {
		struct sp_strv *texts;

		if (!spv_has(raw, report_list_fields[i]))
			continue;

		texts = texts_of(spv_get(raw, report_list_fields[i]));
		if (!texts)
			return NULL;

		*report_list(self, report_list_fields[i]) = texts;
	}

	self->model_calls = spv_get_int(raw, "model_calls", 0);
	self->tool_calls = spv_get_int(raw, "tool_calls", 0);

	if (spv_has(raw, "terminal_reason"))
		self->terminal_reason = spv_str_or(spv_get(raw, "terminal_reason"), NULL);

	return self;
}

/**
 * @brief Builds the context item that shows the report to the parent.
 *
 * @param self  Report.
 * @return An unprotected retrieved-context item whose payload is capped.
 */

struct context_item *exploration_report_context_item(const struct exploration_report *self)
{
	struct context_item *item = context_item_new();
	sp_val *payload;
	char *text;

	payload = spv_dict_of(
		"status", spv_str(exploration_status_str(self->status)),
		"summary", spv_str(self->summary),
		"key_findings", spv_from_strv(self->key_findings),
		"relevant_files", spv_from_strv(self->relevant_files),
		"entry_points", spv_from_strv(self->entry_points),
		"symbols", spv_from_strv(self->symbols),
		"call_chains", spv_from_strv(self->call_chains),
		"tests", spv_from_strv(self->tests),
		"architecture", spv_from_strv(self->architecture),
		"uncertainties", spv_from_strv(self->uncertainties),
		"unanswered_questions", spv_from_strv(self->unanswered_questions),
		"evidence_references", spv_from_strv(self->evidence_references),
		"files_inspected", spv_from_strv(self->files_inspected), NULL);

	/*
	 * Labelled as evidence rather than as truth: the parent decides what to
	 * do with a child's findings, and the payload is capped for the window.
	 */

	text = sp_json_dumps_ex(payload, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	item->item_id = sp_fmt("exploration:%s", self->exploration_id);
	item->layer = CONTEXT_LAYER_RETRIEVED_CONTEXT;
	item->source = sp_fmt("explorer:%s", self->exploration_id);
	item->content = sp_cat("Explorer report (structured evidence, not task truth):\n",
			       sp_cpslice(text, 0, 12000), NULL);
	item->priority = 84;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = false;
	item->inclusion_reason = "isolated repository exploration report";

	return item;
}

/**
 * @brief The policy holds no state; the member only gives the struct a size.
 */

struct exploration_policy {
	char unused;
};

/**
 * @brief Builds an exploration decision.
 *
 * @param should_explore  Whether to explore.
 * @param reason          Why.
 * @return The decision.
 */

static struct exploration_decision *exploration_decision_new(bool should_explore,
							     const char *reason)
{
	struct exploration_decision *self = SP_NEW(struct exploration_decision);

	self->should_explore = should_explore;
	self->reason = reason;

	return self;
}

/**
 * @brief Creates the exploration policy.
 *
 * @return The policy; it holds no state.
 */

struct exploration_policy *exploration_policy_new(void)
{
	return SP_NEW(struct exploration_policy);
}

/**
 * @brief Decides whether an objective calls for repository-scale discovery.
 *
 * A previous report or a named file settles it against exploring.
 *
 * @param self           Policy.
 * @param objective      Text of the request.
 * @param known_files    Files already identified; NULL means none.
 * @param prior_reports  List of report dicts the task already holds; NULL
 *                       means none.
 * @return The decision.
 */

struct exploration_decision *exploration_policy_decide(const struct exploration_policy *self,
						       const char *objective,
						       const struct sp_strv *known_files,
						       const sp_val *prior_reports)
{
	if (spv_len(prior_reports))
		return exploration_decision_new(false, "completed exploration already available");

	/*
	 * Naming a file is naming the answer: there is nothing to discover, so a
	 * whole child agent would be pure cost.
	 */

	if ((known_files && known_files->len) || sp_re_search_p(KNOWN_FILE, 0, objective))
		return exploration_decision_new(false, "target file already known");

	if (sp_re_search_p(REPOSITORY_INTENT, SP_RE_I | SP_RE_S, objective))
		return exploration_decision_new(true, "repository-scale discovery requested");

	return exploration_decision_new(false,
					"task does not require repository-scale discovery");
}

/**
 * @brief Creates an exploration service.
 *
 * @param runtime                      Runtime the child runs on.
 * @param role                         Role specification; NULL takes the
 *                                     explorer defaults.
 * @param child_session_factory        Opens the child's session; may be NULL.
 * @param child_session_factory_ctx    Passed to the factory.
 * @param model_override_resolver      Resolves the role's model override; may
 *                                     be NULL.
 * @param model_override_resolver_ctx  Passed to the resolver.
 * @return The service.
 */

struct exploration_service *exploration_service_new(
	struct agent_runtime *runtime, struct agent_role_spec *role,
	orchestration_child_session_factory_fn child_session_factory,
	void *child_session_factory_ctx,
	orchestration_model_override_resolver_fn model_override_resolver,
	void *model_override_resolver_ctx)
{
	struct exploration_service *self = SP_NEW(struct exploration_service);

	self->runtime = runtime;
	self->role = role ? role : agent_roles_explorer_role(NULL);
	self->child_session_factory = child_session_factory;
	self->child_session_factory_ctx = child_session_factory_ctx;
	self->model_override_resolver = model_override_resolver;
	self->model_override_resolver_ctx = model_override_resolver_ctx;

	return self;
}

/**
 * @brief Cancels only the child currently running, never the parent.
 *
 * May be called from another thread than the one exploring.
 *
 * @param self    Service.
 * @param reason  Why; NULL means "Explorer cancelled".
 * @return true when a running child was cancelled by this call.
 */

bool exploration_service_cancel_active(struct exploration_service *self, const char *reason)
{
	struct cancellation_source *source = self->active_cancellation;

	if (!source)
		return false;

	return cancellation_source_cancel(source, reason ? reason : "Explorer cancelled",
					  CANCELLATION_SCOPE_TASK);
}

/**
 * @brief Finds the report the parent already holds under a key.
 *
 * @param parent  Runtime context of the parent task.
 * @param key     Deduplication key.
 * @param out     Receives the report, NULL when there is none.
 * @return 0, or -1 with a pending error when the stored report is malformed.
 */

static int existing_report(const struct agent_context *parent, const char *key,
			   struct exploration_report **out)
{
	sp_val *raw;

	*out = NULL;

	SPV_LIST_FOREACH(parent->exploration_reports, raw) {
		if (spv_eq(spv_get(raw, "deduplication_key"), spv_str(key))) {
			*out = exploration_report_from_val(raw);

			return *out ? 0 : -1;
		}
	}

	return 0;
}

/**
 * @brief Builds and validates one context item of the child.
 *
 * @param item_id           Identifier.
 * @param layer             Layer.
 * @param source            Where it comes from.
 * @param content           Text.
 * @param priority          Eviction priority.
 * @param protected         Whether it is never evicted.
 * @param inclusion_reason  Why it is shown.
 * @param truncatable       Whether its text may be cut.
 * @return The item; NULL with a pending error when it is not valid.
 */

static struct context_item *child_item(const char *item_id, enum context_layer layer,
				       const char *source, const char *content, int64_t priority,
				       bool protected_, const char *inclusion_reason,
				       bool truncatable)
{
	struct context_item *item = context_item_new();

	item->item_id = item_id;
	item->layer = layer;
	item->source = source;
	item->content = content;
	item->priority = priority;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = protected_;
	item->inclusion_reason = inclusion_reason;
	item->truncatable = truncatable;

	if (context_item_validate(item) < 0)
		return NULL;

	return item;
}

/**
 * @brief Assembles what the child is shown besides the request.
 *
 * The child inherits the project's rules and a task-scoped read-only rule
 * but none of the parent's conversation: isolation is the point of
 * delegating at all. A request that forbade changes forbids them here too;
 * the explorer cannot write anyway, but it could spend the turn's budget
 * investigating how to, and it is asked to report, not to repair.
 *
 * @param self     Service.
 * @param request  Exploration asked for.
 * @param parent   Runtime context of the parent task.
 * @return struct context_item * items; NULL with a pending error.
 */

static struct sp_vec *context_items(struct exploration_service *self,
				    const struct exploration_request *request,
				    const struct agent_context *parent)
{
	struct sp_vec *items = sp_vec_new();
	struct context_item *item;
	struct sp_strv *facts;
	size_t i;

	item = child_item(sp_fmt("explorer-role:%s", request->exploration_id),
			  CONTEXT_LAYER_SYSTEM_RULES, "agent_role:explorer",
			  self->role->prompt_addition, 100, true,
			  "enforce isolated read-only explorer role", false);
	if (!item)
		return NULL;

	sp_vec_push(items, item);

	for (i = 0; i < parent->context_items->len; i++) {
		item = SP_VEC_AT(struct context_item, parent->context_items, i);

		if (sp_streq(item->item_id, TOOL_EXPOSURE_READ_ONLY_RULE_ID))
			sp_vec_push(items, item);
	}

	for (i = 0; i < parent->context_items->len; i++) {
		item = SP_VEC_AT(struct context_item, parent->context_items, i);

		if (item->layer == CONTEXT_LAYER_PROJECT_RULES)
			sp_vec_push(items, item);
	}

	for (i = 0; i < request->project_rules->len; i++) {
		item = child_item(sp_fmt("explorer-project-rule:%s:%zu", request->exploration_id, i),
				  CONTEXT_LAYER_PROJECT_RULES, "exploration_request",
				  request->project_rules->items[i], 95, true,
				  "project rule relevant to exploration", false);
		if (!item)
			return NULL;

		sp_vec_push(items, item);
	}

	if (request->known_facts->len) {
		facts = sp_strv_new();
		for (i = 0; i < request->known_facts->len; i++)
			sp_strv_push(facts, sp_fmt("- %s", request->known_facts->items[i]));

		item = child_item(sp_fmt("explorer-known-facts:%s", request->exploration_id),
				  CONTEXT_LAYER_RETRIEVED_CONTEXT, "parent_selected_facts",
				  sp_join("\n", facts), 75, false,
				  "parent-selected exploration facts", true);
		if (!item)
			return NULL;

		sp_vec_push(items, item);
	}

	return items;
}

/**
 * @brief Renders the exploration request as the child's first message.
 *
 * @param request  Exploration asked for.
 * @return The message text.
 */

static char *request_text(const struct exploration_request *request)
{
	sp_val *fields = spv_dict_of(
		"objective", spv_str(request->objective),
		"scope", spv_from_strv(request->scope),
		"known_files", spv_from_strv(request->known_files),
		"exclusions", spv_from_strv(request->exclusions),
		"questions", spv_from_strv(request->questions),
		"expected_deliverable", spv_str(request->expected_deliverable), NULL);

	return sp_cat("Exploration request:\n", sp_json_dumps_ex(fields, SP_JSON_UNICODE, -1),
		      NULL);
}

/**
 * @brief Coerces a model-supplied list to bounded strings.
 *
 * Items whose text is blank are dropped; anything but a list gives nothing.
 *
 * @param value  Value supplied, or NULL.
 * @return The strings, each at most 1000 characters.
 */

static struct sp_strv *strings(const sp_val *value)
{
	struct sp_strv *result = sp_strv_new();
	sp_val *item;

	if (!spv_is_list(value))
		return result;

	SPV_LIST_FOREACH(value, item) {
		const char *text = spv_to_str(item);

		if (!sp_empty(sp_strip(text)))
			sp_strv_push(result, sp_cpslice(text, 0, 1000));
	}

	return result;
}

/**
 * @brief Reads the child's JSON deliverable, fenced or bare.
 *
 * An unstructured answer is kept as the summary and flagged, rather than
 * discarded: the prose is usually still worth reading.
 *
 * @param text  Final response of the child; may be NULL.
 * @return A dict; empty when the JSON is not an object.
 */

static sp_val *parse_report(const char *text)
{
	char *value = sp_strip(sp_or(text, ""));
	const char *fenced, *candidate;
	sp_val *parsed;

	fenced = sp_match_group(sp_re_search_p("```(?:json)?\\s*(\\{.*\\})\\s*```", SP_RE_S, value),
				1);
	candidate = fenced ? fenced : value;

	parsed = sp_json_loads(candidate);
	if (sp_err()) {
		sp_err_clear();

		return spv_dict_of(
			"summary", spv_str(sp_cpslice(value, 0, 4000)),
			"uncertainties",
			spv_list_of(1, spv_str("Explorer response was not structured JSON.")), NULL);
	}

	return spv_is_dict(parsed) ? parsed : spv_dict();
}

/**
 * @brief Tells how the child ended, from the most specific reason to plain
 *        success or failure.
 *
 * @param result  Result of the child's run.
 * @return The exploration status.
 */

static enum exploration_status report_status(const struct agent_result *result)
{
	switch (result->terminal_reason) {
	case RUNTIME_TERMINAL_REASON_INTERRUPTED:
		return EXPLORATION_STATUS_CANCELLED;
	case RUNTIME_TERMINAL_REASON_STALLED:
		return EXPLORATION_STATUS_STALLED;
	case RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED:
	case RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED:
	case RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED:
		return EXPLORATION_STATUS_BUDGET_EXHAUSTED;
	default:
		break;
	}

	if (result->terminal_status == TERMINAL_STATUS_COMPLETED)
		return EXPLORATION_STATUS_COMPLETED;

	/*
	 * Something was said but the task never completed, which is still of use
	 * to the parent.
	 */

	if (!sp_empty(result->final_response))
		return EXPLORATION_STATUS_PARTIAL;

	return EXPLORATION_STATUS_FAILED;
}

/**
 * @brief Builds the report of a child that ran to its end.
 *
 * The child's own file ranking comes first but the files it actually read
 * are always present, so a report cannot omit its own evidence. Evidence
 * references, by contrast, are intersected: a child may only cite actions
 * and stored results that really happened.
 *
 * @param request  Exploration asked for.
 * @param child    Runtime context of the child.
 * @param result   Result of its run.
 * @return The report.
 */

static struct exploration_report *build_report(const struct exploration_request *request,
					       const struct agent_context *child,
					       const struct agent_result *result)
{
	sp_val *parsed = parse_report(result->final_response);
	struct sp_strv *grounded = sp_set_sorted(result->working_state->files_read);
	struct sp_set *valid = sp_set_copy(child->result_references);
	struct sp_set *cited = sp_set_copy(child->result_references);
	struct sp_strv *reported, *ranked = sp_strv_new();
	struct exploration_report *report;
	const sp_val *summary;
	const char *text;
	size_t i;

	reported = strings(spv_get(parsed, "relevant_files"));
	sp_strv_extend(reported, grounded);

	for (i = 0; i < reported->len; i++)
		if (!sp_strv_contains(ranked, reported->items[i]))
			sp_strv_push(ranked, reported->items[i]);

	for (i = 0; i < result->working_state->actions->len; i++)
		sp_set_add(valid, SP_VEC_AT(struct action_record, result->working_state->actions,
					    i)->action_id);

	reported = strings(spv_get(parsed, "evidence_references"));
	for (i = 0; i < reported->len; i++)
		if (sp_set_has(valid, reported->items[i]))
			sp_set_add(cited, reported->items[i]);

	summary = spv_get(parsed, "summary");
	if (spv_truthy(summary))
		text = spv_to_str(summary);
	else
		text = sp_or(result->final_response, "Explorer returned no narrative summary.");

	report = exploration_report_new(request->exploration_id, request->parent_task_id,
					result->task_id, agent_context_session_id(child),
					request->deduplication_key, report_status(result),
					sp_cpslice(text, 0, 4000));
	report->key_findings = strings(spv_get(parsed, "key_findings"));
	report->relevant_files = ranked;
	report->entry_points = strings(spv_get(parsed, "entry_points"));
	report->symbols = strings(spv_get(parsed, "symbols"));
	report->call_chains = strings(spv_get(parsed, "call_chains"));
	report->tests = strings(spv_get(parsed, "tests"));
	report->architecture = strings(spv_get(parsed, "architecture"));
	report->uncertainties = strings(spv_get(parsed, "uncertainties"));
	report->unanswered_questions = strings(spv_get(parsed, "unanswered_questions"));
	report->evidence_references = sp_set_sorted(cited);
	report->files_inspected = grounded;
	report->model_calls = result->model_calls;
	report->tool_calls = result->tool_actions;
	report->terminal_reason = runtime_terminal_reason_str(result->terminal_reason);

	return report;
}

/**
 * @brief Builds the isolated runtime context the explorer runs in.
 *
 * The child gets no checkpoint: it is read-only by role, so there is nothing
 * of its own to roll back.
 *
 * @param self               Service.
 * @param request            Exploration asked for.
 * @param parent             Runtime context of the parent task.
 * @param state              Working state of the child.
 * @param items              Context items of the child.
 * @param backend            Backend it runs on.
 * @param token              Its cancellation token.
 * @param tools              Tools exposed to it.
 * @param tool_executor      Executes its tool calls.
 * @param tool_executor_ctx  Passed to the executor.
 * @param budget_manager     Its budget; may be NULL.
 * @return The context; NULL with a pending error.
 */

static struct agent_context *child_context(
	struct exploration_service *self, const struct exploration_request *request,
	struct agent_context *parent, struct working_state *state, struct sp_vec *items,
	struct model_backend *backend, struct cancellation_token *token,
	const struct sp_vec *tools, orchestration_tool_executor_fn tool_executor,
	void *tool_executor_ctx, struct budget_manager *budget_manager)
{
	struct agent_context *child = agent_context_new();
	struct conversation_message *message;
	struct sp_strv *contents = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_strv_push(contents, SP_VEC_AT(struct context_item, items, i)->content);

	message = conversation_message_of("user", NULL, text_block_new(request_text(request)),
					  NULL);
	if (!message)
		return NULL;

	child->working_state = state;
	child->backend = backend;
	child->context_engine = parent->context_engine;
	child->trace = parent->trace;
	child->system_prompt = sp_join("", contents);
	child->context_items = items;
	child->conversation = sp_vec_new();
	sp_vec_push(child->conversation, message);
	child->tools = tools ? sp_vec_copy(tools) : sp_vec_new();
	child->tool_executor = tool_executor;
	child->tool_executor_ctx = tool_executor_ctx;
	child->max_model_rounds = self->role->max_model_turns;
	child->max_tool_actions = self->role->max_tool_calls;
	child->context_limit = parent->context_limit < self->role->context_limit
			     ? parent->context_limit : self->role->context_limit;
	child->output_reserve = parent->output_reserve;
	child->compaction_policy = compaction_policy_new(NULL);
	child->provider = parent->provider;
	child->model = sp_empty(self->role->model_override) ? parent->model
							     : self->role->model_override;
	child->cancellation = token;
	child->progress_monitor = progress_monitor_new();
	child->role = agent_role_str(self->role->role);
	child->budget_manager = budget_manager;
	child->checkpoint_manager = NULL;
	child->checkpoint = NULL;
	child->task_trace_metadata = spv_dict_of(
		"role", spv_str(agent_role_str(self->role->role)),
		"parent_task_id", spv_str(agent_context_task_id(parent)),
		"exploration_id", spv_str(request->exploration_id),
		"raw_content_recorded", spv_bool(false), NULL);

	if (agent_context_post_init(child) < 0)
		return NULL;

	return child;
}

/**
 * @brief Explores once per deduplication key and folds the report into the parent.
 *
 * The child shares the parent's project rules and none of its conversation,
 * has no checkpoint, and is cancelled with the parent. A child that fails
 * outright still yields a report.
 *
 * @param self               Service.
 * @param request            What to explore.
 * @param parent             Runtime context of the parent task.
 * @param tools              struct tool_definition * items exposed to the child.
 * @param tool_executor      Executes the child's tool calls.
 * @param tool_executor_ctx  Passed to the executor.
 * @param budget_manager     Budget of the child; may be NULL.
 * @return The report, the stored one when the key was already explored; NULL
 *         with a pending error on failure.
 * @exception ValueError when the role overrides the model and no resolver
 *            was given.
 */

struct exploration_report *exploration_service_explore(
	struct exploration_service *self, const struct exploration_request *request,
	struct agent_context *parent, const struct sp_vec *tools,
	orchestration_tool_executor_fn tool_executor, void *tool_executor_ctx,
	struct budget_manager *budget_manager)
{
	const char *parent_task_id = agent_context_task_id(parent);
	struct linked_cancellation_token *child_token;
	struct cancellation_source *local_source;
	struct exploration_report *report;
	struct model_backend *backend;
	struct working_state *state;
	struct agent_context *child;
	struct agent_result *result;
	enum event_type status_event;
	struct trace_fields fields;
	struct sp_vec *items;
	double started;

	/*
	 * The same exploration is never run twice for one task: the parent keeps
	 * the report, and re-exploring would only spend budget again.
	 */

	if (existing_report(parent, request->deduplication_key, &report) < 0)
		return NULL;

	if (report)
		return report;

	state = working_state_start(sp_cat("task_", sp_uuid4_hex(), NULL), request->objective,
				    spv_int(self->role->max_model_turns),
				    spv_int(self->role->max_tool_calls));
	if (!state)
		return NULL;

	/*
	 * Linked, not shared: cancelling the parent cancels the child, while
	 * exploration_service_cancel_active() stops the child alone.
	 */

	cancellation_linked_cancellation(parent->cancellation, &local_source, &child_token);
	self->active_cancellation = local_source;

	items = context_items(self, request, parent);
	if (!items)
		return NULL;

	backend = parent->backend;

	if (!sp_empty(self->role->model_override)) {
		if (!self->model_override_resolver)
			return static_cast<struct exploration_report*>(sp_raise(&ValueError, "Explorer model override requires a resolver"));

		backend = self->model_override_resolver(self->model_override_resolver_ctx,
							self->role->model_override);
		if (!backend)
			return NULL;
	}

	child = child_context(self, request, parent, state, items, backend, &child_token->token,
			      tools, tool_executor, tool_executor_ctx, budget_manager);
	if (!child)
		return NULL;

	if (self->child_session_factory) {
		child->session = self->child_session_factory(self->child_session_factory_ctx, parent,
							     state);
		if (!child->session)
			return NULL;
	}

	started = monotonic_seconds();

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = EVENT_STATUS_STARTED,
		.metadata = spv_dict_of("exploration_id", spv_str(request->exploration_id),
					"child_task_id", spv_str(agent_context_task_id(child)),
					"child_session_id", spv_str(agent_context_session_id(child)),
					"role", spv_str("explorer"),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, EVENT_TYPE_EXPLORATION_STARTED, parent_task_id, &fields);

	/*
	 * A child that fails outright still yields a report: the parent is given
	 * a status it can act on, never the child's error.
	 */

	result = agent_runtime_run(self->runtime, child, false);
	report = result ? build_report(request, child, result) : NULL;
	self->active_cancellation = NULL;

	if (!report) {
		if (!sp_err_is(&Exception))
			return NULL;

		report = exploration_report_new(
			request->exploration_id, parent_task_id, agent_context_task_id(child),
			agent_context_session_id(child), request->deduplication_key,
			cancellation_token_is_cancelled(&child_token->token)
				? EXPLORATION_STATUS_CANCELLED : EXPLORATION_STATUS_FAILED,
			"Explorer did not produce a complete report.");
		report->uncertainties = sp_strv_of(sp_cpslice(sp_err_msg(), 0, 240), NULL);
		report->terminal_reason = sp_err_type()->name;
		sp_err_clear();
	}

	/*
	 * A partial report is still a usable one, so it is traced as finished
	 * rather than failed.
	 */

	status_event = report->status == EXPLORATION_STATUS_COMPLETED ||
		       report->status == EXPLORATION_STATUS_PARTIAL
		     ? EVENT_TYPE_EXPLORATION_FINISHED : EVENT_TYPE_EXPLORATION_FAILED;

	fields = (struct trace_fields){
		.session_id = agent_context_session_id(parent),
		.status = status_event == EVENT_TYPE_EXPLORATION_FINISHED ? EVENT_STATUS_OK
			: report->status == EXPLORATION_STATUS_CANCELLED ? EVENT_STATUS_CANCELLED
			: EVENT_STATUS_FAILED,
		.duration_ms = spv_float((monotonic_seconds() - started) * 1000),
		.metadata = spv_dict_of(
			"exploration_id", spv_str(report->exploration_id),
			"child_task_id", spv_str(report->child_task_id),
			"child_session_id", spv_str(report->child_session_id),
			"files_inspected", spv_int((int64_t)report->files_inspected->len),
			"model_calls", spv_int(report->model_calls),
			"tool_calls", spv_int(report->tool_calls),
			"terminal_reason", spv_str(report->terminal_reason),
			"report_chars", spv_int((int64_t)sp_cplen(report->summary)),
			"raw_content_recorded", spv_bool(false), NULL),
	};
	trace_emitter_emit(parent->trace, status_event, parent_task_id, &fields);

	if (exploration_service_ingest(parent, report) < 0)
		return NULL;

	return report;
}

/**
 * @brief Folds a report into the parent as evidence, exactly once.
 *
 * The report is kept, shown as a context item, persisted, and the first 32
 * files it inspected become discoveries of the parent.
 *
 * @param parent  Runtime context of the parent task.
 * @param report  Report to fold in.
 * @return 0, or -1 with the pending error of the state or session event.
 */

int exploration_service_ingest(struct agent_context *parent,
			       const struct exploration_report *report)
{
	struct sp_vec *items;
	sp_val *raw;
	size_t i;

	SPV_LIST_FOREACH(parent->exploration_reports, raw)
		if (spv_eq(spv_get(raw, "deduplication_key"), spv_str(report->deduplication_key)))
			return 0;

	spv_append(parent->exploration_reports, exploration_report_to_val(report));

	items = sp_vec_copy(parent->context_items);
	sp_vec_push(items, exploration_report_context_item(report));
	parent->context_items = items;

	/*
	 * Files the child actually read become grounded discoveries on the
	 * parent, capped so a wide exploration cannot flood its working state.
	 */

	for (i = 0; i < report->files_inspected->len && i < 32; i++) {
		sp_val *data = spv_dict_of(
			"summary", spv_str("Explorer inspected relevant repository evidence"),
			"file_path", spv_str(report->files_inspected->items[i]),
			"action_id", spv_str(report->exploration_id), NULL);

		if (!agent_context_apply_state_event(parent, STATE_EVENT_TYPE_DISCOVERY_RECORDED,
						     STATE_SOURCE_RETRIEVAL, data))
			return -1;
	}

	return recording_mixin_persist_session_event(
		parent, SESSION_EVENT_TYPE_EXPLORATION_COMPLETED,
		spv_dict_of("exploration_id", spv_str(report->exploration_id),
			    "child_task_id", spv_str(report->child_task_id),
			    "child_session_id", spv_str(report->child_session_id),
			    "deduplication_key", spv_str(report->deduplication_key),
			    "status", spv_str(exploration_status_str(report->status)), NULL));
}
