/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The task an agent runs: its context, its result, and what the runtime is
 * given.
 *
 * struct agent_context carries everything task-scoped -- working state,
 * conversation, budgets, trace, session -- so that the runtime itself holds
 * no task state. The tool executor and the observer are injected through the
 * interfaces declared here.
 */

#ifndef AGENT_INTEGRATION_AGENT_CONTEXT_H
#define AGENT_INTEGRATION_AGENT_CONTEXT_H

#include <common/sp.h>

#include <client/runtime/failure_policy.h>
#include <client/task/working_state.h>

struct agent_context;
struct budget_manager;
struct cancellation_token;
struct checkpoint;
struct checkpoint_manager;
struct compaction_artifact;
struct compaction_policy;
struct context_engine;
struct contract_evaluation;
struct contract_integration;
struct contract_runner;
struct episode_collector;
struct episode_store;
struct experiment_spec;
struct finalization;
struct gateway;
struct host;
struct mixed_record;
struct model_backend;
struct progress_monitor;
struct project_commands;
struct requirement_set;
struct retry_policy;
struct rollback_result;
struct session_handle;
struct session_snapshot;
struct standard_answer_policy;
struct state_event;
struct task_scope;
struct tool_record;
struct tool_result_envelope;
struct trace_emitter;
struct training_recorder;
struct verdict;
struct verification_policy;
struct work_phase_ledger;
struct working_state;
struct workspace_context;
struct workspace_knowledge_door;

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

typedef struct tool_result_envelope *(*agent_context_tool_executor_fn)(
	void *ctx, struct agent_context *context, const char *tool_call_id, const char *name,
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

typedef void (*agent_context_core_record_fn)(void *ctx, struct tool_record *record);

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

typedef struct host *(*agent_context_coding_host_fn)(
	void *ctx, struct agent_context *context, sp_val *cache,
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

struct runtime_observer {
	void *self;

	/** Opens the activity named by label; NULL with a pending error on failure. */

	struct runtime_observer_activity *(*model_activity)(void *self, const char *label);

	void (*model_activity_end)(void *self, struct runtime_observer_activity *activity);

	/** Shows text the model wrote before its final answer. */

	void (*intermediate_text)(void *self, const char *text);

	/** Reports a harness event by kind, with its metadata dict. */

	void (*notice)(void *self, const char *kind, const sp_val *metadata);
};

/**
 * @brief An observer that shows nothing.
 *
 * Its activities carry no tick.
 *
 * @return A fresh observer.
 */

struct runtime_observer *null_runtime_observer_new(void);

/**
 * @brief Everything one task carries through the runtime.
 *
 * Obtained from agent_context_new(), which sets the defaults; the caller
 * fills the members up to context_limit, which have none, and whatever else
 * it needs, then calls agent_context_post_init(). A shallow duplicate is a
 * plain structure assignment.
 */

struct agent_context {
	struct working_state *working_state;
	struct model_backend *backend;
	struct context_engine *context_engine;
	struct trace_emitter *trace;
	const char *system_prompt;
	struct sp_vec *context_items;		/**< struct context_item * */
	struct sp_vec *conversation;		/**< struct conversation_message * */
	struct sp_vec *tools;			/**< struct tool_definition * */
	agent_context_tool_executor_fn tool_executor;
	void *tool_executor_ctx;
	int64_t max_model_rounds;
	int64_t max_tool_actions;
	int64_t context_limit;

	struct compaction_policy *compaction_policy;
	struct compaction_artifact *compaction_artifact;	/**< NULL until one exists. */

	/**
	 * Tool results the conversation holds but the last request did not
	 * carry: folded into a compaction summary or left out by the composer.
	 * The guards that say "you already have this" ask here.
	 */

	struct sp_set *dropped_tool_results;

	/** "coding" for the agent core, "legacy" for the standard-bound loop. */

	const char *execution_core;

	/** The agent core's host factory and the project context of its prompt. */

	agent_context_coding_host_fn coding_host;
	void *coding_host_ctx;
	const char *coding_context;
	const char *coding_retrieval;

	/** Optional local observational memory, injected by the live client only. */

	struct episode_store *trajectory_learning_store;
	struct episode_collector *trajectory_learning_collector;
	const char *trajectory_learning_note;
	struct experiment_spec *strategy_spec;

	struct verdict *core_verdict;		/**< The core path's verdict, once decided. */

	/** The core path's evidence, struct verdict_evidence * per call; NULL before it runs. */

	struct sp_vec *core_evidence;

	sp_val *core_source_epoch;		/**< Final source epoch, an int; NULL unjudged. */
	struct sp_strv *core_source_changed;	/**< Source files the turn changed, by any tool. */

	/**
	 * The verdicts of this turn's mutations whose effect was not verified
	 * ("partial", "unverified", "failed", "recovery_failed"), in call order.
	 * A turn carrying any of these is never a verified completion.
	 */

	struct sp_strv *failed_effects;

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

	struct workspace_context *workspace_context;
	struct sp_map *context_selections;	/**< phase -> struct context_selection * */
	sp_val *phase_contexts;			/**< phase -> what that phase renders to */

	struct finalization *finalization;	/**< The turn's tool window. */
	struct gateway *capability_gateway;	/**< Door to external capabilities, or NULL. */
	struct workspace_knowledge_door *knowledge_door;	/**< Read-only, or NULL. */

	const char *provider;			/**< Named after the backend when NULL. */
	const char *model;
	sp_val *output_reserve;			/**< An int; NULL asks the backend. */
	int64_t safety_margin;
	struct runtime_observer *observer;
	sp_val *task_trace_metadata;		/**< A dict. */
	bool trace_started;
	struct session_handle *session;		/**< NULL when the task is not persisted. */
	struct cancellation_token *cancellation;

	/**
	 * Whether the harness may ask the model what the operator meant when
	 * its own verb list does not recognise the request. Costs one model
	 * call, so it is opted into, never inherited.
	 */

	bool judge_intent;

	struct retry_policy *retry_policy;
	struct progress_monitor *progress_monitor;
	struct sp_set *result_references;
	struct sp_strv *session_tool_log;
	sp_val *session_trajectory;		/**< A list of dicts. */
	struct verification_policy *verification_policy;
	struct checkpoint_manager *checkpoint_manager;
	struct checkpoint *checkpoint;
	const char *role;
	sp_val *exploration_reports;		/**< A list of dicts. */
	sp_val *review_results;			/**< A list of dicts. */
	bool review_required;
	struct budget_manager *budget_manager;	/**< Derived from the two limits when NULL. */
	sp_val *delegation_results;		/**< A list of dicts. */
	sp_val *tool_exposure;			/**< A dict. */

	/** Optional training observer: derived evidence only, never resumed. */

	struct training_recorder *training_recorder;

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

	struct contract_integration *contract_integration;
	struct task_scope *task_scope;		/**< Optional operator focus, guidance only. */

	/** The contract's evaluation for this turn, computed at the coding judge. */

	struct contract_evaluation *contract_evaluation;

	/**
	 * How this tree builds and tests itself, where it lives, and the
	 * confined runner for those commands. A writing turn is not finished
	 * until they pass.
	 */

	struct project_commands *project_commands;
	const char *project_root;
	agent_context_project_verifier_fn project_verifier;
	void *project_verifier_ctx;

	struct sp_strv *clauses_read;		/**< Filled in on the way out. */
	struct sp_strv *prior_clauses;		/**< What the previous turn retrieved. */
	const char *prior_answer;		/**< The previous turn's bound answer. */
	struct sp_set *standard_source_ids_used;

	/** The per-turn deterministic policy of a standard-bound turn; never persisted. */

	struct standard_answer_policy *standard_policy;

	/** What the previous grounded turn established, when this turn pointed back at it. */

	struct requirement_set *carried_requirements;

	/** The investigate / plan / edit / test / review lifecycle; idle unless it applies. */

	struct work_phase_ledger *work_phase;

	/*
	 * Turn-scoped state other modules keep on the task. Each is owned by
	 * the module named and starts absent.
	 */

	struct mixed_record *mixed_record;	/**< normative/mixed/mixed_orchestration */
	int64_t last_compaction_round;		/**< agent_model_turn; -99 before the first. */
	bool compaction_failure_reported;	/**< agent_model_turn */
	struct contract_runner *contract_runner;	/**< task/task_contract_integration */
	sp_val *contract_evaluation_key;	/**< Same owner: [generation, source epoch]. */
	sp_val *contract_recorded_evaluation;	/**< Same owner: [key, evaluation]. */
	sp_val *project_verification;		/**< evidence/agent_verification: [key, runs]. */
	sp_val *project_verification_recorded;	/**< Same owner: a mutation generation. */
	sp_val *request_scope;			/**< cli/tool_routing: [objective, scope]. */
	sp_val *write_request;			/**< agent_notes: a bool once decided. */
};

/**
 * @brief A context holding the defaults and nothing else.
 *
 * Members without a default are NULL or 0 and must be set before
 * agent_context_post_init().
 *
 * @return A fresh context.
 */

struct agent_context *agent_context_new(void);

/**
 * @brief Validates a filled context and derives what the caller left out.
 *
 * Names the provider and the model after the backend when they are unset,
 * and builds the budget manager from the two limits when there is none.
 *
 * @param self  Context to finish.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a limit is below 1 or the role is not a simple identifier.
 */

int agent_context_post_init(struct agent_context *self);

/**
 * @brief What agent_context_from_session_snapshot() takes besides its required arguments.
 */

struct agent_context_from_session_snapshot_opts {
	sp_val *output_reserve;				/**< An int, or NULL. */
	struct runtime_observer *observer;		/**< NULL shows nothing. */
	struct compaction_policy *compaction_policy;	/**< NULL takes the default. */
	struct verification_policy *verification_policy;	/**< NULL takes the default. */
	struct checkpoint_manager *checkpoint_manager;	/**< NULL resumes unable to roll back. */
};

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
 * @param tools              Tools offered, struct tool_definition *.
 * @param tool_executor      Runs the tool calls.
 * @param tool_executor_ctx  State handed back to tool_executor.
 * @param context_limit      Window the runtime plans against.
 * @param opts               Optional parts; NULL for the defaults.
 * @return The context; NULL with a pending error on failure.
 * @exception ValueError when the snapshot and the handle name different sessions.
 */

struct agent_context *agent_context_from_session_snapshot(
	const struct session_snapshot *snapshot, struct session_handle *session,
	struct model_backend *backend, struct context_engine *context_engine,
	struct trace_emitter *trace, struct sp_vec *tools,
	agent_context_tool_executor_fn tool_executor, void *tool_executor_ctx,
	int64_t context_limit, const struct agent_context_from_session_snapshot_opts *opts);

/**
 * @brief The identifier of the task the context runs.
 *
 * @param self  Context to read.
 * @return The working state's task identifier.
 */

const char *agent_context_task_id(const struct agent_context *self);

/**
 * @brief The identifier of the session the task is persisted in.
 *
 * @param self  Context to read.
 * @return The identifier, or NULL without a session.
 */

const char *agent_context_session_id(const struct agent_context *self);

/**
 * @brief Applies one event to the working state, then traces and persists it.
 *
 * Applied first: the working state validates the transition, so a rejected
 * event is never traced or persisted as if it had happened.
 *
 * @param self        Context whose state changes.
 * @param event_type  Kind of event.
 * @param source      Who reports it; the harness unless stated otherwise.
 * @param data        The event's fields, a dict; NULL for none.
 * @return The applied event; NULL with a pending error when the state refused it.
 */

struct state_event *agent_context_apply_state_event(struct agent_context *self,
						    enum state_event_type event_type,
						    enum state_source source, sp_val *data);

/**
 * @brief Rolls the task's checkpoint back, through the task's own state.
 *
 * A rollback that did not fully succeed is recorded as a failed action, and
 * the outcome is persisted in the session.
 *
 * @param self  Context whose checkpoint is rolled back.
 * @return What the rollback did; NULL with a pending error on failure.
 * @exception RuntimeError when the task has no active checkpoint.
 */

struct rollback_result *agent_context_rollback_checkpoint(struct agent_context *self);

/**
 * @brief What one run of the runtime produced.
 */

struct agent_result {
	const char *task_id;
	enum terminal_status terminal_status;
	enum runtime_terminal_reason terminal_reason;
	const char *final_response;
	struct working_state *working_state;
	int64_t rounds_consumed;
	int64_t model_calls;
	int64_t tool_actions;
	enum verification_outcome verification_outcome;
	struct sp_vec *conversation;		/**< struct conversation_message * */
	struct sp_strv *transcript;
	struct sp_strv *tool_log;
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

	struct sp_strv *changed_paths;		/**< As established by the turn's evidence. */
};

/**
 * @brief A result holding the defaults and nothing else.
 *
 * @return A fresh result; the caller fills the members that have no default.
 */

struct agent_result *agent_result_new(void);

#endif
