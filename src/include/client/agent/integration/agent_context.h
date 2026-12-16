/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The task an agent runs: its context, its result, and what the runtime is
 * given.
 *
 * AgentContext carries everything task-scoped -- working state,
 * conversation, budgets, trace, session -- so that the runtime itself holds
 * no task state. The tool executor and the observer are injected through the
 * interfaces declared here.
 */

#ifndef AGENT_INTEGRATION_AGENT_CONTEXT_H
#define AGENT_INTEGRATION_AGENT_CONTEXT_H

#include <common/sp.h>

#include <client/runtime/failure_policy.h>
#include <client/task/working_state.h>

class AgentContext;
class AgentResult;
class BudgetManager;
class CancellationToken;
class Checkpoint;
class CheckpointManager;
class CompactionArtifact;
class CompactionPolicy;
class ContextEngine;
class ContractEvaluation;
class ContractIntegration;
class ContractRunner;
class EpisodeCollector;
class EpisodeStore;
class ExperimentSpec;
class Finalization;
class Gateway;
class Host;
class MixedRecord;
class ModelBackend;
class NullRuntimeObserver;
class ProgressMonitor;
class ProjectCommands;
class RequirementSet;
class RetryPolicy;
class RollbackResult;
class RuntimeObserver;
class SessionHandle;
class SessionSnapshot;
class StandardAnswerPolicy;
class StateEvent;
class TaskScope;
class ToolRecord;
class ToolResultEnvelope;
class TraceEmitter;
class TrainingRecorder;
class Verdict;
class VerificationPolicy;
class WorkPhaseLedger;
class WorkingState;
class WorkspaceContext;
class WorkspaceKnowledgeDoor;

/**
 * @brief Runs one tool call for a task and returns its envelope.
 *
 * @param ctx           The executor's own state.
 * @param context       Task the call belongs to.
 * @param tool_call_id  Identifier of the call in the model's message.
 * @param name          Tool to run.
 * @param arguments     The call's arguments, a dict.
 * @param cache         The turn's execution cache, a dict the executor may fill.
 * @return The result envelope; NULL with a pending error on failure.
 */

typedef ToolResultEnvelope *(*agent_context_tool_executor_fn)(
	void *ctx, AgentContext *context, const char *tool_call_id, const char *name,
	const sp_val *arguments, sp_val *cache);

/**
 * @brief Counts one streamed token of the model call in progress.
 *
 * @param ctx  The observer's own state.
 */

typedef void (*agent_context_tick_fn)(void *ctx);

/**
 * @brief Records one completed call of the agent core.
 *
 * Leaves a pending error when the recording failed.
 *
 * @param ctx     The recorder's own state.
 * @param record  The call as the core's host reports it.
 */

typedef void (*agent_context_core_record_fn)(void *ctx, ToolRecord *record);

/**
 * @brief Builds the agent core's host for one turn.
 *
 * @param ctx         The factory's own state.
 * @param context     Task the turn belongs to.
 * @param cache       The turn's execution cache, a dict.
 * @param record      Told about every completed call.
 * @param record_ctx  State handed back to record.
 * @return The host; NULL with a pending error on failure.
 */

typedef Host *(*agent_context_coding_host_fn)(
	void *ctx, AgentContext *context, sp_val *cache,
	agent_context_core_record_fn record, void *record_ctx);

/**
 * @brief Runs one of the project's own build or test commands, confined.
 *
 * @param ctx      The verifier's own state.
 * @param command  Command to run.
 * @param output   Receives what went wrong, or "".
 * @return "passed", "failed" or "not_run"; NULL with a pending error on failure.
 */

typedef const char *(*agent_context_project_verifier_fn)(void *ctx, const char *command,
							 const char **output);

/**
 * @brief Runs a project check bound to a normative provision, confined.
 *
 * @param ctx        The runner's own state.
 * @param command    Command to run.
 * @param exit_code  Receives the exit status as an int, or NULL when nothing exited.
 * @param output     Receives the command's output or the reason it did not run.
 * @return "PASSED", "FAILED", "NOT_RUN" or "ERROR"; NULL with a pending error on failure.
 */

typedef const char *(*agent_context_normative_check_fn)(void *ctx, const char *command,
							sp_val **exit_code, const char **output);

/**
 * @brief Why the runtime stopped running a task.
 */

enum runtime_terminal_reason {
	RUNTIME_TERMINAL_REASON_COMPLETED,
	RUNTIME_TERMINAL_REASON_REFUSAL,
	RUNTIME_TERMINAL_REASON_MODEL_FAILURE,
	RUNTIME_TERMINAL_REASON_INVALID_TURN,
	RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED,
	RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED,
	RUNTIME_TERMINAL_REASON_INTERRUPTED,
	RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE,
	RUNTIME_TERMINAL_REASON_STALLED,
	RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED,
};

/**
 * @brief The reason's wire value, e.g. "round_budget_exhausted".
 *
 * @param reason  Reason to name.
 * @return A static string.
 */

const char *runtime_terminal_reason_str(enum runtime_terminal_reason reason);

/**
 * @brief Reads a reason from its wire value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param reason  Receives the reason when the text names one.
 * @return false when the text names no reason, and then *reason is untouched.
 */

bool runtime_terminal_reason_parse(const char *value, enum runtime_terminal_reason *reason);

/**
 * @brief One activity the observer is showing, from its start to its end.
 */

struct runtime_observer_activity {
	agent_context_tick_fn tick;	/**< NULL when the observer counts no tokens. */
	void *tick_ctx;
	void *state;			/**< The observer's own, e.g. its spinner. */
};

/**
 * @brief What the runtime tells its caller while a task runs.
 *
 * Every model_activity() is closed by one model_activity_end(), on the error
 * path too.
 */

class RuntimeObserver : public Object {
public:
	/**
	 * @brief Opens the activity named by label.
	 *
	 * @param label  What the model is doing.
	 * @return The activity; NULL with a pending error on failure.
	 */

	virtual struct runtime_observer_activity *model_activity(const char *label) = 0;

	/**
	 * @brief Closes an activity model_activity() opened.
	 *
	 * @param activity  The activity.
	 */

	virtual void model_activity_end(struct runtime_observer_activity *activity) = 0;

	/**
	 * @brief Shows text the model wrote before its final answer.
	 *
	 * @param text  The text.
	 */

	virtual void intermediate_text(const char *text) = 0;

	/**
	 * @brief Reports a harness event.
	 *
	 * @param kind      The kind of event.
	 * @param metadata  Its metadata dict.
	 */

	virtual void notice(const char *kind, const sp_val *metadata) = 0;
};

/**
 * @brief An observer that shows nothing; its activities carry no tick.
 */

class NullRuntimeObserver : public RuntimeObserver {
public:

	/**
	 * @brief Opens an activity that shows nothing and counts no token.
	 *
	 * @param label  Unused.
	 * @return The activity, without a tick.
	 */

	struct runtime_observer_activity *model_activity(const char *label) override;

	/**
	 * @brief Closes an activity of the silent observer.
	 *
	 * @param activity  Unused.
	 */

	void model_activity_end(struct runtime_observer_activity *activity) override;

	/**
	 * @brief Drops text the model wrote before its final answer.
	 *
	 * @param text  Unused.
	 */

	void intermediate_text(const char *text) override;

	/**
	 * @brief Drops a harness event.
	 *
	 * @param kind      Unused.
	 * @param metadata  Unused.
	 */

	void notice(const char *kind, const sp_val *metadata) override;

	/**
	 * @brief An observer that shows nothing.
	 *
	 * Its activities carry no tick.
	 *
	 * @return A fresh observer.
	 */

	static RuntimeObserver *create(void);
};

/**
 * @brief Everything one task carries through the runtime.
 *
 * Obtained from AgentContext::create(), which sets the defaults; the caller
 * fills the members up to context_limit, which have none, and whatever else
 * it needs, then calls AgentContext::post_init(). A shallow duplicate is a
 * plain structure assignment.
 */

class AgentContext {
public:
	WorkingState *working_state;
	ModelBackend *backend;
	ContextEngine *context_engine;
	TraceEmitter *trace;
	const char *system_prompt;
	Vec *context_items;		/**< ContextItem * */
	Vec *conversation;		/**< ConversationMessage * */
	Vec *tools;			/**< ToolDefinition * */
	agent_context_tool_executor_fn tool_executor;
	void *tool_executor_ctx;
	int64_t max_model_rounds;
	int64_t max_tool_actions;
	int64_t context_limit;

	CompactionPolicy *compaction_policy;
	CompactionArtifact *compaction_artifact;	/**< NULL until one exists. */

	/**
	 * Tool results the conversation holds but the last request did not
	 * carry: folded into a compaction summary or left out by the composer.
	 * The guards that say "you already have this" ask here.
	 */

	Set *dropped_tool_results;

	/** "coding" for the agent core, "legacy" for the standard-bound loop. */

	const char *execution_core;

	/** The agent core's host factory and the project context of its prompt. */

	agent_context_coding_host_fn coding_host;
	void *coding_host_ctx;
	const char *coding_context;
	const char *coding_retrieval;

	/** Optional local observational memory, injected by the live client only. */

	EpisodeStore *trajectory_learning_store;
	EpisodeCollector *trajectory_learning_collector;
	const char *trajectory_learning_note;
	ExperimentSpec *strategy_spec;

	Verdict *core_verdict;		/**< The core path's verdict, once decided. */

	/** The core path's evidence, VerdictEvidence * per call; NULL before it runs. */

	Vec *core_evidence;

	sp_val *core_source_epoch;		/**< Final source epoch, an int; NULL unjudged. */
	Strv *core_source_changed;	/**< Source files the turn changed, by any tool. */

	/**
	 * The verdicts of this turn's mutations whose effect was not verified
	 * ("partial", "unverified", "failed", "recovery_failed"), in call order.
	 * A turn carrying any of these is never a verified completion.
	 */

	Strv *failed_effects;

	/**
	 * A MIXED turn's project-side normative configuration: the project
	 * spec holding `normative_checks` / `normative_applicability`, where it
	 * was declared, and the confined runner a bound check runs through.
	 */

	sp_val *normative_project;
	const char *normative_authority;
	agent_context_normative_check_fn normative_check_runner;
	void *normative_check_runner_ctx;

	/** Which context each pass of the turn was given. */

	WorkspaceContext *workspace_context;
	Map *context_selections;	/**< phase -> ContextSelection * */
	sp_val *phase_contexts;			/**< phase -> what that phase renders to */

	Finalization *finalization;	/**< The turn's tool window. */
	Gateway *capability_gateway;	/**< Door to external capabilities, or NULL. */
	WorkspaceKnowledgeDoor *knowledge_door;	/**< Read-only, or NULL. */

	const char *provider;			/**< Named after the backend when NULL. */
	const char *model;
	sp_val *output_reserve;			/**< An int; NULL asks the backend. */
	int64_t safety_margin;
	RuntimeObserver *observer;
	sp_val *task_trace_metadata;		/**< A dict. */
	bool trace_started;
	SessionHandle *session;		/**< NULL when the task is not persisted. */
	CancellationToken *cancellation;

	/**
	 * Whether the harness may ask the model what the operator meant when
	 * its own verb list does not recognise the request. Costs one model
	 * call, so it is opted into, never inherited.
	 */

	bool judge_intent;

	RetryPolicy *retry_policy;
	ProgressMonitor *progress_monitor;
	Set *result_references;
	Strv *session_tool_log;
	sp_val *session_trajectory;		/**< A list of dicts. */
	VerificationPolicy *verification_policy;
	CheckpointManager *checkpoint_manager;
	Checkpoint *checkpoint;
	const char *role;
	sp_val *exploration_reports;		/**< A list of dicts. */
	sp_val *review_results;			/**< A list of dicts. */
	bool review_required;
	BudgetManager *budget_manager;	/**< Derived from the two limits when NULL. */
	sp_val *delegation_results;		/**< A list of dicts. */
	sp_val *tool_exposure;			/**< A dict. */

	/** Optional training observer: derived evidence only, never resumed. */

	TrainingRecorder *training_recorder;

	/** Optional task-scoped normative identity, a dict; the runtime only persists it. */

	sp_val *standard_binding;

	/**
	 * The request forbade changing anything. Read by the command boundary:
	 * the write tools are not offered and commands run without workspace
	 * write. `advisory` says the request asked about a change rather than
	 * for one, and `read_only_reason` is what refusals quote.
	 */

	bool read_only;
	bool advisory;
	const char *read_only_reason;

	/** The trusted task contract and its check executor; NULL means no contract. */

	ContractIntegration *contract_integration;
	TaskScope *task_scope;		/**< Optional operator focus, guidance only. */

	/** The contract's evaluation for this turn, computed at the coding judge. */

	ContractEvaluation *contract_evaluation;

	/**
	 * How this tree builds and tests itself, where it lives, and the
	 * confined runner for those commands. A writing turn is not finished
	 * until they pass.
	 */

	ProjectCommands *project_commands;
	const char *project_root;
	agent_context_project_verifier_fn project_verifier;
	void *project_verifier_ctx;

	Strv *clauses_read;		/**< Filled in on the way out. */
	Strv *prior_clauses;		/**< What the previous turn retrieved. */
	const char *prior_answer;		/**< The previous turn's bound answer. */
	Set *standard_source_ids_used;

	/** The per-turn deterministic policy of a standard-bound turn; never persisted. */

	StandardAnswerPolicy *standard_policy;

	/** What the previous grounded turn established, when this turn pointed back at it. */

	RequirementSet *carried_requirements;

	/** The investigate / plan / edit / test / review lifecycle; idle unless it applies. */

	WorkPhaseLedger *work_phase;

	/*
	 * Turn-scoped state other modules keep on the task. Each is owned by
	 * the module named and starts absent.
	 */

	MixedRecord *mixed_record;	/**< normative/mixed/mixed_orchestration */
	int64_t last_compaction_round;		/**< agent_model_turn; -99 before the first. */
	bool compaction_failure_reported;	/**< agent_model_turn */
	ContractRunner *contract_runner;	/**< task/task_contract_integration */
	sp_val *contract_evaluation_key;	/**< Same owner: [generation, source epoch]. */
	sp_val *contract_recorded_evaluation;	/**< Same owner: [key, evaluation]. */
	sp_val *project_verification;		/**< evidence/agent_verification: [key, runs]. */
	sp_val *project_verification_recorded;	/**< Same owner: a mutation generation. */
	sp_val *request_scope;			/**< cli/tool_routing: [objective, scope]. */
	sp_val *write_request;			/**< agent_notes: a bool once decided. */

	/**
	 * @brief A context holding the defaults and nothing else.
	 *
	 * Members without a default are NULL or 0 and must be set before
	 * AgentContext::post_init().
	 *
	 * @return A fresh context.
	 */

	static AgentContext *create();

	/**
	 * @brief Validates a filled context and derives what the caller left out.
	 *
	 * Names the provider and the model after the backend when they are unset,
	 * and builds the budget manager from the two limits when there is none.
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception ValueError when a limit is below 1 or the role is not a simple identifier.
	 */

	int post_init();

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
	 * @param tools              Tools offered, ToolDefinition *.
	 * @param tool_executor      Runs the tool calls.
	 * @param tool_executor_ctx  State handed back to tool_executor.
	 * @param context_limit      Window the runtime plans against.
	 * @param opts               Optional parts; NULL for the defaults.
	 * @return The context; NULL with a pending error on failure.
	 * @exception ValueError when the snapshot and the handle name different sessions.
	 */

	static AgentContext *from_session_snapshot(const SessionSnapshot *snapshot,
							   SessionHandle *session,
							   ModelBackend *backend,
							   ContextEngine *context_engine,
							   TraceEmitter *trace,
							   Vec *tools,
							   agent_context_tool_executor_fn tool_executor,
							   void *tool_executor_ctx,
							   int64_t context_limit,
							   const struct agent_context_from_session_snapshot_opts *opts);

	/**
	 * @brief The identifier of the task the context runs.
	 *
	 * @return The working state's task identifier.
	 */

	const char *task_id() const;

	/**
	 * @brief The identifier of the session the task is persisted in.
	 *
	 * @return The identifier, or NULL without a session.
	 */

	const char *session_id() const;

	/**
	 * @brief Applies one event to the working state, then traces and persists it.
	 *
	 * Applied first: the working state validates the transition, so a rejected
	 * event is never traced or persisted as if it had happened.
	 *
	 * @param event_type  Kind of event.
	 * @param source      Who reports it; the harness unless stated otherwise.
	 * @param data        The event's fields, a dict; NULL for none.
	 * @return The applied event; NULL with a pending error when the state refused it.
	 */

	StateEvent *apply_state_event(enum state_event_type event_type,
					      enum state_source source, sp_val *data);

	/**
	 * @brief Rolls the task's checkpoint back, through the task's own state.
	 *
	 * A rollback that did not fully succeed is recorded as a failed action, and
	 * the outcome is persisted in the session.
	 *
	 * @return What the rollback did; NULL with a pending error on failure.
	 * @exception RuntimeError when the task has no active checkpoint.
	 */

	RollbackResult *rollback_checkpoint();
};

/**
 * @brief What AgentContext::from_session_snapshot() takes besides its required arguments.
 */

struct agent_context_from_session_snapshot_opts {
	sp_val *output_reserve;				/**< An int, or NULL. */
	RuntimeObserver *observer;		/**< NULL shows nothing. */
	CompactionPolicy *compaction_policy;	/**< NULL takes the default. */
	VerificationPolicy *verification_policy;	/**< NULL takes the default. */
	CheckpointManager *checkpoint_manager;	/**< NULL resumes unable to roll back. */
};

/**
 * @brief What one run of the runtime produced.
 */

class AgentResult {
public:
	const char *task_id;
	enum terminal_status terminal_status;
	enum runtime_terminal_reason terminal_reason;
	const char *final_response;
	WorkingState *working_state;
	int64_t rounds_consumed;
	int64_t model_calls;
	int64_t tool_actions;
	enum verification_outcome verification_outcome;
	Vec *conversation;		/**< ConversationMessage * */
	Strv *transcript;
	Strv *tool_log;
	sp_val *trajectory;			/**< A list of dicts. */
	bool did_modify;
	bool budget_exhausted;
	const char *verification_action_id;	/**< NULL when nothing verified. */
	const char *error_category;		/**< NULL without an error. */
	const char *error_summary;		/**< NULL without an error. */
	bool has_failure_kind;			/**< false leaves failure_kind unset. */
	enum failure_kind failure_kind;
	sp_val *execution_cache;		/**< A dict. */
	bool completion_deferred;

	/**
	 * Whether the project's own build and tests passed after this turn
	 * wrote, a bool. NULL when nothing judged it: the turn changed nothing,
	 * or the tree declares no build.
	 */

	sp_val *project_build_ok;

	Strv *changed_paths;		/**< As established by the turn's evidence. */

	/**
	 * @brief A result holding the defaults and nothing else.
	 *
	 * @return A fresh result; the caller fills the members that have no default.
	 */

	static AgentResult *create();
};

#endif
