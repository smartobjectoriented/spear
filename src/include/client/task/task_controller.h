/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * UI-free orchestration for one agent task.
 *
 * The controller coordinates existing policies and runtimes. It does not build
 * providers, read terminal input, render output or execute tools directly.
 * Application-specific compatibility and persistence projections are injected
 * as narrow callbacks.
 */

#ifndef TASK_TASK_CONTROLLER_H
#define TASK_TASK_CONTROLLER_H

#include <common/sp.h>
#include <client/agent/integration/agent_roles.h>

class AgentContext;
class AgentResult;
class AgentRuntime;
class CompletionEvaluation;
class DiffEvidence;
class ExplorationPolicy;
class ExplorationReport;
class PlanningPolicy;
class ReviewPolicy;
class ReviewRepairPolicy;
class ReviewResult;
class SessionHandle;
class StandardStore;
class TaskController;
class TaskRequest;
class TaskResult;
class ToolExposurePolicy;
class ToolRegistry;
class ToolResultEnvelope;
class TrainingStore;
class WorkingState;

/**
 * @brief Runs one tool call for a task; the same shape as the agent context's executor.
 *
 * @param ctx           The executor's own state.
 * @param context       Task the call belongs to.
 * @param tool_call_id  Identifier of the call in the model's message.
 * @param name          Tool to run.
 * @param arguments     The call's arguments, a dict.
 * @param cache         The turn's execution cache, a dict the executor may fill.
 * @return The result envelope; NULL with a pending error.
 */

typedef ToolResultEnvelope *(*task_controller_tool_executor_fn)(
	void *ctx, AgentContext *context, const char *tool_call_id, const char *name,
	const sp_val *arguments, sp_val *cache);

/**
 * @brief Opens the session a child agent records into.
 *
 * @param ctx     The factory's own state.
 * @param role    Role of the child agent.
 * @param parent  Context of the delegating task.
 * @param state   The child's fresh working state.
 * @return The child's session handle; NULL with a pending error.
 */

typedef SessionHandle *(*task_controller_child_session_factory_fn)(
	void *ctx, enum agent_role role, AgentContext *parent,
	WorkingState *state);

/**
 * @brief Runs the project's acceptance bench.
 *
 * @param ctx      The runner's own state.
 * @param context  Task whose tree is judged.
 * @return A bool value, or NULL when there was nothing to run; test sp_err().
 */

typedef sp_val *(*task_controller_verification_runner_fn)(void *ctx,
							  AgentContext *context);

/**
 * @brief Is told each bench verdict.
 *
 * @param ctx      The observer's own state.
 * @param context  Task that was judged.
 * @param result   The agent result the verdict applies to.
 * @param verdict  Whether the bench passed.
 * @param source   Which pass ran it: "bench", "bench_retry" or "review_repair".
 */

typedef void (*task_controller_bench_observer_fn)(void *ctx, AgentContext *context,
						  AgentResult *result, bool verdict,
						  const char *source);

/**
 * @brief Captures the task's current diff for the reviewer.
 *
 * @param ctx      The provider's own state.
 * @param context  Task whose changes are captured.
 * @return The diff evidence; NULL with a pending error.
 */

typedef DiffEvidence *(*task_controller_diff_provider_fn)(void *ctx,
								  AgentContext *context);

/**
 * @brief Applies an application-specific mutation when the agent modified nothing.
 *
 * @param ctx      The callback's own state.
 * @param context  Task being run.
 * @param result   The agent's result.
 * @return The result to carry on with; NULL with a pending error.
 */

typedef AgentResult *(*task_controller_compatibility_mutation_fn)(
	void *ctx, AgentContext *context, AgentResult *result);

/**
 * @brief How a task ended, as the application sees it.
 */

enum task_status {
	TASK_STATUS_COMPLETED,
	TASK_STATUS_FAILED,
	TASK_STATUS_INTERRUPTED,
	TASK_STATUS_BLOCKED,
	TASK_STATUS_BUDGET_EXHAUSTED,
};

/**
 * @brief The wire value of a task status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "budget_exhausted".
 */

const char *task_status_str(enum task_status status);

/**
 * @brief One task to run: the objective, its context and the policy switches.
 *
 * The switches are explicit per-request choices used by benchmark and ablation
 * callers, not global feature flags.
 */

class TaskRequest {
public:
	const char *objective;
	AgentContext *context;
	Strv *project_scope;
	Strv *project_rules;
	bool web_enabled;
	bool memory_write_enabled;
	bool enable_explorer;		/**< child agents are opt-in */
	bool enable_reviewer;
	bool enable_planning;
	bool enable_compaction;
	bool selected_memory;
	bool role_aware_tools;
	bool coding_core;		/**< run an unbound turn on the coding loop */
	bool retrieval_available;	/**< a corpus index is attached */
	bool gitlab_merge_enabled;	/**< the operator configured a GitLab project */
	bool gitlab_api_enabled;	/**< the operator configured a GitLab token */
	bool github_merge_enabled;	/**< the operator configured a GitHub repository */
	bool browser_enabled;		/**< the session may reach the controller's browser */
	bool editor_enabled;		/**< the operator's program is an editor */
	bool enable_review_repair;
	sp_val *standard_binding;	/**< dict, or NULL when the task binds none */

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

	static TaskRequest *create(const char *objective, AgentContext *context,
					   const Strv *project_scope,
					   const struct task_request_opts *opts);
};

/**
 * @brief The optional fields of a task request.
 *
 * Start from TASK_REQUEST_OPTS_INIT: several switches default to true.
 */

struct task_request_opts {
	const Strv *project_rules;	/**< NULL for none */
	bool web_enabled;
	bool memory_write_enabled;
	bool enable_explorer;
	bool enable_reviewer;
	bool enable_planning;
	bool enable_compaction;
	bool selected_memory;
	bool role_aware_tools;
	bool coding_core;
	bool retrieval_available;
	bool gitlab_merge_enabled;
	bool gitlab_api_enabled;
	bool github_merge_enabled;
	bool browser_enabled;
	bool editor_enabled;
	bool enable_review_repair;
	sp_val *standard_binding;	/**< dict, or NULL */
};

/**
 * @brief Initializer giving every optional field of a task request its default.
 */

#define TASK_REQUEST_OPTS_INIT                                            \
	{                                                                 \
		.web_enabled = true, .memory_write_enabled = true,        \
		.enable_planning = true, .enable_compaction = true,       \
		.selected_memory = true, .role_aware_tools = true,        \
		.retrieval_available = true,                              \
	}

/**
 * @brief Everything a finished task hands back to the application.
 */

class TaskResult {
public:
	const char *task_id;
	const char *session_id;			/**< NULL without a session */
	enum task_status status;
	const char *final_response;
	WorkingState *working_state;
	AgentResult *agent_result;
	CompletionEvaluation *verification;
	ReviewResult *review;		/**< NULL when no review ran */
	ExplorationReport *exploration;	/**< NULL when no exploration ran */
	const char *checkpoint_status;		/**< NULL without a checkpoint */
	sp_val *budget;				/**< dict; empty without a budget manager */
	const char *terminal_reason;
	Strv *warnings;

	/**
	 * @brief An empty task result with no warnings.
	 *
	 * @return The result, for the caller to fill.
	 */

	static TaskResult *create();
};

/**
 * @brief The optional collaborators of a task controller. Zero means the default.
 */

struct task_controller_opts {
	task_controller_child_session_factory_fn child_session_factory;
	void *child_session_factory_ctx;
	task_controller_verification_runner_fn verification_runner;
	void *verification_runner_ctx;
	task_controller_bench_observer_fn bench_observer;
	void *bench_observer_ctx;
	task_controller_diff_provider_fn diff_provider;
	void *diff_provider_ctx;
	task_controller_compatibility_mutation_fn compatibility_mutation;
	void *compatibility_mutation_ctx;
	PlanningPolicy *planning_policy;		/**< NULL for a default policy */
	ExplorationPolicy *exploration_policy;		/**< NULL for a default policy */
	ReviewPolicy *review_policy;			/**< NULL for a default policy */
	ToolExposurePolicy *tool_exposure_policy;	/**< NULL for a default policy */
	ReviewRepairPolicy *review_repair_policy;
	TrainingStore *training_store;
	StandardStore *standard_store;
};

/**
 * @brief Synchronous bounded orchestration for the main, explorer and reviewer agents.
 */

class TaskController {
public:
	AgentRuntime *runtime;
	ToolRegistry *registry;
	task_controller_tool_executor_fn tool_executor;
	void *tool_executor_ctx;
	task_controller_child_session_factory_fn child_session_factory;
	void *child_session_factory_ctx;
	task_controller_verification_runner_fn verification_runner;
	void *verification_runner_ctx;
	task_controller_bench_observer_fn bench_observer;
	void *bench_observer_ctx;
	task_controller_diff_provider_fn diff_provider;
	void *diff_provider_ctx;
	task_controller_compatibility_mutation_fn compatibility_mutation;
	void *compatibility_mutation_ctx;
	PlanningPolicy *planning_policy;
	ExplorationPolicy *exploration_policy;
	ReviewPolicy *review_policy;
	ToolExposurePolicy *tool_exposure_policy;
	ReviewRepairPolicy *review_repair_policy;	/**< NULL: decided per request */
	TrainingStore *training_store;			/**< NULL: no training capture */
	StandardStore *standard_store;			/**< NULL: bindings not rechecked */
	Map *_provision_universe;	/**< cache the mixed orchestrator keeps here */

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

	static TaskController *create(AgentRuntime *runtime,
					      ToolRegistry *registry,
					      task_controller_tool_executor_fn tool_executor,
					      void *tool_executor_ctx,
					      const struct task_controller_opts *opts);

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

	TaskResult *run(TaskRequest *request);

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

	static TaskResult *result(TaskRequest *request, enum task_status status,
					  AgentResult *result,
					  CompletionEvaluation *verification,
					  ReviewResult *review,
					  ExplorationReport *exploration,
					  const Strv *warnings);
};

#endif
