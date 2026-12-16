/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class AgentContext;
class AgentRoleSpec;
class AgentRuntime;
class BudgetManager;
class CancellationSource;
class ContextItem;
class DelegationManager;
class DelegationRequest;
class DelegationResult;
class DelegationUsage;
class ExplorationPolicy;
class ExplorationReport;
class ExplorationRequest;
class ExplorationService;
class ModelBackend;
class SessionHandle;
class ToolResultEnvelope;
class TrustedRoleRegistry;
class WorkingState;

/**
 * @brief Runs one delegated role inside the budget carved out for it.
 *
 * @param ctx      Context given at registration.
 * @param request  Delegation to serve.
 * @param budget   Child budget to charge.
 * @return The result; NULL with a pending error on failure.
 */

typedef DelegationResult *(*orchestration_delegation_handler_fn)(
	void *ctx, const DelegationRequest *request, BudgetManager *budget);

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

typedef ToolResultEnvelope *(*orchestration_tool_executor_fn)(
	void *ctx, AgentContext *context, const char *tool_call_id, const char *name,
	const sp_val *arguments, sp_val *cache);

/**
 * @brief Opens the session a child task records into.
 *
 * @param ctx     Context given with the factory.
 * @param parent  Runtime context of the parent task.
 * @param state   Working state of the child.
 * @return The session handle; NULL with a pending error on failure.
 */

typedef SessionHandle *(*orchestration_child_session_factory_fn)(
	void *ctx, AgentContext *parent, WorkingState *state);

/**
 * @brief Gives the backend that serves a model override.
 *
 * @param ctx    Context given with the resolver.
 * @param model  Model name the role overrides with.
 * @return The backend; NULL with a pending error on failure.
 */

typedef ModelBackend *(*orchestration_model_override_resolver_fn)(void *ctx,
									  const char *model);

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

class DelegationRequest {
public:
	const char *parent_task_id;
	enum agent_role role;
	const char *objective;
	Strv *scope;
	Strv *context_manifest;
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

	static DelegationRequest *create(const char *parent_task_id, enum agent_role role,
						 const char *objective, const Strv *scope,
						 const Strv *context_manifest,
						 const char *expected_deliverable_type,
						 const struct delegation_request_opts *opts);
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
 * @brief What a delegation consumed.
 */

class DelegationUsage {
public:
	int64_t model_turns;
	int64_t tool_calls;
	int64_t input_tokens;
	int64_t output_tokens;

	/**
	 * @brief Creates a usage record.
	 *
	 * @param model_turns    Model turns spent.
	 * @param tool_calls     Tool calls made.
	 * @param input_tokens   Input tokens spent.
	 * @param output_tokens  Output tokens spent.
	 * @return The record.
	 */

	static DelegationUsage *create(int64_t model_turns, int64_t tool_calls,
					       int64_t input_tokens, int64_t output_tokens);
};

/**
 * @brief Outcome of a delegation; a failed one is an outcome, not an error.
 */

class DelegationResult {
public:
	const char *delegation_id;
	enum agent_role role;
	enum delegation_status status;
	sp_val *deliverable;			/**< Pointer value tagged "exploration_report"
						 *   or "review_result"; NULL when the child
						 *   produced nothing. */
	Strv *evidence_references;
	DelegationUsage *usage;
	const char *terminal_reason;
	Strv *uncertainties;
	Strv *errors;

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

	static DelegationResult *create(const char *delegation_id, enum agent_role role,
						enum delegation_status status, sp_val *deliverable,
						const Strv *evidence_references,
						DelegationUsage *usage,
						const char *terminal_reason,
						const Strv *uncertainties,
						const Strv *errors);

	/**
	 * @brief Renders what the parent keeps of a delegation.
	 *
	 * Only a reference to the deliverable is recorded, never the deliverable
	 * itself.
	 *
	 * @return A dict with the identifiers, status, deliverable reference,
	 *         evidence references, usage, terminal reason and the two counts.
	 */

	sp_val *persistence_record() const;
};

/**
 * @brief Roles a delegation may name; trusted code owns their capabilities.
 */

/**
 * @brief The registry holds no state: the trusted roles are fixed in code.
 */

class TrustedRoleRegistry {
public:
	char unused;

	/**
	 * @brief Creates the registry of the explorer and reviewer roles.
	 *
	 * @return The registry.
	 */

	static TrustedRoleRegistry *create();

	/**
	 * @brief Gives the specification of a trusted role.
	 *
	 * @param role  Role named by a request.
	 * @return A fresh specification with the role's defaults; NULL with a pending
	 *         error on failure.
	 * @exception ValueError when the role is not a trusted one.
	 */

	AgentRoleSpec *resolve(enum agent_role role) const;
};

/**
 * @brief One synchronous trusted child at a time; never returns a transcript.
 */

class DelegationManager {
public:
	TrustedRoleRegistry *roles;
	Map *handlers;	/**< Internal: role name -> registered handler. */

	/**
	 * @brief Creates a delegation manager.
	 *
	 * @param roles  Registry to trust; NULL creates the default one.
	 * @return The manager, with no handler.
	 */

	static DelegationManager *create(TrustedRoleRegistry *roles);

	/**
	 * @brief Wires a trusted role to the code that runs it.
	 *
	 * @param role     Role served.
	 * @param handler  Function running the role.
	 * @param ctx      Passed to the handler.
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError when the role is not trusted or already has a handler.
	 */

	int register_(enum agent_role role, orchestration_delegation_handler_fn handler, void *ctx);

	/**
	 * @brief Runs a delegation and records its outcome on the parent.
	 *
	 * The child's budget is carved out of the parent's. However the child ends,
	 * budget exhaustion and handler failures included, the parent gets a result;
	 * it is appended to the parent's delegation results, persisted and traced.
	 *
	 * @param request  Delegation to run.
	 * @param parent   Runtime context of the delegating task.
	 * @return The result; NULL with a pending error on failure.
	 * @exception ValueError when the request belongs to another task, tries to
	 *            widen the trusted role, or names a role without a handler.
	 */

	DelegationResult *delegate(const DelegationRequest *request,
					   AgentContext *parent);
};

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

class ExplorationRequest {
public:
	const char *parent_task_id;
	const char *objective;
	Strv *scope;
	Strv *known_files;
	Strv *project_rules;
	Strv *known_facts;
	Strv *exclusions;
	Strv *questions;
	const char *expected_deliverable;
	const char *exploration_id;
	const char *deduplication_key;

	/**
	 * @brief Creates a validated exploration request.
	 *
	 * @param parent_task_id  Task asking for the exploration.
	 * @param objective       What to explore.
	 * @param opts            Optional fields; NULL means the defaults.
	 * @return The request; NULL with a pending error on failure.
	 * @exception ValueError when the parent task is empty or the objective blank.
	 */

	static ExplorationRequest *create(const char *parent_task_id, const char *objective,
						  const struct exploration_request_opts *opts);
};

/**
 * @brief Optional fields of an exploration request; NULL selects each default.
 */

struct exploration_request_opts {
	const Strv *scope;
	const Strv *known_files;
	const Strv *project_rules;
	const Strv *known_facts;
	const Strv *exclusions;
	const Strv *questions;
	const char *expected_deliverable;	/**< NULL: "repository architecture and
						 *   relevant file map". */
	const char *exploration_id;		/**< NULL: a fresh identifier. */
	const char *deduplication_key;		/**< NULL:
						 *   "initial_repository_exploration". */
};

/**
 * @brief What an exploration found: structured evidence, not task truth.
 */

class ExplorationReport {
public:
	const char *exploration_id;
	const char *parent_task_id;
	const char *child_task_id;
	const char *child_session_id;	/**< May be NULL. */
	const char *deduplication_key;
	enum exploration_status status;
	const char *summary;
	Strv *key_findings;
	Strv *relevant_files;
	Strv *entry_points;
	Strv *symbols;
	Strv *call_chains;
	Strv *tests;
	Strv *architecture;
	Strv *uncertainties;
	Strv *unanswered_questions;
	Strv *evidence_references;
	Strv *files_inspected;
	int64_t model_calls;
	int64_t tool_calls;
	const char *terminal_reason;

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

	static ExplorationReport *create(const char *exploration_id,
						 const char *parent_task_id,
						 const char *child_task_id,
						 const char *child_session_id,
						 const char *deduplication_key,
						 enum exploration_status status,
						 const char *summary);

	/**
	 * @brief Renders a report as the dict kept on the parent and persisted.
	 *
	 * @return A dict with one entry per field, in field order; the status is its
	 *         serialized name.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads a report back from its dict.
	 *
	 * @param raw  Dict written by ExplorationReport::to_val().
	 * @return The report; NULL with a pending error on failure.
	 * @exception KeyError when the status is missing.
	 * @exception ValueError when the status is not a known one.
	 * @exception TypeError when a required field is missing or an unknown one is
	 *            present.
	 */

	static ExplorationReport *from_val(const sp_val *raw);

	/**
	 * @brief Builds the context item that shows the report to the parent.
	 *
	 * @return An unprotected retrieved-context item whose payload is capped.
	 */

	ContextItem *context_item() const;
};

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

/**
 * @brief The policy holds no state; the member only gives the struct a size.
 */

class ExplorationPolicy {
public:
	char unused;

	/**
	 * @brief Creates the exploration policy.
	 *
	 * @return The policy; it holds no state.
	 */

	static ExplorationPolicy *create();

	/**
	 * @brief Decides whether an objective calls for repository-scale discovery.
	 *
	 * A previous report or a named file settles it against exploring.
	 *
	 * @param objective      Text of the request.
	 * @param known_files    Files already identified; NULL means none.
	 * @param prior_reports  List of report dicts the task already holds; NULL
	 *                       means none.
	 * @return The decision.
	 */

	struct exploration_decision *decide(const char *objective,
					    const Strv *known_files,
					    const sp_val *prior_reports) const;
};

/**
 * @brief Runs the explorer role as an isolated read-only child task.
 */

class ExplorationService {
public:
	AgentRuntime *runtime;
	AgentRoleSpec *role;
	orchestration_child_session_factory_fn child_session_factory;	/**< May be NULL. */
	void *child_session_factory_ctx;
	orchestration_model_override_resolver_fn model_override_resolver; /**< May be NULL. */
	void *model_override_resolver_ctx;
	CancellationSource *active_cancellation;	/**< Internal: the running
								 *   child's own source. */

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

	static ExplorationService *create(AgentRuntime *runtime,
						  AgentRoleSpec *role,
						  orchestration_child_session_factory_fn child_session_factory,
						  void *child_session_factory_ctx,
						  orchestration_model_override_resolver_fn model_override_resolver,
						  void *model_override_resolver_ctx);

	/**
	 * @brief Cancels only the child currently running, never the parent.
	 *
	 * May be called from another thread than the one exploring.
	 *
	 * @param reason  Why; NULL means "Explorer cancelled".
	 * @return true when a running child was cancelled by this call.
	 */

	bool cancel_active(const char *reason);

	/**
	 * @brief Explores once per deduplication key and folds the report into the parent.
	 *
	 * The child shares the parent's project rules and none of its conversation,
	 * has no checkpoint, and is cancelled with the parent. A child that fails
	 * outright still yields a report.
	 *
	 * @param request            What to explore.
	 * @param parent             Runtime context of the parent task.
	 * @param tools              ToolDefinition * items exposed to the child.
	 * @param tool_executor      Executes the child's tool calls.
	 * @param tool_executor_ctx  Passed to the executor.
	 * @param budget_manager     Budget of the child; may be NULL.
	 * @return The report, the stored one when the key was already explored; NULL
	 *         with a pending error on failure.
	 * @exception ValueError when the role overrides the model and no resolver
	 *            was given.
	 */

	ExplorationReport *explore(const ExplorationRequest *request,
					   AgentContext *parent, const Vec *tools,
					   orchestration_tool_executor_fn tool_executor,
					   void *tool_executor_ctx,
					   BudgetManager *budget_manager);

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

	static int ingest(AgentContext *parent, const ExplorationReport *report);
};

#endif
