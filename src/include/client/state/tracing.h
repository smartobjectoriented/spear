/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Lightweight, provider-neutral runtime tracing for the harness.
 *
 * Tracing is observational: recorders are append-only, receive no raw
 * prompts by default, and every serialization or I/O failure is kept away
 * from the agent loop. The event vocabulary is broader than the emission
 * sites so later components can add events without changing the format.
 */

#ifndef STATE_TRACING_H
#define STATE_TRACING_H

#include <pthread.h>

#include <common/sp.h>

/**
 * @brief What a trace event reports; the string form is the JSONL value.
 */

enum event_type {
	EVENT_TYPE_TASK_STARTED,
	EVENT_TYPE_TASK_FINISHED,
	EVENT_TYPE_TASK_INTERRUPTED,
	EVENT_TYPE_MODEL_CALL_STARTED,
	EVENT_TYPE_MODEL_CALL_FINISHED,
	EVENT_TYPE_MODEL_CALL_FAILED,
	EVENT_TYPE_CONTEXT_COMPOSED,
	EVENT_TYPE_COMPACTION_STARTED,
	EVENT_TYPE_COMPACTION_FINISHED,
	EVENT_TYPE_COMPACTION_FAILED,
	EVENT_TYPE_TOOL_CALL_STARTED,
	EVENT_TYPE_TOOL_CALL_FINISHED,
	EVENT_TYPE_TOOL_CALL_FAILED,
	EVENT_TYPE_FILE_READ,
	EVENT_TYPE_FILE_MODIFIED,
	EVENT_TYPE_VERIFICATION_STARTED,
	EVENT_TYPE_VERIFICATION_FINISHED,
	EVENT_TYPE_VERIFICATION_CLASSIFIED,
	EVENT_TYPE_VERIFICATION_INVALIDATED,
	EVENT_TYPE_VERIFICATION_PASSED,
	EVENT_TYPE_VERIFICATION_FAILED,
	EVENT_TYPE_CHECKPOINT_STARTED,
	EVENT_TYPE_CHECKPOINT_PATH_CAPTURED,
	EVENT_TYPE_CHECKPOINT_FINALIZED,
	EVENT_TYPE_ROLLBACK_STARTED,
	EVENT_TYPE_ROLLBACK_FINISHED,
	EVENT_TYPE_ROLLBACK_CONFLICT,
	EVENT_TYPE_RETRY,
	EVENT_TYPE_BUDGET_EXHAUSTED,
	EVENT_TYPE_CAUSAL_REVIEW,
	EVENT_TYPE_REPEATED_ACTION_DETECTED,
	EVENT_TYPE_REPEATED_REFUSAL_STOPPED,
	EVENT_TYPE_REPEATED_SUCCESS_STOPPED,
	EVENT_TYPE_READ_ONLY_VIOLATION,
	EVENT_TYPE_WORKING_STATE_UPDATED,
	EVENT_TYPE_SESSION_STARTED,
	EVENT_TYPE_SESSION_RESUMED,
	EVENT_TYPE_SESSION_SNAPSHOT,
	EVENT_TYPE_CANCELLATION_REQUESTED,
	EVENT_TYPE_CANCELLATION_OBSERVED,
	EVENT_TYPE_RETRY_DECISION,
	EVENT_TYPE_STALLED_DETECTED,
	EVENT_TYPE_EXPLORATION_STARTED,
	EVENT_TYPE_EXPLORATION_FINISHED,
	EVENT_TYPE_EXPLORATION_FAILED,
	EVENT_TYPE_REVIEW_STARTED,
	EVENT_TYPE_REVIEW_FINISHED,
	EVENT_TYPE_REVIEW_FAILED,
	EVENT_TYPE_REVIEW_REPAIR_REQUESTED,
	EVENT_TYPE_REVIEW_ACCEPTED,
	EVENT_TYPE_REVIEW_BLOCKED,
	EVENT_TYPE_PLAN_CREATED,
	EVENT_TYPE_PLAN_REVISED,
	EVENT_TYPE_PLAN_STEP_STARTED,
	EVENT_TYPE_PLAN_STEP_COMPLETED,
	EVENT_TYPE_DELEGATION_STARTED,
	EVENT_TYPE_DELEGATION_FINISHED,
	EVENT_TYPE_BUDGET_ALLOCATED,
	EVENT_TYPE_TOOL_VIEW_SELECTED,

	/*
	 * A mixed turn's orchestration: the normative pass, the coding core,
	 * the check of the final source, and the verdict that joins them.
	 */

	EVENT_TYPE_NORMATIVE_PREPASS_STARTED,
	EVENT_TYPE_NORMATIVE_PREPASS_FAILED,
	EVENT_TYPE_NORMATIVE_INVESTIGATION_STARTED,
	EVENT_TYPE_NORMATIVE_FINALIZATION_STARTED,
	EVENT_TYPE_NORMATIVE_FINALIZATION_RETRY,
	EVENT_TYPE_NORMATIVE_CONSTRAINT_SET_CREATED,
	EVENT_TYPE_IMPLEMENTATION_STARTED,
	EVENT_TYPE_IMPLEMENTATION_FINISHED,
	EVENT_TYPE_NORMATIVE_POSTCHECK_STARTED,
	EVENT_TYPE_NORMATIVE_CONSTRAINT_STATUS,
	EVENT_TYPE_REPAIR_STARTED,
	EVENT_TYPE_VALIDATION_REPAIR_STARTED,
	EVENT_TYPE_VALIDATION_REPAIR_FINISHED,
	EVENT_TYPE_FINAL_MIXED_VERDICT,
	EVENT_TYPE_CONSTRAINT_COVERAGE_EXPANDED,
	EVENT_TYPE_CONSTRAINT_APPLICABILITY_DECIDED,
	EVENT_TYPE_NORMATIVE_CHECK_BINDING_LOADED,
	EVENT_TYPE_NORMATIVE_CHECK_STARTED,
	EVENT_TYPE_NORMATIVE_CHECK_FINISHED,
	EVENT_TYPE_NORMATIVE_EVIDENCE_CONFLICT,

	/*
	 * Which context and which tool family a turn is given. Audit only:
	 * none of it reaches the model.
	 */

	EVENT_TYPE_CONTEXT_SELECTION_STARTED,
	EVENT_TYPE_CONTEXT_SELECTED,
	EVENT_TYPE_CONTEXT_REJECTED,
	EVENT_TYPE_CONTEXT_BUDGET_APPLIED,
	EVENT_TYPE_TOOLSET_SELECTED,
	EVENT_TYPE_CAPABILITY_PROVIDER_REGISTERED,
	EVENT_TYPE_CAPABILITY_FAMILY_SELECTED,
	EVENT_TYPE_CAPABILITY_INDEX_EXPOSED,
	EVENT_TYPE_CAPABILITY_DESCRIBED,
	EVENT_TYPE_EXTERNAL_CAPABILITY_INVOKED,
	EVENT_TYPE_EXTERNAL_CAPABILITY_FAILED,
	EVENT_TYPE_KNOWLEDGE_PROPOSED,
	EVENT_TYPE_KNOWLEDGE_ACTIVATED,
	EVENT_TYPE_KNOWLEDGE_SELECTED,
	EVENT_TYPE_KNOWLEDGE_STALE,
	EVENT_TYPE_KNOWLEDGE_CONFLICT,
	EVENT_TYPE_KNOWLEDGE_REVOKED,
	EVENT_TYPE_KNOWLEDGE_DUPLICATE,
	EVENT_TYPE_KNOWLEDGE_MIGRATED,
};

/**
 * @brief The string value of an event type, e.g. "task_started".
 *
 * @param type  The event type.
 * @return The value written in a trace line; NULL for a value out of range.
 */

const char *event_type_str(enum event_type type);

/**
 * @brief Finds the event type that has this string value.
 *
 * @param value  A value such as "task_started".
 * @param out    Receives the event type.
 * @return false when no event type has this value; *out is then untouched.
 */

bool event_type_parse(const char *value, enum event_type *out);

/**
 * @brief How the reported work ended, or that it only began.
 */

enum event_status {
	EVENT_STATUS_NONE, /**< No status: the event carries none. */
	EVENT_STATUS_STARTED,
	EVENT_STATUS_OK,
	EVENT_STATUS_FAILED,
	EVENT_STATUS_CANCELLED,
	EVENT_STATUS_EXHAUSTED,
	EVENT_STATUS_DETECTED,
};

/**
 * @brief The string value of a status, e.g. "ok".
 *
 * @param status  The status.
 * @return The value written in a trace line; NULL for EVENT_STATUS_NONE.
 */

const char *event_status_str(enum event_status status);

/**
 * @brief Finds the status that has this string value.
 *
 * @param value  A value such as "ok".
 * @param out    Receives the status.
 * @return false when no status has this value; *out is then untouched.
 */

bool event_status_parse(const char *value, enum event_status *out);

/**
 * @brief Returns an opaque task identifier unrelated to prompt contents.
 *
 * @return "task_" followed by 32 hexadecimal digits.
 */

char *tracing_new_task_id(void);

/**
 * @brief Returns a new event identifier.
 *
 * @return "evt_" followed by 32 hexadecimal digits.
 */

char *tracing_new_event_id(void);

/**
 * @brief Returns an action identifier carrying a readable prefix.
 *
 * The prefix is sanitized so the identifier stays one token: every character
 * outside [a-zA-Z0-9_-] becomes "_" and it is cut to 32 characters.
 *
 * @param prefix  The readable part; NULL or "" gives "action".
 * @return The prefix, "_" and 32 hexadecimal digits.
 */

char *tracing_new_action_id(const char *prefix);

/**
 * @brief Converts arbitrary metadata to bounded, JSON-safe, redacted values.
 *
 * Strings lose inline credentials, a dict key that names a credential drops
 * its value entirely, nesting stops at a fixed depth ("[MAX_DEPTH]"), a
 * container met again inside itself becomes "[CYCLE]" and an opaque object
 * is named by its tag ("[tag]") without being rendered.
 *
 * @param value  Any value, NULL included.
 * @return A new value that holds nothing of the original; NULL for None.
 */

sp_val *tracing_safe_value(const sp_val *value);

/**
 * @brief The optional fields of an event.
 *
 * These are the keyword arguments of the emitter and of the spans. A zeroed
 * structure states nothing, and a field left at NULL (EVENT_STATUS_NONE for
 * the status) is absent from the event.
 */

struct trace_fields {
	const char *session_id;
	const char *parent_event_id;
	enum event_status status;
	const char *provider;
	const char *model;
	const char *tool_name;
	const char *action_id;
	sp_val *duration_ms;             /**< A float, or NULL. */
	sp_val *input_tokens;            /**< An int, or NULL. */
	sp_val *output_tokens;           /**< An int, or NULL. */
	sp_val *context_tokens_estimate; /**< An int, or NULL. */
	const char *error_category;
	const char *error_summary;
	sp_val *metadata;                /**< A dict, or NULL for none. */
};

/**
 * @brief One recorded fact about a task.
 */

struct trace_event {
	enum event_type event_type;
	const char *task_id;
	const char *event_id;
	const char *timestamp;   /**< UTC, ISO 8601 with milliseconds. */
	int64_t monotonic_ns;
	const char *session_id;
	const char *parent_event_id;
	enum event_status status;
	const char *provider;
	const char *model;
	const char *tool_name;
	const char *action_id;
	sp_val *duration_ms;
	sp_val *input_tokens;
	sp_val *output_tokens;
	sp_val *context_tokens_estimate;
	const char *error_category;
	const char *error_summary;
	sp_val *metadata;        /**< A dict, never NULL. */
};

/**
 * @brief Creates an event stamped with a new id, the time and the clock.
 *
 * @param event_type  What the event reports.
 * @param task_id     Task the event belongs to.
 * @param fields      The optional fields; NULL for none.
 * @return The event.
 */

struct trace_event *trace_event_new(enum event_type event_type, const char *task_id,
				    const struct trace_fields *fields);

/**
 * @brief The event as the dict written in a trace line.
 *
 * Absent fields are omitted rather than written as null, values are passed
 * through tracing_safe_value() and the metadata is present only when it is
 * not empty.
 *
 * @param self  The event.
 * @return The dict, in the order of the trace format.
 */

sp_val *trace_event_to_val(const struct trace_event *self);

/**
 * @brief Anything that can keep an event.
 *
 * A recorder that fails leaves an error pending; the emitter clears it.
 */

struct trace_recorder {
	void (*record)(void *self, const struct trace_event *event);
	void *self; /**< The recorder object, passed back to record. */
};

/**
 * @brief Hands an event to a recorder.
 *
 * @param self   The recorder.
 * @param event  The event to keep.
 */

void trace_recorder_record(struct trace_recorder *self, const struct trace_event *event);

/**
 * @brief The recorder that keeps nothing.
 */

struct null_trace_recorder {
	struct trace_recorder base; /**< The recorder interface of this object. */
};

/**
 * @brief Creates a recorder that keeps nothing.
 *
 * @return The recorder.
 */

struct null_trace_recorder *null_trace_recorder_new(void);

/**
 * @brief Drops the event.
 *
 * @param self   The recorder.
 * @param event  Ignored.
 */

void null_trace_recorder_record(struct null_trace_recorder *self,
				const struct trace_event *event);

/**
 * @brief Appends one event per line; recording failures are retained, not raised.
 */

struct jsonl_trace_recorder {
	struct trace_recorder base; /**< The recorder interface of this object. */
	const char *path;
	int64_t failure_count;      /**< Events that could not be written. */
	const char *last_error;     /**< "Type: message" of the last failure, or NULL. */
	pthread_mutex_t lock;       /**< Serializes the writes. */
};

/**
 * @brief Creates a recorder that appends to a JSONL file.
 *
 * Nothing is opened or created before the first event.
 *
 * @param path  The trace file.
 * @return The recorder.
 */

struct jsonl_trace_recorder *jsonl_trace_recorder_new(const char *path);

/**
 * @brief Appends the event as one compact JSON line.
 *
 * The parent directory is created when missing. A failure is counted in
 * failure_count and described in last_error; it never reaches the caller.
 *
 * @param self   The recorder.
 * @param event  The event to write.
 */

void jsonl_trace_recorder_record(struct jsonl_trace_recorder *self,
				 const struct trace_event *event);

/**
 * @brief Failure-isolating facade used by the production integration points.
 */

struct trace_emitter {
	struct trace_recorder *recorder;
	bool enabled; /**< false when the recorder keeps nothing. */
};

struct trace_span;

/**
 * @brief Creates an emitter in front of a recorder.
 *
 * @param recorder  Where the events go; NULL for a recorder that keeps nothing.
 * @return The emitter.
 */

struct trace_emitter *trace_emitter_new(struct trace_recorder *recorder);

/**
 * @brief Builds an event and records it.
 *
 * A failing recorder never affects the caller: the event that comes back is
 * then a bare one, with the type and the task only.
 *
 * @param self        The emitter.
 * @param event_type  What the event reports.
 * @param task_id     Task the event belongs to.
 * @param fields      The optional fields; NULL for none.
 * @return The event, or NULL when the emitter is disabled.
 */

struct trace_event *trace_emitter_emit(struct trace_emitter *self, enum event_type event_type,
				       const char *task_id, const struct trace_fields *fields);

/**
 * @brief Opens a started / finished-or-failed pair sharing one action id.
 *
 * The started event is emitted now with the status "started". The action id
 * is the one of the fields, or a new one prefixed with the started type.
 *
 * @param self           The emitter.
 * @param started_type   Event emitted now.
 * @param finished_type  Event emitted by trace_span_finish().
 * @param failed_type    Event emitted by trace_span_fail().
 * @param task_id        Task the span belongs to.
 * @param fields         The optional fields of the started event; NULL for none.
 * @return The span; a null span, which emits nothing, when the emitter is disabled.
 */

struct trace_span *trace_emitter_start_span(struct trace_emitter *self,
					    enum event_type started_type,
					    enum event_type finished_type,
					    enum event_type failed_type, const char *task_id,
					    const struct trace_fields *fields);

/**
 * @brief A piece of work between its started event and its closing one.
 */

struct trace_span {
	struct trace_emitter *emitter; /**< NULL for a null span. */
	struct trace_event *started;
	enum event_type finished_type;
	enum event_type failed_type;
	int64_t started_ns;            /**< Monotonic clock when the span opened. */
	bool closed;                   /**< A span closes once. */
};

/**
 * @brief Creates a span around an already emitted started event.
 *
 * @param emitter        The emitter the closing event goes through.
 * @param started        The started event.
 * @param finished_type  Event emitted by trace_span_finish().
 * @param failed_type    Event emitted by trace_span_fail().
 * @return The open span.
 */

struct trace_span *trace_span_new(struct trace_emitter *emitter, struct trace_event *started,
				  enum event_type finished_type, enum event_type failed_type);

/**
 * @brief Closes the span with its finished event.
 *
 * The event carries the span's action id, the started event as its parent
 * and the duration. The status is "ok" unless the fields state one, and the
 * session id is the started event's unless the fields state one.
 *
 * @param self    The span.
 * @param fields  The optional fields; NULL for none.
 * @return The event; NULL when the span was already closed, is a null span,
 *         or the emitter is disabled.
 */

struct trace_event *trace_span_finish(struct trace_span *self,
				      const struct trace_fields *fields);

/**
 * @brief Closes the span with its failed event.
 *
 * The error category is the fields' own when they state one, else the name
 * of the error type, else "error". The summary is the first 240 characters
 * of the message and the status is "failed" unless the fields state one.
 *
 * @param self        The span.
 * @param error_type  Type of the error that ended the work; NULL when the
 *                    error is only a message.
 * @param error       The error message.
 * @param fields      The optional fields; NULL for none.
 * @return The event; NULL when the span was already closed, is a null span,
 *         or the emitter is disabled.
 */

struct trace_event *trace_span_fail(struct trace_span *self,
				    const struct sp_exc_type *error_type, const char *error,
				    const struct trace_fields *fields);

/**
 * @brief The span of a disabled emitter: closing it emits nothing.
 */

struct null_trace_span {
	struct trace_span base; /**< A span without emitter, usable as any span. */
};

/**
 * @brief Creates a span that emits nothing.
 *
 * @return The span.
 */

struct null_trace_span *null_trace_span_new(void);

/**
 * @brief Does nothing.
 *
 * @param self    The span.
 * @param fields  Ignored.
 */

void null_trace_span_finish(struct null_trace_span *self, const struct trace_fields *fields);

/**
 * @brief Does nothing.
 *
 * @param self        The span.
 * @param error_type  Ignored.
 * @param error       Ignored.
 * @param fields      Ignored.
 */

void null_trace_span_fail(struct null_trace_span *self, const struct sp_exc_type *error_type,
			  const char *error, const struct trace_fields *fields);

/**
 * @brief Tells whether SPEAR_TRACE asks for tracing.
 *
 * @param environment  Variables to read (values are `const char *`); NULL for
 *                     the process environment.
 * @return true when the variable is "1", "true", "yes" or "on", in any case.
 */

bool tracing_tracing_enabled(const struct sp_map *environment);

/**
 * @brief Creates the emitter the environment asks for.
 *
 * @param default_path  Trace file used when SPEAR_TRACE_FILE names none.
 * @param environment   Variables to read (values are `const char *`); NULL
 *                      for the process environment.
 * @return An emitter writing JSONL when tracing is enabled, else a disabled one.
 */

struct trace_emitter *tracing_create_trace_emitter(const char *default_path,
						   const struct sp_map *environment);

#endif
