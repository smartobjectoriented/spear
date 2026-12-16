/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Independent, context-isolated read-only code review orchestration.
 *
 * The reviewer is a child task that sees the requirements, the diff and the
 * verification evidence, and none of the parent's conversation.
 */

#ifndef RUNTIME_REVIEWER_H
#define RUNTIME_REVIEWER_H

#include <common/sp.h>

class AgentContext;
class AgentRoleSpec;
class AgentRuntime;
class BudgetManager;
class CancellationSource;
class CompletionEvaluation;
class ContextItem;
class DiffEvidence;
class ModelBackend;
class ReviewFinding;
class ReviewPolicy;
class ReviewRepairPolicy;
class ReviewRequest;
class ReviewResult;
class ReviewService;
class SessionHandle;
class ToolResultEnvelope;
class WorkingState;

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

typedef ToolResultEnvelope *(*reviewer_tool_executor_fn)(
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

typedef SessionHandle *(*reviewer_child_session_factory_fn)(
	void *ctx, AgentContext *parent, WorkingState *state);

/**
 * @brief Gives the backend that serves a model override.
 *
 * @param ctx    Context given with the resolver.
 * @param model  Model name the role overrides with.
 * @return The backend; NULL with a pending error on failure.
 */

typedef ModelBackend *(*reviewer_model_override_resolver_fn)(void *ctx,
								     const char *model);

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

class ReviewFinding {
public:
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

	static ReviewFinding *create(enum finding_severity severity,
					     enum finding_category category,
					     const char *description, const char *affected_path,
					     const char *symbol, const char *requirement_reference,
					     const char *evidence_reference, double confidence,
					     bool blocking, const char *suggested_remediation);

	/**
	 * @brief Renders a finding as a dict.
	 *
	 * @return A dict with one entry per field, in field order; severity and
	 *         category are their serialized names.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Makes a new review identifier.
 *
 * @return "review_" followed by 32 random hexadecimal digits.
 */

char *reviewer_new_review_id(void);

/**
 * @brief Everything the reviewer is allowed to see, and its allowance.
 */

class ReviewRequest {
public:
	const char *parent_task_id;
	const char *original_objective;
	int64_t mutation_generation;
	DiffEvidence *diff;
	Strv *user_constraints;
	Strv *acceptance_criteria;
	Strv *project_rules;
	Strv *modified_files;
	Strv *created_files;
	Strv *deleted_files;
	const char *verification_status;
	sp_val *verification_evidence;		/**< List of dicts. */
	sp_val *project_bench_evidence;		/**< List of dicts. */
	sp_val *unresolved_failures;		/**< List of dicts. */
	const char *checkpoint_id;		/**< May be NULL. */
	const char *checkpoint_status;		/**< May be NULL. */
	Strv *result_references;
	sp_val *exploration_findings;		/**< List of dicts. */
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	const char *review_id;
	const char *deduplication_key;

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

	static ReviewRequest *create(const char *parent_task_id,
					     const char *original_objective,
					     int64_t mutation_generation,
					     DiffEvidence *diff,
					     const struct review_request_opts *opts);

	/**
	 * @brief Lists the files the change touched.
	 *
	 * @return Modified, created, then deleted files, each once.
	 */

	Strv *changed_files() const;

	/**
	 * @brief Renders what the reviewer is shown: requirements and evidence.
	 *
	 * The parent's conversation is deliberately absent, which is what makes the
	 * review independent.
	 *
	 * @return A dict with the objective, constraints, criteria, files, diff,
	 *         verification and bench evidence, failures, checkpoint, references,
	 *         exploration findings and review budget.
	 */

	sp_val *context_payload() const;
};

/**
 * @brief Optional fields of a review request.
 *
 * Integer fields are taken as given, so start from
 * REVIEW_REQUEST_OPTS_DEFAULT; a NULL pointer selects its default, an empty
 * list where the field is a list.
 */

struct review_request_opts {
	const Strv *user_constraints;
	const Strv *acceptance_criteria;
	const Strv *project_rules;
	const Strv *modified_files;
	const Strv *created_files;
	const Strv *deleted_files;
	const char *verification_status;	/**< NULL: the unverified status. */
	sp_val *verification_evidence;
	sp_val *project_bench_evidence;
	sp_val *unresolved_failures;
	const char *checkpoint_id;
	const char *checkpoint_status;
	const Strv *result_references;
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
 * @brief Outcome of a review, validated by the harness.
 */

class ReviewResult {
public:
	const char *review_id;
	const char *parent_task_id;
	const char *child_task_id;
	const char *child_session_id;		/**< May be NULL. */
	const char *deduplication_key;
	int64_t mutation_generation;
	enum review_execution_status status;
	enum review_verdict verdict;
	double confidence;
	Vec *blocking_findings;	/**< ReviewFinding *. */
	Vec *non_blocking_findings;	/**< ReviewFinding *. */
	Strv *requirement_coverage;
	const char *verification_assessment;
	Strv *suspected_regressions;
	Strv *unrelated_changes;
	Strv *test_gaps;
	Strv *security_concerns;
	Strv *recommended_repairs;
	Strv *evidence_references;
	Strv *files_inspected;
	int64_t model_calls;
	int64_t tool_calls;
	const char *terminal_reason;
	const char *diff_reference;		/**< May be NULL. */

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

	static ReviewResult *create(const char *review_id, const char *parent_task_id,
					    const char *child_task_id, const char *child_session_id,
					    const char *deduplication_key,
					    int64_t mutation_generation,
					    enum review_execution_status status,
					    enum review_verdict verdict, double confidence);

	/**
	 * @brief Renders a result as the dict kept on the parent and persisted.
	 *
	 * @return A dict with one entry per field, in field order; enums are their
	 *         serialized names and findings are dicts.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Reads a result back from its dict.
	 *
	 * The two finding lists restore the blocking split the validator decided.
	 *
	 * @param raw  Dict written by ReviewResult::to_val().
	 * @return The result; NULL with a pending error on failure.
	 * @exception KeyError when the status, the verdict or a finding's category or
	 *            description is missing.
	 * @exception ValueError when an enum name is unknown or a finding is invalid.
	 * @exception TypeError when a required field is missing or an unknown one is
	 *            present.
	 */

	static ReviewResult *from_val(const sp_val *raw);

	/**
	 * @brief Builds the context item that shows the review to the parent.
	 *
	 * Findings and repairs only; the reviewer's transcript never reaches the
	 * parent.
	 *
	 * @return A protected retrieved-context item whose payload is capped.
	 */

	ContextItem *repair_context_item() const;
};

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

/**
 * @brief The policy holds no state; the member only gives the struct a size.
 */

class ReviewPolicy {
public:
	char unused;

	/**
	 * @brief Creates the review policy.
	 *
	 * @return The policy; it holds no state.
	 */

	static ReviewPolicy *create();

	/**
	 * @brief Decides whether a task's changes warrant an independent review.
	 *
	 * A change is reviewed when it spans files, was given criteria to meet,
	 * touched code, or had a project bench run against it.
	 *
	 * @param state  Working state of the task.
	 * @return The decision.
	 */

	struct review_decision *decide(const WorkingState *state) const;

	/**
	 * @brief Tells whether the task may complete.
	 *
	 * A reviewable task completes only once verified and accepted.
	 *
	 * @param state         Working state of the task.
	 * @param verification  Completion evaluation of the current generation.
	 * @return true when no review is due or the current one accepted verified work.
	 */

	bool completion_allowed(const WorkingState *state,
				const CompletionEvaluation *verification) const;
};

/**
 * @brief How many repair cycles a review may trigger.
 */

class ReviewRepairPolicy {
public:
	int64_t maximum_cycles;

	/**
	 * @brief Creates a repair policy.
	 *
	 * @param maximum_cycles  Repair cycles allowed; callers without a preference
	 *                        pass 1.
	 * @return The policy; NULL with a pending error on failure.
	 * @exception ValueError when maximum_cycles is negative.
	 */

	static ReviewRepairPolicy *create(int64_t maximum_cycles);

	/**
	 * @brief Tells whether a review result may start another repair cycle.
	 *
	 * @param completed_cycles  Repair cycles already run.
	 * @param result            Review result at hand.
	 * @return true when repairs are required and cycles remain.
	 */

	bool allows(int64_t completed_cycles, const ReviewResult *result) const;
};

/**
 * @brief Runs the reviewer role as an isolated read-only child task.
 */

class ReviewService {
public:
	AgentRuntime *runtime;
	AgentRoleSpec *role;
	reviewer_child_session_factory_fn child_session_factory;	/**< May be NULL. */
	void *child_session_factory_ctx;
	reviewer_model_override_resolver_fn model_override_resolver;	/**< May be NULL. */
	void *model_override_resolver_ctx;
	CancellationSource *active_cancellation;	/**< Internal: the running
								 *   child's own source. */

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

	static ReviewService *create(AgentRuntime *runtime,
					     AgentRoleSpec *role,
					     reviewer_child_session_factory_fn child_session_factory,
					     void *child_session_factory_ctx,
					     reviewer_model_override_resolver_fn model_override_resolver,
					     void *model_override_resolver_ctx);

	/**
	 * @brief Cancels only the review currently running, never the parent.
	 *
	 * May be called from another thread than the one reviewing.
	 *
	 * @param reason  Why; NULL means "Reviewer cancelled".
	 * @return true when a running review was cancelled by this call.
	 */

	bool cancel_active(const char *reason);

	/**
	 * @brief Reviews once per deduplication key and records the result on the parent.
	 *
	 * Both the request and the role cap the child, and the smaller wins. A review
	 * that fails outright still yields a result, with a blocked verdict.
	 *
	 * @param request            What to review.
	 * @param parent             Runtime context of the parent task.
	 * @param tools              ToolDefinition * items exposed to the child.
	 * @param tool_executor      Executes the child's tool calls.
	 * @param tool_executor_ctx  Passed to the executor.
	 * @param budget_manager     Budget of the child; may be NULL.
	 * @return The result, the stored one when a completed review of the key
	 *         exists; NULL with a pending error on failure.
	 * @exception ValueError when the role overrides the model and no resolver
	 *            was given.
	 */

	ReviewResult *review(const ReviewRequest *request,
				     AgentContext *parent, const Vec *tools,
				     reviewer_tool_executor_fn tool_executor,
				     void *tool_executor_ctx,
				     BudgetManager *budget_manager);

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

	static int ingest(AgentContext *parent, const ReviewResult *result);
};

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

ReviewRequest *reviewer_review_request_from_parent(
	AgentContext *parent, DiffEvidence *diff,
	const CompletionEvaluation *evaluation, const Strv *project_rules);

#endif
