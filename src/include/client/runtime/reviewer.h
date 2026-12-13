/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Independent, context-isolated read-only code review orchestration.
 *
 * The reviewer is a child task that sees the requirements, the diff and the
 * verification evidence, and none of the parent's conversation.
 */

#ifndef RUNTIME_REVIEWER_H
#define RUNTIME_REVIEWER_H

#include <common/sp.h>

struct agent_context;
struct agent_role_spec;
struct agent_runtime;
struct budget_manager;
struct cancellation_source;
struct completion_evaluation;
struct context_item;
struct diff_evidence;
struct model_backend;
struct session_handle;
struct tool_result_envelope;
struct working_state;

/**
 * @brief What a review concludes.
 */

enum review_verdict {
	REVIEW_VERDICT_ACCEPT,
	REVIEW_VERDICT_REPAIR_REQUIRED,
	REVIEW_VERDICT_BLOCKED,
};

/**
 * @brief Gives the serialized name of a verdict.
 *
 * @param verdict  Review verdict.
 * @return "accept", "repair_required" or "blocked".
 */

const char *review_verdict_str(enum review_verdict verdict);

/**
 * @brief Reads a verdict from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the verdict when the name is known.
 * @return true when the name is one of the verdicts.
 */

bool review_verdict_parse(const char *text, enum review_verdict *out);

/**
 * @brief How the reviewer child ended.
 */

enum review_execution_status {
	REVIEW_EXECUTION_STATUS_COMPLETED,
	REVIEW_EXECUTION_STATUS_FAILED,
	REVIEW_EXECUTION_STATUS_CANCELLED,
	REVIEW_EXECUTION_STATUS_STALLED,
	REVIEW_EXECUTION_STATUS_BUDGET_EXHAUSTED,
};

/**
 * @brief Gives the serialized name of an execution status.
 *
 * @param status  Review execution status.
 * @return The name used in results and traces, e.g. "completed".
 */

const char *review_execution_status_str(enum review_execution_status status);

/**
 * @brief Reads an execution status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool review_execution_status_parse(const char *text, enum review_execution_status *out);

/**
 * @brief How serious a finding is.
 */

enum finding_severity {
	FINDING_SEVERITY_CRITICAL,
	FINDING_SEVERITY_HIGH,
	FINDING_SEVERITY_MEDIUM,
	FINDING_SEVERITY_LOW,
};

/**
 * @brief Gives the serialized name of a severity.
 *
 * @param severity  Finding severity.
 * @return "critical", "high", "medium" or "low".
 */

const char *finding_severity_str(enum finding_severity severity);

/**
 * @brief Reads a severity from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the severity when the name is known.
 * @return true when the name is one of the severities.
 */

bool finding_severity_parse(const char *text, enum finding_severity *out);

/**
 * @brief What a finding is about.
 */

enum finding_category {
	FINDING_CATEGORY_REQUIREMENT_MISSING,
	FINDING_CATEGORY_FUNCTIONAL_REGRESSION,
	FINDING_CATEGORY_VERIFICATION_GAP,
	FINDING_CATEGORY_TEST_GAP,
	FINDING_CATEGORY_UNSAFE_CHANGE,
	FINDING_CATEGORY_UNRELATED_CHANGE,
	FINDING_CATEGORY_PROJECT_RULE_VIOLATION,
	FINDING_CATEGORY_INCOMPLETE_ERROR_HANDLING,
	FINDING_CATEGORY_COMPATIBILITY_ISSUE,
	FINDING_CATEGORY_SECURITY_ISSUE,
	FINDING_CATEGORY_MAINTAINABILITY_ISSUE,
};

/**
 * @brief Gives the serialized name of a finding category.
 *
 * @param category  Finding category.
 * @return The name used in results, e.g. "verification_gap".
 */

const char *finding_category_str(enum finding_category category);

/**
 * @brief Reads a finding category from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the category when the name is known.
 * @return true when the name is one of the categories.
 */

bool finding_category_parse(const char *text, enum finding_category *out);

/**
 * @brief One thing the review found.
 */

struct review_finding {
	enum finding_severity severity;
	enum finding_category category;
	const char *description;
	const char *affected_path;		/**< May be NULL. */
	const char *symbol;			/**< May be NULL. */
	const char *requirement_reference;	/**< May be NULL. */
	const char *evidence_reference;		/**< May be NULL. */
	double confidence;			/**< Between 0 and 1. */
	bool blocking;
	const char *suggested_remediation;	/**< May be NULL. */
};

/**
 * @brief Creates a validated finding.
 *
 * @param severity               How serious it is.
 * @param category               What it is about.
 * @param description            What was found.
 * @param affected_path          File concerned; may be NULL.
 * @param symbol                 Symbol concerned; may be NULL.
 * @param requirement_reference  Requirement it is tied to; may be NULL.
 * @param evidence_reference     Evidence it cites; may be NULL.
 * @param confidence             Callers without a figure pass 0.5.
 * @param blocking               Whether it prevents acceptance.
 * @param suggested_remediation  What to do about it; may be NULL.
 * @return The finding; NULL with a pending error on failure.
 * @exception ValueError when the description is blank or the confidence is
 *            outside [0, 1].
 */

struct review_finding *review_finding_new(enum finding_severity severity,
					  enum finding_category category,
					  const char *description, const char *affected_path,
					  const char *symbol, const char *requirement_reference,
					  const char *evidence_reference, double confidence,
					  bool blocking, const char *suggested_remediation);

/**
 * @brief Renders a finding as a dict.
 *
 * @param self  Finding.
 * @return A dict with one entry per field, in field order; severity and
 *         category are their serialized names.
 */

sp_val *review_finding_to_val(const struct review_finding *self);

/**
 * @brief Makes a new review identifier.
 *
 * @return "review_" followed by 32 random hexadecimal digits.
 */

char *reviewer_new_review_id(void);

/**
 * @brief Everything the reviewer is allowed to see, and its allowance.
 */

struct review_request {
	const char *parent_task_id;
	const char *original_objective;
	int64_t mutation_generation;
	struct diff_evidence *diff;
	struct sp_strv *user_constraints;
	struct sp_strv *acceptance_criteria;
	struct sp_strv *project_rules;
	struct sp_strv *modified_files;
	struct sp_strv *created_files;
	struct sp_strv *deleted_files;
	const char *verification_status;
	sp_val *verification_evidence;		/**< List of dicts. */
	sp_val *project_bench_evidence;		/**< List of dicts. */
	sp_val *unresolved_failures;		/**< List of dicts. */
	const char *checkpoint_id;		/**< May be NULL. */
	const char *checkpoint_status;		/**< May be NULL. */
	struct sp_strv *result_references;
	sp_val *exploration_findings;		/**< List of dicts. */
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	const char *review_id;
	const char *deduplication_key;
};

/**
 * @brief Optional fields of a review request.
 *
 * Integer fields are taken as given, so start from
 * REVIEW_REQUEST_OPTS_DEFAULT; a NULL pointer selects its default, an empty
 * list where the field is a list.
 */

struct review_request_opts {
	const struct sp_strv *user_constraints;
	const struct sp_strv *acceptance_criteria;
	const struct sp_strv *project_rules;
	const struct sp_strv *modified_files;
	const struct sp_strv *created_files;
	const struct sp_strv *deleted_files;
	const char *verification_status;	/**< NULL: the unverified status. */
	sp_val *verification_evidence;
	sp_val *project_bench_evidence;
	sp_val *unresolved_failures;
	const char *checkpoint_id;
	const char *checkpoint_status;
	const struct sp_strv *result_references;
	sp_val *exploration_findings;
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	const char *review_id;			/**< NULL: a fresh identifier. */
	const char *deduplication_key;		/**< NULL: "review_generation_<n>". */
};

/** Initializer holding the default optional fields of a review request. */

#define REVIEW_REQUEST_OPTS_DEFAULT \
	{ .max_model_turns = 8, .max_tool_calls = 16, .context_limit = 32768 }

/**
 * @brief Creates a validated review request.
 *
 * Without an explicit key, one review is kept per mutation generation.
 *
 * @param parent_task_id       Task whose change is reviewed.
 * @param original_objective   What the task was asked.
 * @param mutation_generation  Generation of the change under review.
 * @param diff                 Grounded diff of the change.
 * @param opts                 Optional fields; NULL means the defaults.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the parent task is empty, the objective blank,
 *            the generation negative, or a budget not positive.
 */

struct review_request *review_request_new(const char *parent_task_id,
					  const char *original_objective,
					  int64_t mutation_generation, struct diff_evidence *diff,
					  const struct review_request_opts *opts);

/**
 * @brief Lists the files the change touched.
 *
 * @param self  Request.
 * @return Modified, created, then deleted files, each once.
 */

struct sp_strv *review_request_changed_files(const struct review_request *self);

/**
 * @brief Renders what the reviewer is shown: requirements and evidence.
 *
 * The parent's conversation is deliberately absent, which is what makes the
 * review independent.
 *
 * @param self  Request.
 * @return A dict with the objective, constraints, criteria, files, diff,
 *         verification and bench evidence, failures, checkpoint, references,
 *         exploration findings and review budget.
 */

sp_val *review_request_context_payload(const struct review_request *self);

/**
 * @brief Outcome of a review, validated by the harness.
 */

struct review_result {
	const char *review_id;
	const char *parent_task_id;
	const char *child_task_id;
	const char *child_session_id;		/**< May be NULL. */
	const char *deduplication_key;
	int64_t mutation_generation;
	enum review_execution_status status;
	enum review_verdict verdict;
	double confidence;
	struct sp_vec *blocking_findings;	/**< struct review_finding *. */
	struct sp_vec *non_blocking_findings;	/**< struct review_finding *. */
	struct sp_strv *requirement_coverage;
	const char *verification_assessment;
	struct sp_strv *suspected_regressions;
	struct sp_strv *unrelated_changes;
	struct sp_strv *test_gaps;
	struct sp_strv *security_concerns;
	struct sp_strv *recommended_repairs;
	struct sp_strv *evidence_references;
	struct sp_strv *files_inspected;
	int64_t model_calls;
	int64_t tool_calls;
	const char *terminal_reason;
	const char *diff_reference;		/**< May be NULL. */
};

/**
 * @brief Creates a result with its lists empty.
 *
 * The assessment starts empty, the counters at zero, the terminal reason
 * reads "completed" and there is no diff reference; the caller fills the
 * other fields.
 *
 * @param review_id            Identifier of the request answered.
 * @param parent_task_id       Task whose change was reviewed.
 * @param child_task_id        Task the reviewer ran as.
 * @param child_session_id     Session of the reviewer; may be NULL.
 * @param deduplication_key    Key under which the parent keeps the result.
 * @param mutation_generation  Generation reviewed.
 * @param status               How the reviewer ended.
 * @param verdict              What it concluded.
 * @param confidence           Confidence in the verdict.
 * @return The result.
 */

struct review_result *review_result_new(const char *review_id, const char *parent_task_id,
					const char *child_task_id, const char *child_session_id,
					const char *deduplication_key,
					int64_t mutation_generation,
					enum review_execution_status status,
					enum review_verdict verdict, double confidence);

/**
 * @brief Renders a result as the dict kept on the parent and persisted.
 *
 * @param self  Result.
 * @return A dict with one entry per field, in field order; enums are their
 *         serialized names and findings are dicts.
 */

sp_val *review_result_to_val(const struct review_result *self);

/**
 * @brief Reads a result back from its dict.
 *
 * The two finding lists restore the blocking split the validator decided.
 *
 * @param raw  Dict written by review_result_to_val().
 * @return The result; NULL with a pending error on failure.
 * @exception KeyError when the status, the verdict or a finding's category or
 *            description is missing.
 * @exception ValueError when an enum name is unknown or a finding is invalid.
 * @exception TypeError when a required field is missing or an unknown one is
 *            present.
 */

struct review_result *review_result_from_val(const sp_val *raw);

/**
 * @brief Builds the context item that shows the review to the parent.
 *
 * Findings and repairs only; the reviewer's transcript never reaches the
 * parent.
 *
 * @param self  Result.
 * @return A protected retrieved-context item whose payload is capped.
 */

struct context_item *review_result_repair_context_item(const struct review_result *self);

/**
 * @brief Whether a task gets a review, and why.
 */

struct review_decision {
	bool should_review;
	const char *reason;
};

/**
 * @brief Decides which changes warrant an independent review.
 */

struct review_policy;

/**
 * @brief Creates the review policy.
 *
 * @return The policy; it holds no state.
 */

struct review_policy *review_policy_new(void);

/**
 * @brief Decides whether a task's changes warrant an independent review.
 *
 * A change is reviewed when it spans files, was given criteria to meet,
 * touched code, or had a project bench run against it.
 *
 * @param self   Policy.
 * @param state  Working state of the task.
 * @return The decision.
 */

struct review_decision *review_policy_decide(const struct review_policy *self,
					     const struct working_state *state);

/**
 * @brief Tells whether the task may complete.
 *
 * A reviewable task completes only once verified and accepted.
 *
 * @param self          Policy.
 * @param state         Working state of the task.
 * @param verification  Completion evaluation of the current generation.
 * @return true when no review is due or the current one accepted verified work.
 */

bool review_policy_completion_allowed(const struct review_policy *self,
				      const struct working_state *state,
				      const struct completion_evaluation *verification);

/**
 * @brief How many repair cycles a review may trigger.
 */

struct review_repair_policy {
	int64_t maximum_cycles;
};

/**
 * @brief Creates a repair policy.
 *
 * @param maximum_cycles  Repair cycles allowed; callers without a preference
 *                        pass 1.
 * @return The policy; NULL with a pending error on failure.
 * @exception ValueError when maximum_cycles is negative.
 */

struct review_repair_policy *review_repair_policy_new(int64_t maximum_cycles);

/**
 * @brief Tells whether a review result may start another repair cycle.
 *
 * @param self              Policy.
 * @param completed_cycles  Repair cycles already run.
 * @param result            Review result at hand.
 * @return true when repairs are required and cycles remain.
 */

bool review_repair_policy_allows(const struct review_repair_policy *self,
				 int64_t completed_cycles, const struct review_result *result);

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

typedef struct tool_result_envelope *(*reviewer_tool_executor_fn)(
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

typedef struct session_handle *(*reviewer_child_session_factory_fn)(
	void *ctx, struct agent_context *parent, struct working_state *state);

/**
 * @brief Gives the backend that serves a model override.
 *
 * @param ctx    Context given with the resolver.
 * @param model  Model name the role overrides with.
 * @return The backend; NULL with a pending error on failure.
 */

typedef struct model_backend *(*reviewer_model_override_resolver_fn)(void *ctx,
								     const char *model);

/**
 * @brief Runs the reviewer role as an isolated read-only child task.
 */

struct review_service {
	struct agent_runtime *runtime;
	struct agent_role_spec *role;
	reviewer_child_session_factory_fn child_session_factory;	/**< May be NULL. */
	void *child_session_factory_ctx;
	reviewer_model_override_resolver_fn model_override_resolver;	/**< May be NULL. */
	void *model_override_resolver_ctx;
	struct cancellation_source *active_cancellation;	/**< Internal: the running
								 *   child's own source. */
};

/**
 * @brief Creates a review service.
 *
 * @param runtime                      Runtime the child runs on.
 * @param role                         Role specification; NULL takes the
 *                                     reviewer defaults.
 * @param child_session_factory        Opens the child's session; may be NULL.
 * @param child_session_factory_ctx    Passed to the factory.
 * @param model_override_resolver      Resolves the role's model override; may
 *                                     be NULL.
 * @param model_override_resolver_ctx  Passed to the resolver.
 * @return The service.
 */

struct review_service *review_service_new(
	struct agent_runtime *runtime, struct agent_role_spec *role,
	reviewer_child_session_factory_fn child_session_factory, void *child_session_factory_ctx,
	reviewer_model_override_resolver_fn model_override_resolver,
	void *model_override_resolver_ctx);

/**
 * @brief Cancels only the review currently running, never the parent.
 *
 * May be called from another thread than the one reviewing.
 *
 * @param self    Service.
 * @param reason  Why; NULL means "Reviewer cancelled".
 * @return true when a running review was cancelled by this call.
 */

bool review_service_cancel_active(struct review_service *self, const char *reason);

/**
 * @brief Reviews once per deduplication key and records the result on the parent.
 *
 * Both the request and the role cap the child, and the smaller wins. A review
 * that fails outright still yields a result, with a blocked verdict.
 *
 * @param self               Service.
 * @param request            What to review.
 * @param parent             Runtime context of the parent task.
 * @param tools              struct tool_definition * items exposed to the child.
 * @param tool_executor      Executes the child's tool calls.
 * @param tool_executor_ctx  Passed to the executor.
 * @param budget_manager     Budget of the child; may be NULL.
 * @return The result, the stored one when a completed review of the key
 *         exists; NULL with a pending error on failure.
 * @exception ValueError when the role overrides the model and no resolver
 *            was given.
 */

struct review_result *review_service_review(struct review_service *self,
					    const struct review_request *request,
					    struct agent_context *parent,
					    const struct sp_vec *tools,
					    reviewer_tool_executor_fn tool_executor,
					    void *tool_executor_ctx,
					    struct budget_manager *budget_manager);

/**
 * @brief Records a review on the parent as a state event, exactly once.
 *
 * The result is kept, shown as a context item, persisted and traced by
 * verdict.
 *
 * @param parent  Runtime context of the parent task.
 * @param result  Result to record.
 * @return 0, or -1 with the pending error of the state or session event.
 */

int review_service_ingest(struct agent_context *parent, const struct review_result *result);

/**
 * @brief Assembles the review request from what the parent task recorded.
 *
 * @param parent         Runtime context of the parent task.
 * @param diff           Grounded diff of the change.
 * @param evaluation     Completion evaluation of the current generation.
 * @param project_rules  Project rules relevant to the review; NULL means none.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the recorded task cannot form a valid request.
 */

struct review_request *reviewer_review_request_from_parent(
	struct agent_context *parent, struct diff_evidence *diff,
	const struct completion_evaluation *evaluation, const struct sp_strv *project_rules);

#endif
