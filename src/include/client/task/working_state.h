/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Provider-neutral, event-reduced truth for one agent task.
 *
 * The model does not own this state. Grounded facts enter through explicit
 * events emitted by the harness or the tool runtime, and each event is applied
 * once: a duplicate event id is rejected instead of double-counting work.
 *
 * Serialization stores the ordered event log as schema version 1 and rebuilds
 * every derived field by replay. Unknown envelope and event fields are
 * ignored; unknown schema versions and event kinds are rejected because their
 * meaning cannot be reconstructed safely.
 */

#ifndef TASK_WORKING_STATE_H
#define TASK_WORKING_STATE_H

#include <common/sp.h>

class ActionRecord;
class Discovery;
class FailureRecord;
class PlanRevision;
class PlanStep;
class ReviewRecord;
class StateEvent;
class VerificationRecord;
class WorkingState;
class WorkingStateDecision;

/**
 * @brief Version of the serialized working state envelope.
 */

#define WORKING_STATE_SCHEMA_VERSION 1

SP_EXC_DECLARE(WorkingStateError);
SP_EXC_DECLARE(DuplicateEventError);
SP_EXC_DECLARE(StateTransitionError);
SP_EXC_DECLARE(SerializationError);

/**
 * @brief Who asserts an event. The model may propose; only the others observe.
 */

enum state_source {
	STATE_SOURCE_USER,
	STATE_SOURCE_HARNESS,
	STATE_SOURCE_TOOL_RUNTIME,
	STATE_SOURCE_RETRIEVAL,
	STATE_SOURCE_MODEL,
};

/**
 * @brief The wire value of a state source.
 *
 * @param source  Source to name.
 * @return Its lower-case name, e.g. "tool_runtime".
 */

const char *state_source_str(enum state_source source);

/**
 * @brief Reads a state source from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the source on success.
 * @return False when text names no source.
 */

bool state_source_parse(const char *text, enum state_source *out);

/**
 * @brief Every kind of transition the state can reduce.
 */

enum state_event_type {
	STATE_EVENT_TYPE_TASK_STARTED,
	STATE_EVENT_TYPE_OBJECTIVE_RECORDED,
	STATE_EVENT_TYPE_CONSTRAINT_RECORDED,
	STATE_EVENT_TYPE_ACCEPTANCE_CRITERION_RECORDED,
	STATE_EVENT_TYPE_PLAN_STEP_ADDED,
	STATE_EVENT_TYPE_PLAN_STEP_UPDATED,
	STATE_EVENT_TYPE_PLAN_STEP_REVISED,
	STATE_EVENT_TYPE_DISCOVERY_RECORDED,
	STATE_EVENT_TYPE_DECISION_RECORDED,
	STATE_EVENT_TYPE_FILE_READ,
	STATE_EVENT_TYPE_FILE_MODIFIED,
	STATE_EVENT_TYPE_FILE_CREATED,
	STATE_EVENT_TYPE_FILE_DELETED,
	STATE_EVENT_TYPE_ACTION_SUCCEEDED,
	STATE_EVENT_TYPE_ACTION_FAILED,
	STATE_EVENT_TYPE_ACTION_CANCELLED,
	STATE_EVENT_TYPE_FAILURE_RESOLVED,
	STATE_EVENT_TYPE_VERIFICATION_RECORDED,
	STATE_EVENT_TYPE_REVIEW_RECORDED,
	STATE_EVENT_TYPE_CHECKPOINT_RECORDED,
	STATE_EVENT_TYPE_CHECKPOINT_STATUS_UPDATED,
	STATE_EVENT_TYPE_ROUND_STARTED,
	STATE_EVENT_TYPE_RETRY_RECORDED,
	STATE_EVENT_TYPE_REPEATED_ACTION_RECORDED,
	STATE_EVENT_TYPE_VERIFICATION_REPROMPT_RECORDED,
	STATE_EVENT_TYPE_BUDGET_REACHED,
	STATE_EVENT_TYPE_TASK_COMPLETED,
	STATE_EVENT_TYPE_TASK_FAILED,
	STATE_EVENT_TYPE_TASK_INTERRUPTED,
	STATE_EVENT_TYPE_TASK_RESUMED,
	STATE_EVENT_TYPE_BUDGET_EXHAUSTED,
};

/**
 * @brief Where the task stands. Everything but RUNNING is terminal.
 */

enum terminal_status {
	TERMINAL_STATUS_RUNNING,
	TERMINAL_STATUS_COMPLETED,
	TERMINAL_STATUS_FAILED,
	TERMINAL_STATUS_INTERRUPTED,
	TERMINAL_STATUS_BUDGET_EXHAUSTED,
};

/**
 * @brief The wire value of a terminal status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "budget_exhausted".
 */

const char *terminal_status_str(enum terminal_status status);

/**
 * @brief Reads a terminal status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no terminal status.
 */

bool terminal_status_parse(const char *text, enum terminal_status *out);

/**
 * @brief Progress of one plan step. COMPLETED and SKIPPED cannot be reopened.
 */

enum plan_step_status {
	PLAN_STEP_STATUS_PENDING,
	PLAN_STEP_STATUS_ACTIVE,
	PLAN_STEP_STATUS_COMPLETED,
	PLAN_STEP_STATUS_BLOCKED,
	PLAN_STEP_STATUS_SKIPPED,
};

/**
 * @brief What kind of work an action was; each kind draws on its own budget.
 */

enum action_kind {
	ACTION_KIND_MODEL,
	ACTION_KIND_TOOL,
	ACTION_KIND_COMMAND,
};

/**
 * @brief The wire value of an action kind.
 *
 * @param kind  Kind to name.
 * @return "model", "tool" or "command".
 */

const char *action_kind_str(enum action_kind kind);

/**
 * @brief Reads an action kind from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the kind on success.
 * @return False when text names no action kind.
 */

bool action_kind_parse(const char *text, enum action_kind *out);

/**
 * @brief How a recorded action ended.
 */

enum action_status {
	ACTION_STATUS_SUCCEEDED,
	ACTION_STATUS_FAILED,
	ACTION_STATUS_CANCELLED,
};

/**
 * @brief The wire value of an action status.
 *
 * @param status  Status to name.
 * @return "succeeded", "failed" or "cancelled".
 */

const char *action_status_str(enum action_status status);

/**
 * @brief Reads an action status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no action status.
 */

bool action_status_parse(const char *text, enum action_status *out);

/**
 * @brief What a verification said, or that it did not run.
 */

enum verification_outcome {
	VERIFICATION_OUTCOME_NOT_RUN,
	VERIFICATION_OUTCOME_PASSED,
	VERIFICATION_OUTCOME_FAILED,
};

/**
 * @brief The wire value of a verification outcome.
 *
 * @param outcome  Outcome to name.
 * @return "not_run", "passed" or "failed".
 */

const char *verification_outcome_str(enum verification_outcome outcome);

/**
 * @brief Reads a verification outcome from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the outcome on success.
 * @return False when text names no verification outcome.
 */

bool verification_outcome_parse(const char *text, enum verification_outcome *out);

/**
 * @brief One immutable transition: who asserted what about which task, and when.
 */

class StateEvent {
public:
	enum state_event_type event_type;
	const char *task_id;
	enum state_source source;
	sp_val *data;			/**< dict; an independent JSON-compatible copy */
	const char *event_id;
	const char *timestamp;		/**< UTC, ISO 8601 with milliseconds */
	int64_t monotonic_ns;

	/**
	 * @brief The wire value of an event type.
	 *
	 * @param type  Event type to name.
	 * @return Its lower-case name, e.g. "plan_step_added".
	 */

	static const char *type_str(enum state_event_type type);

	/**
	 * @brief Reads an event type from its wire value.
	 *
	 * @param text  Wire value; may be NULL.
	 * @param out   Receives the type on success.
	 * @return False when text names no event type.
	 */

	static bool type_parse(const char *text, enum state_event_type *out);

	/**
	 * @brief Builds an event and validates it.
	 *
	 * The payload is copied through a JSON round trip, so the event never shares
	 * mutable data with its caller; NaN and infinities are refused.
	 *
	 * @param event_type    Kind of transition.
	 * @param task_id       Task the event belongs to.
	 * @param source        Who asserts it.
	 * @param data          Payload dict; NULL for an empty one.
	 * @param event_id      Identifier; NULL generates an opaque "stateevt_" one.
	 * @param timestamp     Wall-clock time; NULL takes the current UTC time.
	 * @param monotonic_ns  Monotonic clock reading as an int value; NULL reads the clock.
	 * @return The event; NULL with a pending error.
	 * @exception StateTransitionError when task_id or event_id is empty, data is
	 *            not a dict, or data is not JSON-compatible.
	 */

	static StateEvent *create_(enum state_event_type event_type, const char *task_id,
					   enum state_source source, const sp_val *data,
					   const char *event_id, const char *timestamp,
					   const sp_val *monotonic_ns);

	/**
	 * @brief Builds a fresh event with a generated id and the current time.
	 *
	 * @param event_type  Kind of transition.
	 * @param task_id     Task the event belongs to.
	 * @param source      Who asserts it.
	 * @param data        Payload dict, one key per fact; NULL for an empty one.
	 * @return The event; NULL with a pending error.
	 * @exception StateTransitionError as StateEvent::create_().
	 */

	static StateEvent *create(enum state_event_type event_type, const char *task_id,
					  enum state_source source, const sp_val *data);

	/**
	 * @brief The event as a dict, for the event log.
	 *
	 * @return {"event_id", "event_type", "task_id", "source", "timestamp",
	 *         "monotonic_ns", "data"}; NULL with a pending error.
	 * @exception SerializationError when the payload is not JSON-compatible.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Restores an event from its dict form.
	 *
	 * @param raw  What StateEvent::to_val() produced; unknown keys are ignored.
	 * @return The event; NULL with a pending error.
	 * @exception SerializationError when raw is not a dict, a field is missing or
	 *            mistyped, or the event fails validation.
	 */

	static StateEvent *from_val(const sp_val *raw);
};

/**
 * @brief One step of the plan and the evidence it was completed on.
 */

class PlanStep {
public:
	const char *step_id;
	const char *description;
	enum plan_step_status status;
	Strv *evidence_action_ids;
	Strv *dependencies;		/**< ids of earlier steps */
	Strv *completion_criteria;
	bool requires_evidence;

	/**
	 * @brief The wire value of a plan step status.
	 *
	 * @param status  Status to name.
	 * @return Its lower-case name, e.g. "active".
	 */

	static const char *status_str(enum plan_step_status status);

	/**
	 * @brief Reads a plan step status from its wire value.
	 *
	 * @param text  Wire value; may be NULL.
	 * @param out   Receives the status on success.
	 * @return False when text names no plan step status.
	 */

	static bool status_parse(const char *text, enum plan_step_status *out);

	/**
	 * @brief A plan step with the defaults: pending, no evidence, no dependencies.
	 *
	 * @return The step; step_id and description are for the caller to fill.
	 */

	static PlanStep *create();
};

/**
 * @brief What a step said before and after it was rewritten, and why.
 */

class PlanRevision {
public:
	const char *step_id;
	const char *prior_description;
	const char *revised_description;
	const char *reason;
	const char *event_id;
	const char *timestamp;

	/**
	 * @brief An empty plan revision record.
	 *
	 * @return The record, for the caller to fill.
	 */

	static PlanRevision *create();
};

/**
 * @brief A grounded observation about the project.
 */

class Discovery {
public:
	const char *summary;
	const char *file_path;		/**< NULL when not about a file */
	const char *symbol;		/**< NULL when not about a symbol */
	const char *action_id;		/**< NULL when no action produced it */

	/**
	 * @brief An empty discovery.
	 *
	 * @return The record, for the caller to fill.
	 */

	static Discovery *create();
};

/**
 * @brief A judgement taken during the task, by the harness or the model.
 */

class WorkingStateDecision {
public:
	const char *summary;
	const char *rationale;		/**< NULL when none was given */
	const char *action_id;		/**< NULL when no action is tied to it */

	/**
	 * @brief An empty decision.
	 *
	 * @return The record, for the caller to fill.
	 */

	static WorkingStateDecision *create();
};

/**
 * @brief One model turn, tool call or command the runtime observed.
 */

class ActionRecord {
public:
	const char *action_id;
	enum action_kind kind;
	const char *name;
	enum action_status status;
	const char *summary;		/**< NULL when none */
	sp_val *round_number;		/**< int, or NULL */
	sp_val *output_chars;		/**< int, or NULL */
	sp_val *exit_code;		/**< int, or NULL */
	const char *event_id;
	const char *timestamp;

	/**
	 * @brief An empty action record.
	 *
	 * @return The record, for the caller to fill.
	 */

	static ActionRecord *create();
};

/**
 * @brief A failed action or verification, and whether it was resolved since.
 */

class FailureRecord {
public:
	const char *failure_id;
	const char *action_id;		/**< NULL when no action is tied to it */
	const char *category;
	const char *summary;
	bool resolved;
	const char *event_id;
	const char *timestamp;
	const char *resolved_by_event_id;	/**< NULL while unresolved */

	/**
	 * @brief An empty, unresolved failure record.
	 *
	 * @return The record, for the caller to fill.
	 */

	static FailureRecord *create();
};

/**
 * @brief One verification, stamped with the mutation generation it covers.
 */

class VerificationRecord {
public:
	const char *verification_id;
	const char *kind;
	bool executed;
	enum verification_outcome outcome;
	const char *action_id;		/**< NULL when no action is tied to it */
	const char *summary;		/**< NULL when none */
	const char *event_id;
	const char *timestamp;
	const char *category;		/**< "unknown" by default */
	const char *coverage;		/**< "unknown" by default */
	int64_t mutation_generation;
	const char *result_reference;	/**< NULL when none */
	const char *command;		/**< NULL when none */
	bool project_bench;

	/**
	 * @brief A verification record with the defaults: unknown category and coverage.
	 *
	 * @return The record, for the caller to fill.
	 */

	static VerificationRecord *create();
};

/**
 * @brief One independent review of a mutation generation.
 */

class ReviewRecord {
public:
	const char *review_id;
	int64_t mutation_generation;
	const char *verdict;		/**< "accept", "repair_required" or "blocked" */
	int64_t blocking_count;
	const char *evidence_reference;	/**< NULL when none */
	const char *event_id;
	const char *timestamp;

	/**
	 * @brief An empty review record.
	 *
	 * @return The record, for the caller to fill.
	 */

	static ReviewRecord *create();
};

/**
 * @brief The task's state: the applied event log and everything derived from it.
 *
 * Only WorkingState::apply() may change it.
 */

class WorkingState {
public:
	const char *task_id;
	const char *objective;
	Strv *user_constraints;
	Strv *acceptance_criteria;
	Map *plan_steps;		/**< step id -> PlanStep * */
	Vec *plan_revisions;		/**< PlanRevision * */
	Vec *discoveries;		/**< Discovery * */
	Vec *decisions;		/**< WorkingStateDecision * */
	Set *files_read;
	Set *modified_files;
	Set *created_files;
	Set *deleted_files;
	Vec *actions;			/**< ActionRecord * */
	Map *failures;		/**< failure id -> FailureRecord * */
	Vec *verifications;		/**< VerificationRecord * */
	Vec *reviews;			/**< ReviewRecord * */
	int64_t current_round;
	int64_t model_rounds;
	int64_t tool_actions;
	int64_t command_actions;
	int64_t tool_budget_used;
	sp_val *max_model_rounds;		/**< int, or NULL for no limit */
	sp_val *max_tool_actions;		/**< int, or NULL for no limit */
	int64_t retry_count;
	int64_t repeated_action_count;
	int64_t verification_reprompt_count;
	int64_t mutation_generation;		/**< counts mutating actions, not paths */
	Set *mutation_action_ids;
	const char *checkpoint_id;		/**< NULL until one is recorded */
	const char *checkpoint_status;		/**< NULL until one is recorded */
	bool budget_reached;
	enum terminal_status terminal_status;
	const char *outcome_summary;		/**< NULL while running */
	bool started;
	Vec *events;			/**< StateEvent *, in applied order */
	Set *applied_event_ids;

	/**
	 * @brief An empty state for a task, before its TASK_STARTED event.
	 *
	 * @param task_id  Identifier of the task.
	 * @return The state; NULL with a pending error.
	 * @exception StateTransitionError when task_id is empty.
	 */

	static WorkingState *create(const char *task_id);

	/**
	 * @brief A state with its TASK_STARTED event already applied.
	 *
	 * @param task_id           Identifier of the task.
	 * @param objective         What the user asked for.
	 * @param max_model_rounds  Positive int value, or NULL for no limit.
	 * @param max_tool_actions  Positive int value, or NULL for no limit.
	 * @return The state; NULL with a pending error.
	 * @exception StateTransitionError when task_id or objective is empty, or a
	 *            limit is not a positive int.
	 */

	static WorkingState *start(const char *task_id, const char *objective,
					   const sp_val *max_model_rounds,
					   const sp_val *max_tool_actions);

	/**
	 * @brief The plan steps already completed, in plan order.
	 *
	 * @return The steps (PlanStep *).
	 */

	Vec *completed_steps() const;

	/**
	 * @brief The plan steps not started yet, in plan order.
	 *
	 * @return The steps (PlanStep *).
	 */

	Vec *pending_steps() const;

	/**
	 * @brief The plan steps that are blocked, in plan order.
	 *
	 * @return The steps (PlanStep *).
	 */

	Vec *blocked_steps() const;

	/**
	 * @brief The one active plan step.
	 *
	 * @return The step, or NULL when none is active.
	 */

	PlanStep *current_step() const;

	/**
	 * @brief The recorded failures nothing has resolved yet.
	 *
	 * @return The failures (FailureRecord *), in recording order.
	 */

	Vec *unresolved_failures() const;

	/**
	 * @brief What the latest verification of the current mutation generation said.
	 *
	 * Older generations describe code that has since changed, and a verification
	 * whose coverage is "none" covers nothing: neither counts.
	 *
	 * @return The outcome, NOT_RUN when no verification counts.
	 */

	enum verification_outcome verification_outcome() const;

	/**
	 * @brief The latest review of the current mutation generation.
	 *
	 * @return The review, or NULL when the current generation was not reviewed.
	 */

	ReviewRecord *current_review() const;

	/**
	 * @brief Whether the current generation was accepted without blockers.
	 *
	 * @return True when the current review's verdict is "accept" with no blocking finding.
	 */

	bool current_review_accepted() const;

	/**
	 * @brief Every file the task read, changed or made a discovery about.
	 *
	 * @return A fresh set of paths.
	 */

	Set *relevant_files() const;

	/**
	 * @brief Applies one event, once.
	 *
	 * The event is reduced before it is logged, so a rejected event leaves the
	 * state and the log untouched. A terminal task accepts only FAILURE_RESOLVED
	 * and TASK_RESUMED.
	 *
	 * @param event  Transition to apply.
	 * @return 0; -1 with a pending error.
	 * @exception DuplicateEventError when the event id was already applied.
	 * @exception StateTransitionError when the event belongs to another task, its
	 *            source may not assert it, its payload is invalid, or the
	 *            transition is not allowed from the current state.
	 */

	int apply(StateEvent *event);

	/**
	 * @brief The persisted form: the schema version, the task id and the event log.
	 *
	 * @return {"schema_version", "task_id", "events"}; NULL with a pending error.
	 * @exception SerializationError when an event payload is not JSON-compatible.
	 */

	sp_val *to_val() const;

	/**
	 * @brief The persisted form as one line of JSON with sorted keys.
	 *
	 * @return The JSON text; NULL with a pending error.
	 * @exception SerializationError as WorkingState::to_val().
	 */

	char *to_json() const;

	/**
	 * @brief Rebuilds a state by replaying a persisted event log.
	 *
	 * Replay goes through WorkingState::apply(), so a stored log is held to the
	 * same invariants as a live one.
	 *
	 * @param raw  What WorkingState::to_val() produced; unknown keys are ignored.
	 * @return The state; NULL with a pending error.
	 * @exception SerializationError when raw is malformed, its schema version is
	 *            not supported, or an event cannot be restored or applied.
	 */

	static WorkingState *from_val(const sp_val *raw);

	/**
	 * @brief Rebuilds a state from its JSON text.
	 *
	 * @param value  What WorkingState::to_json() produced.
	 * @return The state; NULL with a pending error.
	 * @exception SerializationError when value is not valid JSON, or as
	 *            WorkingState::from_val().
	 */

	static WorkingState *from_json(const char *value);

	/**
	 * @brief Builds a state by applying events in order.
	 *
	 * @param task_id  Identifier of the task.
	 * @param events   Events to apply (StateEvent *); may be NULL.
	 * @return The state; NULL with a pending error.
	 * @exception DuplicateEventError as WorkingState::apply().
	 * @exception StateTransitionError as WorkingState::apply() and WorkingState::create().
	 */

	static WorkingState *replay_state(const char *task_id, const Vec *events);
};

#endif
