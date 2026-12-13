/* SPDX-License-Identifier: Apache-2.0 */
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
 * @brief The wire value of an event type.
 *
 * @param type  Event type to name.
 * @return Its lower-case name, e.g. "plan_step_added".
 */

const char *state_event_type_str(enum state_event_type type);

/**
 * @brief Reads an event type from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the type on success.
 * @return False when text names no event type.
 */

bool state_event_type_parse(const char *text, enum state_event_type *out);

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
 * @brief The wire value of a plan step status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "active".
 */

const char *plan_step_status_str(enum plan_step_status status);

/**
 * @brief Reads a plan step status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no plan step status.
 */

bool plan_step_status_parse(const char *text, enum plan_step_status *out);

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

struct state_event {
	enum state_event_type event_type;
	const char *task_id;
	enum state_source source;
	sp_val *data;			/**< dict; an independent JSON-compatible copy */
	const char *event_id;
	const char *timestamp;		/**< UTC, ISO 8601 with milliseconds */
	int64_t monotonic_ns;
};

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

struct state_event *state_event_new(enum state_event_type event_type, const char *task_id,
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
 * @exception StateTransitionError as state_event_new().
 */

struct state_event *state_event_create(enum state_event_type event_type, const char *task_id,
				       enum state_source source, const sp_val *data);

/**
 * @brief The event as a dict, for the event log.
 *
 * @param self  Event.
 * @return {"event_id", "event_type", "task_id", "source", "timestamp",
 *         "monotonic_ns", "data"}; NULL with a pending error.
 * @exception SerializationError when the payload is not JSON-compatible.
 */

sp_val *state_event_to_val(const struct state_event *self);

/**
 * @brief Restores an event from its dict form.
 *
 * @param raw  What state_event_to_val() produced; unknown keys are ignored.
 * @return The event; NULL with a pending error.
 * @exception SerializationError when raw is not a dict, a field is missing or
 *            mistyped, or the event fails validation.
 */

struct state_event *state_event_from_val(const sp_val *raw);

/**
 * @brief One step of the plan and the evidence it was completed on.
 */

struct plan_step {
	const char *step_id;
	const char *description;
	enum plan_step_status status;
	struct sp_strv *evidence_action_ids;
	struct sp_strv *dependencies;		/**< ids of earlier steps */
	struct sp_strv *completion_criteria;
	bool requires_evidence;
};

/**
 * @brief A plan step with the defaults: pending, no evidence, no dependencies.
 *
 * @return The step; step_id and description are for the caller to fill.
 */

struct plan_step *plan_step_new(void);

/**
 * @brief What a step said before and after it was rewritten, and why.
 */

struct plan_revision {
	const char *step_id;
	const char *prior_description;
	const char *revised_description;
	const char *reason;
	const char *event_id;
	const char *timestamp;
};

/**
 * @brief An empty plan revision record.
 *
 * @return The record, for the caller to fill.
 */

struct plan_revision *plan_revision_new(void);

/**
 * @brief A grounded observation about the project.
 */

struct discovery {
	const char *summary;
	const char *file_path;		/**< NULL when not about a file */
	const char *symbol;		/**< NULL when not about a symbol */
	const char *action_id;		/**< NULL when no action produced it */
};

/**
 * @brief An empty discovery.
 *
 * @return The record, for the caller to fill.
 */

struct discovery *discovery_new(void);

/**
 * @brief A judgement taken during the task, by the harness or the model.
 */

struct working_state_decision {
	const char *summary;
	const char *rationale;		/**< NULL when none was given */
	const char *action_id;		/**< NULL when no action is tied to it */
};

/**
 * @brief An empty decision.
 *
 * @return The record, for the caller to fill.
 */

struct working_state_decision *working_state_decision_new(void);

/**
 * @brief One model turn, tool call or command the runtime observed.
 */

struct action_record {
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
};

/**
 * @brief An empty action record.
 *
 * @return The record, for the caller to fill.
 */

struct action_record *action_record_new(void);

/**
 * @brief A failed action or verification, and whether it was resolved since.
 */

struct failure_record {
	const char *failure_id;
	const char *action_id;		/**< NULL when no action is tied to it */
	const char *category;
	const char *summary;
	bool resolved;
	const char *event_id;
	const char *timestamp;
	const char *resolved_by_event_id;	/**< NULL while unresolved */
};

/**
 * @brief An empty, unresolved failure record.
 *
 * @return The record, for the caller to fill.
 */

struct failure_record *failure_record_new(void);

/**
 * @brief One verification, stamped with the mutation generation it covers.
 */

struct verification_record {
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
};

/**
 * @brief A verification record with the defaults: unknown category and coverage.
 *
 * @return The record, for the caller to fill.
 */

struct verification_record *verification_record_new(void);

/**
 * @brief One independent review of a mutation generation.
 */

struct review_record {
	const char *review_id;
	int64_t mutation_generation;
	const char *verdict;		/**< "accept", "repair_required" or "blocked" */
	int64_t blocking_count;
	const char *evidence_reference;	/**< NULL when none */
	const char *event_id;
	const char *timestamp;
};

/**
 * @brief An empty review record.
 *
 * @return The record, for the caller to fill.
 */

struct review_record *review_record_new(void);

/**
 * @brief The task's state: the applied event log and everything derived from it.
 *
 * Only working_state_apply() may change it.
 */

struct working_state {
	const char *task_id;
	const char *objective;
	struct sp_strv *user_constraints;
	struct sp_strv *acceptance_criteria;
	struct sp_map *plan_steps;		/**< step id -> struct plan_step * */
	struct sp_vec *plan_revisions;		/**< struct plan_revision * */
	struct sp_vec *discoveries;		/**< struct discovery * */
	struct sp_vec *decisions;		/**< struct working_state_decision * */
	struct sp_set *files_read;
	struct sp_set *modified_files;
	struct sp_set *created_files;
	struct sp_set *deleted_files;
	struct sp_vec *actions;			/**< struct action_record * */
	struct sp_map *failures;		/**< failure id -> struct failure_record * */
	struct sp_vec *verifications;		/**< struct verification_record * */
	struct sp_vec *reviews;			/**< struct review_record * */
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
	struct sp_set *mutation_action_ids;
	const char *checkpoint_id;		/**< NULL until one is recorded */
	const char *checkpoint_status;		/**< NULL until one is recorded */
	bool budget_reached;
	enum terminal_status terminal_status;
	const char *outcome_summary;		/**< NULL while running */
	bool started;
	struct sp_vec *events;			/**< struct state_event *, in applied order */
	struct sp_set *applied_event_ids;
};

/**
 * @brief An empty state for a task, before its TASK_STARTED event.
 *
 * @param task_id  Identifier of the task.
 * @return The state; NULL with a pending error.
 * @exception StateTransitionError when task_id is empty.
 */

struct working_state *working_state_new(const char *task_id);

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

struct working_state *working_state_start(const char *task_id, const char *objective,
					  const sp_val *max_model_rounds,
					  const sp_val *max_tool_actions);

/**
 * @brief The plan steps already completed, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_completed_steps(const struct working_state *self);

/**
 * @brief The plan steps not started yet, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_pending_steps(const struct working_state *self);

/**
 * @brief The plan steps that are blocked, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_blocked_steps(const struct working_state *self);

/**
 * @brief The one active plan step.
 *
 * @param self  State.
 * @return The step, or NULL when none is active.
 */

struct plan_step *working_state_current_step(const struct working_state *self);

/**
 * @brief The recorded failures nothing has resolved yet.
 *
 * @param self  State.
 * @return The failures (struct failure_record *), in recording order.
 */

struct sp_vec *working_state_unresolved_failures(const struct working_state *self);

/**
 * @brief What the latest verification of the current mutation generation said.
 *
 * Older generations describe code that has since changed, and a verification
 * whose coverage is "none" covers nothing: neither counts.
 *
 * @param self  State.
 * @return The outcome, NOT_RUN when no verification counts.
 */

enum verification_outcome working_state_verification_outcome(const struct working_state *self);

/**
 * @brief The latest review of the current mutation generation.
 *
 * @param self  State.
 * @return The review, or NULL when the current generation was not reviewed.
 */

struct review_record *working_state_current_review(const struct working_state *self);

/**
 * @brief Whether the current generation was accepted without blockers.
 *
 * @param self  State.
 * @return True when the current review's verdict is "accept" with no blocking finding.
 */

bool working_state_current_review_accepted(const struct working_state *self);

/**
 * @brief Every file the task read, changed or made a discovery about.
 *
 * @param self  State.
 * @return A fresh set of paths.
 */

struct sp_set *working_state_relevant_files(const struct working_state *self);

/**
 * @brief Applies one event, once.
 *
 * The event is reduced before it is logged, so a rejected event leaves the
 * state and the log untouched. A terminal task accepts only FAILURE_RESOLVED
 * and TASK_RESUMED.
 *
 * @param self   State.
 * @param event  Transition to apply.
 * @return 0; -1 with a pending error.
 * @exception DuplicateEventError when the event id was already applied.
 * @exception StateTransitionError when the event belongs to another task, its
 *            source may not assert it, its payload is invalid, or the
 *            transition is not allowed from the current state.
 */

int working_state_apply(struct working_state *self, struct state_event *event);

/**
 * @brief The persisted form: the schema version, the task id and the event log.
 *
 * @param self  State.
 * @return {"schema_version", "task_id", "events"}; NULL with a pending error.
 * @exception SerializationError when an event payload is not JSON-compatible.
 */

sp_val *working_state_to_val(const struct working_state *self);

/**
 * @brief The persisted form as one line of JSON with sorted keys.
 *
 * @param self  State.
 * @return The JSON text; NULL with a pending error.
 * @exception SerializationError as working_state_to_val().
 */

char *working_state_to_json(const struct working_state *self);

/**
 * @brief Rebuilds a state by replaying a persisted event log.
 *
 * Replay goes through working_state_apply(), so a stored log is held to the
 * same invariants as a live one.
 *
 * @param raw  What working_state_to_val() produced; unknown keys are ignored.
 * @return The state; NULL with a pending error.
 * @exception SerializationError when raw is malformed, its schema version is
 *            not supported, or an event cannot be restored or applied.
 */

struct working_state *working_state_from_val(const sp_val *raw);

/**
 * @brief Rebuilds a state from its JSON text.
 *
 * @param value  What working_state_to_json() produced.
 * @return The state; NULL with a pending error.
 * @exception SerializationError when value is not valid JSON, or as
 *            working_state_from_val().
 */

struct working_state *working_state_from_json(const char *value);

/**
 * @brief Builds a state by applying events in order.
 *
 * @param task_id  Identifier of the task.
 * @param events   Events to apply (struct state_event *); may be NULL.
 * @return The state; NULL with a pending error.
 * @exception DuplicateEventError as working_state_apply().
 * @exception StateTransitionError as working_state_apply() and working_state_new().
 */

struct working_state *working_state_replay_state(const char *task_id,
						 const struct sp_vec *events);

#endif
