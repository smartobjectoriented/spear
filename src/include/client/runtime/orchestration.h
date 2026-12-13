/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Constrained synchronous orchestration for the trusted explorer and
 * reviewer roles.
 *
 * The generic delegation contract wraps, rather than erases, their typed
 * deliverables. It supports no arbitrary role, no recursion, no parallelism
 * and never hands a child transcript to the parent.
 */

#ifndef RUNTIME_ORCHESTRATION_H
#define RUNTIME_ORCHESTRATION_H

#include <common/sp.h>
#include <client/agent/integration/agent_roles.h>

struct agent_context;
struct agent_role_spec;
struct agent_runtime;
struct budget_manager;
struct cancellation_source;
struct context_item;
struct model_backend;
struct session_handle;
struct tool_result_envelope;
struct working_state;

/**
 * @brief How a delegation ended.
 */

enum delegation_status {
	DELEGATION_STATUS_COMPLETED,
	DELEGATION_STATUS_PARTIAL,
	DELEGATION_STATUS_FAILED,
	DELEGATION_STATUS_CANCELLED,
	DELEGATION_STATUS_BLOCKED,
	DELEGATION_STATUS_BUDGET_EXHAUSTED,
};

/**
 * @brief Gives the serialized name of a delegation status.
 *
 * @param status  Delegation status.
 * @return The name used in records and traces, e.g. "budget_exhausted".
 */

const char *delegation_status_str(enum delegation_status status);

/**
 * @brief Reads a delegation status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool delegation_status_parse(const char *text, enum delegation_status *out);

/**
 * @brief Work handed to a trusted child role, with its allowance.
 *
 * A request may only narrow what the role already allows.
 */

struct delegation_request {
	const char *parent_task_id;
	enum agent_role role;
	const char *objective;
	struct sp_strv *scope;
	struct sp_strv *context_manifest;
	const char *expected_deliverable_type;
	const char *tool_policy;
	const char *execution_mode;
	const char *model_override;		/**< May be NULL. */
	int64_t context_budget;
	int64_t model_turn_budget;
	int64_t tool_call_budget;
	sp_val *wall_time_ms;			/**< Int; NULL sets no wall-time limit. */
	const char *cancellation_relationship;
	bool recursion_allowed;
	const char *delegation_id;
};

/**
 * @brief Optional fields of a delegation request.
 *
 * Integer fields are taken as given, so start from
 * DELEGATION_REQUEST_OPTS_DEFAULT; a NULL string selects its default.
 */

struct delegation_request_opts {
	const char *tool_policy;		/**< NULL: "trusted_role_default". */
	const char *execution_mode;		/**< NULL: "safe". */
	const char *model_override;
	int64_t context_budget;
	int64_t model_turn_budget;
	int64_t tool_call_budget;
	sp_val *wall_time_ms;
	const char *cancellation_relationship;	/**< NULL: "parent_to_child". */
	bool recursion_allowed;
	const char *delegation_id;		/**< NULL: a fresh "delegate_<hex>". */
};

/** Initializer holding the default optional fields of a delegation request. */

#define DELEGATION_REQUEST_OPTS_DEFAULT \
	{ .context_budget = 32768, .model_turn_budget = 8, .tool_call_budget = 16 }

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
						  const struct delegation_request_opts *opts);

/**
 * @brief What a delegation consumed.
 */

struct delegation_usage {
	int64_t model_turns;
	int64_t tool_calls;
	int64_t input_tokens;
	int64_t output_tokens;
};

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
					      int64_t input_tokens, int64_t output_tokens);

/**
 * @brief Outcome of a delegation; a failed one is an outcome, not an error.
 */

struct delegation_result {
	const char *delegation_id;
	enum agent_role role;
	enum delegation_status status;
	sp_val *deliverable;			/**< Pointer value tagged "exploration_report"
						 *   or "review_result"; NULL when the child
						 *   produced nothing. */
	struct sp_strv *evidence_references;
	struct delegation_usage *usage;
	const char *terminal_reason;
	struct sp_strv *uncertainties;
	struct sp_strv *errors;
};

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
						const struct sp_strv *errors);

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

sp_val *delegation_result_persistence_record(const struct delegation_result *self);

/**
 * @brief Roles a delegation may name; trusted code owns their capabilities.
 */

struct trusted_role_registry;

/**
 * @brief Creates the registry of the explorer and reviewer roles.
 *
 * @return The registry.
 */

struct trusted_role_registry *trusted_role_registry_new(void);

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
						      enum agent_role role);

/**
 * @brief Runs one delegated role inside the budget carved out for it.
 *
 * @param ctx      Context given at registration.
 * @param request  Delegation to serve.
 * @param budget   Child budget to charge.
 * @return The result; NULL with a pending error on failure.
 */

typedef struct delegation_result *(*orchestration_delegation_handler_fn)(
	void *ctx, const struct delegation_request *request, struct budget_manager *budget);

/**
 * @brief One synchronous trusted child at a time; never returns a transcript.
 */

struct delegation_manager {
	struct trusted_role_registry *roles;
	struct sp_map *handlers;	/**< Internal: role name -> registered handler. */
};

/**
 * @brief Creates a delegation manager.
 *
 * @param roles  Registry to trust; NULL creates the default one.
 * @return The manager, with no handler.
 */

struct delegation_manager *delegation_manager_new(struct trusted_role_registry *roles);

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
				orchestration_delegation_handler_fn handler, void *ctx);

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
						      struct agent_context *parent);

/**
 * @brief How an exploration ended.
 */

enum exploration_status {
	EXPLORATION_STATUS_COMPLETED,
	EXPLORATION_STATUS_PARTIAL,
	EXPLORATION_STATUS_BLOCKED,
	EXPLORATION_STATUS_FAILED,
	EXPLORATION_STATUS_CANCELLED,
	EXPLORATION_STATUS_STALLED,
	EXPLORATION_STATUS_BUDGET_EXHAUSTED,
};

/**
 * @brief Gives the serialized name of an exploration status.
 *
 * @param status  Exploration status.
 * @return The name used in reports and traces, e.g. "partial".
 */

const char *exploration_status_str(enum exploration_status status);

/**
 * @brief Reads an exploration status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool exploration_status_parse(const char *text, enum exploration_status *out);

/**
 * @brief Makes a new exploration identifier.
 *
 * @return "explore_" followed by 32 random hexadecimal digits.
 */

char *orchestration_new_exploration_id(void);

/**
 * @brief What the explorer is asked to find out.
 */

struct exploration_request {
	const char *parent_task_id;
	const char *objective;
	struct sp_strv *scope;
	struct sp_strv *known_files;
	struct sp_strv *project_rules;
	struct sp_strv *known_facts;
	struct sp_strv *exclusions;
	struct sp_strv *questions;
	const char *expected_deliverable;
	const char *exploration_id;
	const char *deduplication_key;
};

/**
 * @brief Optional fields of an exploration request; NULL selects each default.
 */

struct exploration_request_opts {
	const struct sp_strv *scope;
	const struct sp_strv *known_files;
	const struct sp_strv *project_rules;
	const struct sp_strv *known_facts;
	const struct sp_strv *exclusions;
	const struct sp_strv *questions;
	const char *expected_deliverable;	/**< NULL: "repository architecture and
						 *   relevant file map". */
	const char *exploration_id;		/**< NULL: a fresh identifier. */
	const char *deduplication_key;		/**< NULL:
						 *   "initial_repository_exploration". */
};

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
						    const struct exploration_request_opts *opts);

/**
 * @brief What an exploration found: structured evidence, not task truth.
 */

struct exploration_report {
	const char *exploration_id;
	const char *parent_task_id;
	const char *child_task_id;
	const char *child_session_id;	/**< May be NULL. */
	const char *deduplication_key;
	enum exploration_status status;
	const char *summary;
	struct sp_strv *key_findings;
	struct sp_strv *relevant_files;
	struct sp_strv *entry_points;
	struct sp_strv *symbols;
	struct sp_strv *call_chains;
	struct sp_strv *tests;
	struct sp_strv *architecture;
	struct sp_strv *uncertainties;
	struct sp_strv *unanswered_questions;
	struct sp_strv *evidence_references;
	struct sp_strv *files_inspected;
	int64_t model_calls;
	int64_t tool_calls;
	const char *terminal_reason;
};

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
						  const char *summary);

/**
 * @brief Renders a report as the dict kept on the parent and persisted.
 *
 * @param self  Report.
 * @return A dict with one entry per field, in field order; the status is its
 *         serialized name.
 */

sp_val *exploration_report_to_val(const struct exploration_report *self);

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

struct exploration_report *exploration_report_from_val(const sp_val *raw);

/**
 * @brief Builds the context item that shows the report to the parent.
 *
 * @param self  Report.
 * @return An unprotected retrieved-context item whose payload is capped.
 */

struct context_item *exploration_report_context_item(const struct exploration_report *self);

/**
 * @brief Whether a task gets an exploration, and why.
 */

struct exploration_decision {
	bool should_explore;
	const char *reason;
};

/**
 * @brief Conservative deterministic gate; it adds no model call.
 */

struct exploration_policy;

/**
 * @brief Creates the exploration policy.
 *
 * @return The policy; it holds no state.
 */

struct exploration_policy *exploration_policy_new(void);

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
						       const sp_val *prior_reports);

/**
 * @brief Runs one tool call of a child task and returns its envelope.
 *
 * Same contract as the tool executor of a runtime context, which receives it.
 *
 * @param ctx           Context given with the executor.
 * @param context       Task the call belongs to.
 * @param tool_call_id  Identifier of the call in the model's message.
 * @param name          Tool to run.
 * @param arguments     Arguments of the call, a dict.
 * @param cache         Execution cache of the turn, a dict the executor may fill.
 * @return The result envelope; NULL with a pending error on failure.
 */

typedef struct tool_result_envelope *(*orchestration_tool_executor_fn)(
	void *ctx, struct agent_context *context, const char *tool_call_id, const char *name,
	const sp_val *arguments, sp_val *cache);

/**
 * @brief Opens the session a child task records into.
 *
 * @param ctx     Context given with the factory.
 * @param parent  Runtime context of the parent task.
 * @param state   Working state of the child.
 * @return The session handle; NULL with a pending error on failure.
 */

typedef struct session_handle *(*orchestration_child_session_factory_fn)(
	void *ctx, struct agent_context *parent, struct working_state *state);

/**
 * @brief Gives the backend that serves a model override.
 *
 * @param ctx    Context given with the resolver.
 * @param model  Model name the role overrides with.
 * @return The backend; NULL with a pending error on failure.
 */

typedef struct model_backend *(*orchestration_model_override_resolver_fn)(void *ctx,
									  const char *model);

/**
 * @brief Runs the explorer role as an isolated read-only child task.
 */

struct exploration_service {
	struct agent_runtime *runtime;
	struct agent_role_spec *role;
	orchestration_child_session_factory_fn child_session_factory;	/**< May be NULL. */
	void *child_session_factory_ctx;
	orchestration_model_override_resolver_fn model_override_resolver; /**< May be NULL. */
	void *model_override_resolver_ctx;
	struct cancellation_source *active_cancellation;	/**< Internal: the running
								 *   child's own source. */
};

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
	void *model_override_resolver_ctx);

/**
 * @brief Cancels only the child currently running, never the parent.
 *
 * May be called from another thread than the one exploring.
 *
 * @param self    Service.
 * @param reason  Why; NULL means "Explorer cancelled".
 * @return true when a running child was cancelled by this call.
 */

bool exploration_service_cancel_active(struct exploration_service *self, const char *reason);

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
	struct budget_manager *budget_manager);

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
			       const struct exploration_report *report);

#endif
