/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Lightweight, provider-neutral runtime tracing for the harness.
 *
 * Tracing is observational: recorders are append-only, receive no raw
 * prompts by default, and every serialization or I/O failure is kept away
 * from the agent loop.
 */

#include <client/state/tracing.h>

#include <time.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#define SECRET_KEY \
	"(?:^|[_-])(api[_-]?key|authorization|cookie|credential|passwd|password|secret|token)" \
	"(?:$|[_-])"
#define SECRET_ASSIGNMENT \
	"(?i)\\b(api[_-]?key|authorization|cookie|password|secret|token)\\s*[:=]\\s*([^\\s,;]+)"
#define BEARER "(?i)\\bbearer\\s+[A-Za-z0-9._~+/-]+={0,2}"
#define MAX_DEPTH 8

static const char *const event_type_values[] = {
	"task_started", /* EVENT_TYPE_TASK_STARTED */
	"task_finished", /* EVENT_TYPE_TASK_FINISHED */
	"task_interrupted", /* EVENT_TYPE_TASK_INTERRUPTED */
	"model_call_started", /* EVENT_TYPE_MODEL_CALL_STARTED */
	"model_call_finished", /* EVENT_TYPE_MODEL_CALL_FINISHED */
	"model_call_failed", /* EVENT_TYPE_MODEL_CALL_FAILED */
	"context_composed", /* EVENT_TYPE_CONTEXT_COMPOSED */
	"compaction_started", /* EVENT_TYPE_COMPACTION_STARTED */
	"compaction_finished", /* EVENT_TYPE_COMPACTION_FINISHED */
	"compaction_failed", /* EVENT_TYPE_COMPACTION_FAILED */
	"tool_call_started", /* EVENT_TYPE_TOOL_CALL_STARTED */
	"tool_call_finished", /* EVENT_TYPE_TOOL_CALL_FINISHED */
	"tool_call_failed", /* EVENT_TYPE_TOOL_CALL_FAILED */
	"file_read", /* EVENT_TYPE_FILE_READ */
	"file_modified", /* EVENT_TYPE_FILE_MODIFIED */
	"verification_started", /* EVENT_TYPE_VERIFICATION_STARTED */
	"verification_finished", /* EVENT_TYPE_VERIFICATION_FINISHED */
	"verification_classified", /* EVENT_TYPE_VERIFICATION_CLASSIFIED */
	"verification_invalidated", /* EVENT_TYPE_VERIFICATION_INVALIDATED */
	"verification_passed", /* EVENT_TYPE_VERIFICATION_PASSED */
	"verification_failed", /* EVENT_TYPE_VERIFICATION_FAILED */
	"checkpoint_started", /* EVENT_TYPE_CHECKPOINT_STARTED */
	"checkpoint_path_captured", /* EVENT_TYPE_CHECKPOINT_PATH_CAPTURED */
	"checkpoint_finalized", /* EVENT_TYPE_CHECKPOINT_FINALIZED */
	"rollback_started", /* EVENT_TYPE_ROLLBACK_STARTED */
	"rollback_finished", /* EVENT_TYPE_ROLLBACK_FINISHED */
	"rollback_conflict", /* EVENT_TYPE_ROLLBACK_CONFLICT */
	"retry", /* EVENT_TYPE_RETRY */
	"budget_exhausted", /* EVENT_TYPE_BUDGET_EXHAUSTED */
	"causal_review", /* EVENT_TYPE_CAUSAL_REVIEW */
	"repeated_action_detected", /* EVENT_TYPE_REPEATED_ACTION_DETECTED */
	"repeated_refusal_stopped", /* EVENT_TYPE_REPEATED_REFUSAL_STOPPED */
	"repeated_success_stopped", /* EVENT_TYPE_REPEATED_SUCCESS_STOPPED */
	"read_only_violation", /* EVENT_TYPE_READ_ONLY_VIOLATION */
	"working_state_updated", /* EVENT_TYPE_WORKING_STATE_UPDATED */
	"session_started", /* EVENT_TYPE_SESSION_STARTED */
	"session_resumed", /* EVENT_TYPE_SESSION_RESUMED */
	"session_snapshot", /* EVENT_TYPE_SESSION_SNAPSHOT */
	"cancellation_requested", /* EVENT_TYPE_CANCELLATION_REQUESTED */
	"cancellation_observed", /* EVENT_TYPE_CANCELLATION_OBSERVED */
	"retry_decision", /* EVENT_TYPE_RETRY_DECISION */
	"stalled_detected", /* EVENT_TYPE_STALLED_DETECTED */
	"exploration_started", /* EVENT_TYPE_EXPLORATION_STARTED */
	"exploration_finished", /* EVENT_TYPE_EXPLORATION_FINISHED */
	"exploration_failed", /* EVENT_TYPE_EXPLORATION_FAILED */
	"review_started", /* EVENT_TYPE_REVIEW_STARTED */
	"review_finished", /* EVENT_TYPE_REVIEW_FINISHED */
	"review_failed", /* EVENT_TYPE_REVIEW_FAILED */
	"review_repair_requested", /* EVENT_TYPE_REVIEW_REPAIR_REQUESTED */
	"review_accepted", /* EVENT_TYPE_REVIEW_ACCEPTED */
	"review_blocked", /* EVENT_TYPE_REVIEW_BLOCKED */
	"plan_created", /* EVENT_TYPE_PLAN_CREATED */
	"plan_revised", /* EVENT_TYPE_PLAN_REVISED */
	"plan_step_started", /* EVENT_TYPE_PLAN_STEP_STARTED */
	"plan_step_completed", /* EVENT_TYPE_PLAN_STEP_COMPLETED */
	"delegation_started", /* EVENT_TYPE_DELEGATION_STARTED */
	"delegation_finished", /* EVENT_TYPE_DELEGATION_FINISHED */
	"budget_allocated", /* EVENT_TYPE_BUDGET_ALLOCATED */
	"tool_view_selected", /* EVENT_TYPE_TOOL_VIEW_SELECTED */
	"normative_prepass_started", /* EVENT_TYPE_NORMATIVE_PREPASS_STARTED */
	"normative_prepass_failed", /* EVENT_TYPE_NORMATIVE_PREPASS_FAILED */
	"normative_investigation_started", /* EVENT_TYPE_NORMATIVE_INVESTIGATION_STARTED */
	"normative_finalization_started", /* EVENT_TYPE_NORMATIVE_FINALIZATION_STARTED */
	"normative_finalization_retry", /* EVENT_TYPE_NORMATIVE_FINALIZATION_RETRY */
	"normative_constraint_set_created", /* EVENT_TYPE_NORMATIVE_CONSTRAINT_SET_CREATED */
	"implementation_started", /* EVENT_TYPE_IMPLEMENTATION_STARTED */
	"implementation_finished", /* EVENT_TYPE_IMPLEMENTATION_FINISHED */
	"normative_postcheck_started", /* EVENT_TYPE_NORMATIVE_POSTCHECK_STARTED */
	"normative_constraint_status", /* EVENT_TYPE_NORMATIVE_CONSTRAINT_STATUS */
	"repair_started", /* EVENT_TYPE_REPAIR_STARTED */
	"validation_repair_started", /* EVENT_TYPE_VALIDATION_REPAIR_STARTED */
	"validation_repair_finished", /* EVENT_TYPE_VALIDATION_REPAIR_FINISHED */
	"final_mixed_verdict", /* EVENT_TYPE_FINAL_MIXED_VERDICT */
	"constraint_coverage_expanded", /* EVENT_TYPE_CONSTRAINT_COVERAGE_EXPANDED */
	"constraint_applicability_decided", /* EVENT_TYPE_CONSTRAINT_APPLICABILITY_DECIDED */
	"normative_check_binding_loaded", /* EVENT_TYPE_NORMATIVE_CHECK_BINDING_LOADED */
	"normative_check_started", /* EVENT_TYPE_NORMATIVE_CHECK_STARTED */
	"normative_check_finished", /* EVENT_TYPE_NORMATIVE_CHECK_FINISHED */
	"normative_evidence_conflict", /* EVENT_TYPE_NORMATIVE_EVIDENCE_CONFLICT */
	"context_selection_started", /* EVENT_TYPE_CONTEXT_SELECTION_STARTED */
	"context_selected", /* EVENT_TYPE_CONTEXT_SELECTED */
	"context_rejected", /* EVENT_TYPE_CONTEXT_REJECTED */
	"context_budget_applied", /* EVENT_TYPE_CONTEXT_BUDGET_APPLIED */
	"toolset_selected", /* EVENT_TYPE_TOOLSET_SELECTED */
	"capability_provider_registered", /* EVENT_TYPE_CAPABILITY_PROVIDER_REGISTERED */
	"capability_family_selected", /* EVENT_TYPE_CAPABILITY_FAMILY_SELECTED */
	"capability_index_exposed", /* EVENT_TYPE_CAPABILITY_INDEX_EXPOSED */
	"capability_described", /* EVENT_TYPE_CAPABILITY_DESCRIBED */
	"external_capability_invoked", /* EVENT_TYPE_EXTERNAL_CAPABILITY_INVOKED */
	"external_capability_failed", /* EVENT_TYPE_EXTERNAL_CAPABILITY_FAILED */
	"knowledge_proposed", /* EVENT_TYPE_KNOWLEDGE_PROPOSED */
	"knowledge_activated", /* EVENT_TYPE_KNOWLEDGE_ACTIVATED */
	"knowledge_selected", /* EVENT_TYPE_KNOWLEDGE_SELECTED */
	"knowledge_stale", /* EVENT_TYPE_KNOWLEDGE_STALE */
	"knowledge_conflict", /* EVENT_TYPE_KNOWLEDGE_CONFLICT */
	"knowledge_revoked", /* EVENT_TYPE_KNOWLEDGE_REVOKED */
	"knowledge_duplicate", /* EVENT_TYPE_KNOWLEDGE_DUPLICATE */
	"knowledge_migrated", /* EVENT_TYPE_KNOWLEDGE_MIGRATED */
};
static_assert(EVENT_TYPE_TASK_STARTED == 0 && EVENT_TYPE_TASK_FINISHED == 1 &&
	      EVENT_TYPE_TASK_INTERRUPTED == 2 && EVENT_TYPE_MODEL_CALL_STARTED == 3 &&
	      EVENT_TYPE_MODEL_CALL_FINISHED == 4 && EVENT_TYPE_MODEL_CALL_FAILED == 5 &&
	      EVENT_TYPE_CONTEXT_COMPOSED == 6 && EVENT_TYPE_COMPACTION_STARTED == 7 &&
	      EVENT_TYPE_COMPACTION_FINISHED == 8 && EVENT_TYPE_COMPACTION_FAILED == 9 &&
	      EVENT_TYPE_TOOL_CALL_STARTED == 10 && EVENT_TYPE_TOOL_CALL_FINISHED == 11 &&
	      EVENT_TYPE_TOOL_CALL_FAILED == 12 && EVENT_TYPE_FILE_READ == 13 &&
	      EVENT_TYPE_FILE_MODIFIED == 14 && EVENT_TYPE_VERIFICATION_STARTED == 15 &&
	      EVENT_TYPE_VERIFICATION_FINISHED == 16 && EVENT_TYPE_VERIFICATION_CLASSIFIED == 17 &&
	      EVENT_TYPE_VERIFICATION_INVALIDATED == 18 && EVENT_TYPE_VERIFICATION_PASSED == 19 &&
	      EVENT_TYPE_VERIFICATION_FAILED == 20 && EVENT_TYPE_CHECKPOINT_STARTED == 21 &&
	      EVENT_TYPE_CHECKPOINT_PATH_CAPTURED == 22 && EVENT_TYPE_CHECKPOINT_FINALIZED == 23 &&
	      EVENT_TYPE_ROLLBACK_STARTED == 24 && EVENT_TYPE_ROLLBACK_FINISHED == 25 &&
	      EVENT_TYPE_ROLLBACK_CONFLICT == 26 && EVENT_TYPE_RETRY == 27 &&
	      EVENT_TYPE_BUDGET_EXHAUSTED == 28 && EVENT_TYPE_CAUSAL_REVIEW == 29 &&
	      EVENT_TYPE_REPEATED_ACTION_DETECTED == 30 &&
	      EVENT_TYPE_REPEATED_REFUSAL_STOPPED == 31 &&
	      EVENT_TYPE_REPEATED_SUCCESS_STOPPED == 32 && EVENT_TYPE_READ_ONLY_VIOLATION == 33 &&
	      EVENT_TYPE_WORKING_STATE_UPDATED == 34 && EVENT_TYPE_SESSION_STARTED == 35 &&
	      EVENT_TYPE_SESSION_RESUMED == 36 && EVENT_TYPE_SESSION_SNAPSHOT == 37 &&
	      EVENT_TYPE_CANCELLATION_REQUESTED == 38 && EVENT_TYPE_CANCELLATION_OBSERVED == 39 &&
	      EVENT_TYPE_RETRY_DECISION == 40 && EVENT_TYPE_STALLED_DETECTED == 41 &&
	      EVENT_TYPE_EXPLORATION_STARTED == 42 && EVENT_TYPE_EXPLORATION_FINISHED == 43 &&
	      EVENT_TYPE_EXPLORATION_FAILED == 44 && EVENT_TYPE_REVIEW_STARTED == 45 &&
	      EVENT_TYPE_REVIEW_FINISHED == 46 && EVENT_TYPE_REVIEW_FAILED == 47 &&
	      EVENT_TYPE_REVIEW_REPAIR_REQUESTED == 48 && EVENT_TYPE_REVIEW_ACCEPTED == 49 &&
	      EVENT_TYPE_REVIEW_BLOCKED == 50 && EVENT_TYPE_PLAN_CREATED == 51 &&
	      EVENT_TYPE_PLAN_REVISED == 52 && EVENT_TYPE_PLAN_STEP_STARTED == 53 &&
	      EVENT_TYPE_PLAN_STEP_COMPLETED == 54 && EVENT_TYPE_DELEGATION_STARTED == 55 &&
	      EVENT_TYPE_DELEGATION_FINISHED == 56 && EVENT_TYPE_BUDGET_ALLOCATED == 57 &&
	      EVENT_TYPE_TOOL_VIEW_SELECTED == 58 && EVENT_TYPE_NORMATIVE_PREPASS_STARTED == 59 &&
	      EVENT_TYPE_NORMATIVE_PREPASS_FAILED == 60 &&
	      EVENT_TYPE_NORMATIVE_INVESTIGATION_STARTED == 61 &&
	      EVENT_TYPE_NORMATIVE_FINALIZATION_STARTED == 62 &&
	      EVENT_TYPE_NORMATIVE_FINALIZATION_RETRY == 63 &&
	      EVENT_TYPE_NORMATIVE_CONSTRAINT_SET_CREATED == 64 &&
	      EVENT_TYPE_IMPLEMENTATION_STARTED == 65 &&
	      EVENT_TYPE_IMPLEMENTATION_FINISHED == 66 &&
	      EVENT_TYPE_NORMATIVE_POSTCHECK_STARTED == 67 &&
	      EVENT_TYPE_NORMATIVE_CONSTRAINT_STATUS == 68 && EVENT_TYPE_REPAIR_STARTED == 69 &&
	      EVENT_TYPE_VALIDATION_REPAIR_STARTED == 70 &&
	      EVENT_TYPE_VALIDATION_REPAIR_FINISHED == 71 &&
	      EVENT_TYPE_FINAL_MIXED_VERDICT == 72 &&
	      EVENT_TYPE_CONSTRAINT_COVERAGE_EXPANDED == 73 &&
	      EVENT_TYPE_CONSTRAINT_APPLICABILITY_DECIDED == 74 &&
	      EVENT_TYPE_NORMATIVE_CHECK_BINDING_LOADED == 75 &&
	      EVENT_TYPE_NORMATIVE_CHECK_STARTED == 76 &&
	      EVENT_TYPE_NORMATIVE_CHECK_FINISHED == 77 &&
	      EVENT_TYPE_NORMATIVE_EVIDENCE_CONFLICT == 78 &&
	      EVENT_TYPE_CONTEXT_SELECTION_STARTED == 79 && EVENT_TYPE_CONTEXT_SELECTED == 80 &&
	      EVENT_TYPE_CONTEXT_REJECTED == 81 && EVENT_TYPE_CONTEXT_BUDGET_APPLIED == 82 &&
	      EVENT_TYPE_TOOLSET_SELECTED == 83 &&
	      EVENT_TYPE_CAPABILITY_PROVIDER_REGISTERED == 84 &&
	      EVENT_TYPE_CAPABILITY_FAMILY_SELECTED == 85 &&
	      EVENT_TYPE_CAPABILITY_INDEX_EXPOSED == 86 && EVENT_TYPE_CAPABILITY_DESCRIBED == 87 &&
	      EVENT_TYPE_EXTERNAL_CAPABILITY_INVOKED == 88 &&
	      EVENT_TYPE_EXTERNAL_CAPABILITY_FAILED == 89 && EVENT_TYPE_KNOWLEDGE_PROPOSED == 90 &&
	      EVENT_TYPE_KNOWLEDGE_ACTIVATED == 91 && EVENT_TYPE_KNOWLEDGE_SELECTED == 92 &&
	      EVENT_TYPE_KNOWLEDGE_STALE == 93 && EVENT_TYPE_KNOWLEDGE_CONFLICT == 94 &&
	      EVENT_TYPE_KNOWLEDGE_REVOKED == 95 && EVENT_TYPE_KNOWLEDGE_DUPLICATE == 96 &&
	      EVENT_TYPE_KNOWLEDGE_MIGRATED == 97,
	      "the table follows the order of its enum");

static const char *const event_status_values[] = {
	NULL, /* EVENT_STATUS_NONE */
	"started", /* EVENT_STATUS_STARTED */
	"ok", /* EVENT_STATUS_OK */
	"failed", /* EVENT_STATUS_FAILED */
	"cancelled", /* EVENT_STATUS_CANCELLED */
	"exhausted", /* EVENT_STATUS_EXHAUSTED */
	"detected", /* EVENT_STATUS_DETECTED */
};
static_assert(EVENT_STATUS_NONE == 0 && EVENT_STATUS_STARTED == 1 && EVENT_STATUS_OK == 2 &&
	      EVENT_STATUS_FAILED == 3 && EVENT_STATUS_CANCELLED == 4 &&
	      EVENT_STATUS_EXHAUSTED == 5 && EVENT_STATUS_DETECTED == 6,
	      "the table follows the order of its enum");

/**
 * @brief The string value of an event type, e.g. "task_started".
 *
 * @param type  The event type.
 * @return The value written in a trace line; NULL for a value out of range.
 */

const char *event_type_str(enum event_type type)
{
	if ((unsigned)type >= SP_ARRAY_LEN(event_type_values))
		return NULL;

	return event_type_values[type];
}

/**
 * @brief Finds the event type that has this string value.
 *
 * @param value  A value such as "task_started".
 * @param out    Receives the event type.
 * @return false when no event type has this value; *out is then untouched.
 */

bool event_type_parse(const char *value, enum event_type *out)
{
	size_t i;

	for (i = 0; value && i < SP_ARRAY_LEN(event_type_values); i++) {
		if (sp_streq(event_type_values[i], value)) {
			*out = (enum event_type)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief The string value of a status, e.g. "ok".
 *
 * @param status  The status.
 * @return The value written in a trace line; NULL for EVENT_STATUS_NONE.
 */

const char *event_status_str(enum event_status status)
{
	if ((unsigned)status >= SP_ARRAY_LEN(event_status_values))
		return NULL;

	return event_status_values[status];
}

/**
 * @brief Finds the status that has this string value.
 *
 * @param value  A value such as "ok".
 * @param out    Receives the status.
 * @return false when no status has this value; *out is then untouched.
 */

bool event_status_parse(const char *value, enum event_status *out)
{
	size_t i;

	for (i = 1; value && i < SP_ARRAY_LEN(event_status_values); i++) {
		if (sp_streq(event_status_values[i], value)) {
			*out = (enum event_status)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Returns an opaque task identifier unrelated to prompt contents.
 *
 * @return "task_" followed by 32 hexadecimal digits.
 */

char *tracing_new_task_id(void)
{
	return sp_cat("task_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Returns a new event identifier.
 *
 * @return "evt_" followed by 32 hexadecimal digits.
 */

char *tracing_new_event_id(void)
{
	return sp_cat("evt_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Returns an action identifier carrying a readable prefix.
 *
 * The prefix is sanitized so the identifier stays one token: every character
 * outside [a-zA-Z0-9_-] becomes "_" and it is cut to 32 characters.
 *
 * @param prefix  The readable part; NULL or "" gives "action".
 * @return The prefix, "_" and 32 hexadecimal digits.
 */

char *tracing_new_action_id(const char *prefix)
{
	char *safe_prefix = sp_re_sub_p("[^a-zA-Z0-9_-]", 0, "_", sp_or(prefix, ""), 0);

	safe_prefix = sp_cpslice(sp_or(safe_prefix, ""), 0, 32);

	if (sp_empty(safe_prefix))
		safe_prefix = (char*)"action";

	return sp_cat(safe_prefix, "_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Replacement of one inline credential: its name, then "=[REDACTED]".
 *
 * @param m    The match of the assignment pattern.
 * @param ctx  Unused.
 * @return The replacement text.
 */

static char *redact_assignment(const struct sp_match *m, void *ctx)
{
	return sp_cat(sp_match_group(m, 1), "=[REDACTED]", NULL);
}

/**
 * @brief Removes inline credentials and bearer tokens from a string.
 *
 * @param value  The text.
 * @return The text with every secret replaced by "[REDACTED]".
 */

static char *redact_string(const char *value)
{
	static struct sp_re *assignment, *bearer;
	char *result;

	if (!assignment) {
		assignment = sp_re_compile(SECRET_ASSIGNMENT, 0);
		bearer = sp_re_compile(BEARER, 0);
	}

	result = sp_re_sub_fn(assignment, redact_assignment, NULL, value, 0);

	return sp_re_sub(bearer, "Bearer [REDACTED]", result, 0);
}

/**
 * @brief Tells whether a container is already being converted higher up.
 *
 * @param seen   Containers on the current path.
 * @param value  The container.
 * @return true when value is in seen.
 */

static bool seen_has(const struct sp_vec *seen, const sp_val *value)
{
	return sp_vec_index(seen, value) >= 0;
}

/**
 * @brief tracing_safe_value() at a given depth, with the containers on the path.
 *
 * Depth and cycle limits: metadata comes from callers all over the harness,
 * and a trace must never hang or blow the stack on a structure it is given.
 *
 * @param value  Value to convert.
 * @param depth  Nesting depth of value.
 * @param seen   Containers being converted around value.
 * @return The converted value.
 */

static sp_val *safe_value_at(const sp_val *value, int depth, struct sp_vec *seen)
{
	static struct sp_re *secret_key;
	const char *key;
	sp_val *item, *result;

	if (depth > MAX_DEPTH)
		return spv_str("[MAX_DEPTH]");

	switch (spv_kind(value)) {
	case SPV_NONE:
		return NULL;
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		return spv_copy(value);
	case SPV_STR:
		return spv_str(redact_string(spv_as_str(value)));
	case SPV_PTR:
		if (sp_streq(value->tag, "bytes"))
			return spv_str(sp_fmt("[bytes:%zu]",
					      ((const struct sp_bytes *)value->u.ptr)->len));

		/*
		 * Anything else is named but not rendered: an unknown object's
		 * text could carry the very content tracing stays out of.
		 */

		return spv_str(sp_fmt("[%s]", sp_or(value->tag, "object")));
	default:
		break;
	}

	if (seen_has(seen, value))
		return spv_str("[CYCLE]");

	if (spv_is_dict(value)) {
		if (!secret_key)
			secret_key = sp_re_compile(SECRET_KEY, SP_RE_I);

		sp_vec_push(seen, (void *)value);
		result = spv_dict();

		/*
		 * A key that names a credential drops its value entirely; the
		 * string redaction only catches ones spelled out inline.
		 */

		SPV_DICT_FOREACH(value, key, item) {
			if (sp_re_search(secret_key, key))
				spv_set(result, key, spv_str("[REDACTED]"));
			else
				spv_set(result, key, safe_value_at(item, depth + 1, seen));
		}

		sp_vec_pop(seen, -1);

		return result;
	}

	sp_vec_push(seen, (void *)value);
	result = spv_list();

	SPV_LIST_FOREACH(value, item)
		spv_append(result, safe_value_at(item, depth + 1, seen));

	sp_vec_pop(seen, -1);

	return result;
}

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

sp_val *tracing_safe_value(const sp_val *value)
{
	return safe_value_at(value, 0, sp_vec_new());
}

/**
 * @brief The current UTC time as ISO 8601 with milliseconds and "+00:00".
 *
 * @return For example "2026-01-31T12:00:00.123+00:00".
 */

static char *utc_now_milliseconds(void)
{
	struct timespec now;
	struct tm tm;
	char text[32];

	clock_gettime(CLOCK_REALTIME, &now);
	gmtime_r(&now.tv_sec, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S", &tm);

	return sp_fmt("%s.%03ld+00:00", text, now.tv_nsec / 1000000);
}

/**
 * @brief The monotonic clock in nanoseconds.
 *
 * @return Nanoseconds since an arbitrary fixed point.
 */

static int64_t monotonic_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/**
 * @brief Creates an event stamped with a new id, the time and the clock.
 *
 * @param event_type  What the event reports.
 * @param task_id     Task the event belongs to.
 * @param fields      The optional fields; NULL for none.
 * @return The event.
 */

struct trace_event *trace_event_new(enum event_type event_type, const char *task_id,
				    const struct trace_fields *fields)
{
	struct trace_event *self = SP_NEW(struct trace_event);
	static const struct trace_fields none = {};

	if (!fields)
		fields = &none;

	self->event_type = event_type;
	self->task_id = task_id;
	self->event_id = tracing_new_event_id();
	self->timestamp = utc_now_milliseconds();
	self->monotonic_ns = monotonic_ns();
	self->session_id = fields->session_id;
	self->parent_event_id = fields->parent_event_id;
	self->status = fields->status;
	self->provider = fields->provider;
	self->model = fields->model;
	self->tool_name = fields->tool_name;
	self->action_id = fields->action_id;
	self->duration_ms = fields->duration_ms;
	self->input_tokens = fields->input_tokens;
	self->output_tokens = fields->output_tokens;
	self->context_tokens_estimate = fields->context_tokens_estimate;
	self->error_category = fields->error_category;
	self->error_summary = fields->error_summary;
	self->metadata = fields->metadata ? fields->metadata : spv_dict();

	return self;
}

/**
 * @brief Adds an optional string field to an event's dict when it is present.
 *
 * @param result  The dict being built.
 * @param name    Key of the field.
 * @param value   The field; NULL leaves the dict as it is.
 */

static void put_str(sp_val *result, const char *name, const char *value)
{
	if (value)
		spv_set(result, name, tracing_safe_value(spv_str(value)));
}

/**
 * @brief Adds an optional value field to an event's dict when it is present.
 *
 * @param result  The dict being built.
 * @param name    Key of the field.
 * @param value   The field; NULL leaves the dict as it is.
 */

static void put_val(sp_val *result, const char *name, const sp_val *value)
{
	if (value)
		spv_set(result, name, tracing_safe_value(value));
}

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

sp_val *trace_event_to_val(const struct trace_event *self)
{
	sp_val *result = spv_dict();

	spv_set_str(result, "event_id", self->event_id);
	spv_set_str(result, "task_id", self->task_id);
	spv_set_str(result, "timestamp", self->timestamp);
	spv_set_int(result, "monotonic_ns", self->monotonic_ns);
	spv_set_str(result, "event_type", event_type_str(self->event_type));

	/*
	 * Absent fields are omitted rather than written as null, which keeps
	 * the JSONL narrow and makes an event's shape say what it carried.
	 */

	put_str(result, "session_id", self->session_id);
	put_str(result, "parent_event_id", self->parent_event_id);
	put_str(result, "provider", self->provider);
	put_str(result, "model", self->model);
	put_str(result, "tool_name", self->tool_name);
	put_str(result, "action_id", self->action_id);
	put_val(result, "duration_ms", self->duration_ms);
	put_val(result, "input_tokens", self->input_tokens);
	put_val(result, "output_tokens", self->output_tokens);
	put_val(result, "context_tokens_estimate", self->context_tokens_estimate);
	put_str(result, "error_category", self->error_category);
	put_str(result, "error_summary", self->error_summary);

	if (self->status != EVENT_STATUS_NONE)
		spv_set_str(result, "status", event_status_str(self->status));

	if (spv_truthy(self->metadata))
		spv_set(result, "metadata", tracing_safe_value(self->metadata));

	return result;
}

/**
 * @brief Hands an event to a recorder.
 *
 * @param self   The recorder.
 * @param event  The event to keep.
 */

void trace_recorder_record(struct trace_recorder *self, const struct trace_event *event)
{
	self->record(self->self, event);
}

/**
 * @brief The record entry of the recorder interface for a null recorder.
 *
 * @param self   The null recorder.
 * @param event  Ignored.
 */

static void null_record(void *self, const struct trace_event *event)
{
	null_trace_recorder_record(static_cast<struct null_trace_recorder*>(self), event);
}

/**
 * @brief Creates a recorder that keeps nothing.
 *
 * @return The recorder.
 */

struct null_trace_recorder *null_trace_recorder_new(void)
{
	struct null_trace_recorder *self = SP_NEW(struct null_trace_recorder);

	self->base.record = null_record;
	self->base.self = self;

	return self;
}

/**
 * @brief Drops the event.
 *
 * @param self   The recorder.
 * @param event  Ignored.
 */

void null_trace_recorder_record(struct null_trace_recorder *self,
				const struct trace_event *event)
{
}

/**
 * @brief The record entry of the recorder interface for a JSONL recorder.
 *
 * @param self   The JSONL recorder.
 * @param event  The event to write.
 */

static void jsonl_record(void *self, const struct trace_event *event)
{
	jsonl_trace_recorder_record(static_cast<struct jsonl_trace_recorder*>(self), event);
}

/**
 * @brief Creates a recorder that appends to a JSONL file.
 *
 * Nothing is opened or created before the first event.
 *
 * @param path  The trace file.
 * @return The recorder.
 */

struct jsonl_trace_recorder *jsonl_trace_recorder_new(const char *path)
{
	struct jsonl_trace_recorder *self = SP_NEW(struct jsonl_trace_recorder);

	self->base.record = jsonl_record;
	self->base.self = self;
	self->path = sp_path_pure(path);
	self->failure_count = 0;
	self->last_error = NULL;
	pthread_mutex_init(&self->lock, NULL);

	return self;
}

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
				 const struct trace_event *event)
{
	char *line;
	int rc = -1;

	/*
	 * Serialized before the lock is taken, so a slow or failing conversion
	 * never holds up another thread's write.
	 */

	line = sp_json_dumps_ex(trace_event_to_val(event), SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

	if (line) {
		pthread_mutex_lock(&self->lock);

		if (sp_fs_mkdir(sp_path_parent(self->path), 0777, true, true) == 0)
			rc = sp_fs_append_text(self->path, sp_cat(line, "\n", NULL));

		pthread_mutex_unlock(&self->lock);
	}

	if (rc == 0)
		return;

	/*
	 * Counted, not raised: losing a trace line must never cost the user
	 * their task. The counter is what makes the loss visible.
	 */

	self->failure_count += 1;
	self->last_error = sp_cpslice(sp_fmt("%s: %s",
					     sp_err_type() ? sp_err_type()->name : "Exception",
					     sp_err_msg()), 0, 240);
	sp_err_clear();
}

/**
 * @brief Creates an emitter in front of a recorder.
 *
 * @param recorder  Where the events go; NULL for a recorder that keeps nothing.
 * @return The emitter.
 */

struct trace_emitter *trace_emitter_new(struct trace_recorder *recorder)
{
	struct trace_emitter *self = SP_NEW(struct trace_emitter);

	self->recorder = recorder ? recorder : &null_trace_recorder_new()->base;
	self->enabled = self->recorder->record != null_record;

	return self;
}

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
				       const char *task_id, const struct trace_fields *fields)
{
	struct trace_event *event;

	if (!self->enabled)
		return NULL;

	event = trace_event_new(event_type, task_id, fields);
	trace_recorder_record(self->recorder, event);

	/*
	 * A custom recorder or malformed caller metadata is never allowed to
	 * affect model calls, tools, or user-visible completion.
	 */

	if (sp_err()) {
		sp_err_clear();

		return trace_event_new(event_type, task_id, NULL);
	}

	return event;
}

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
					    const struct trace_fields *fields)
{
	struct trace_fields started_fields = { 0 };
	struct trace_event *started;

	if (!self->enabled)
		return &null_trace_span_new()->base;

	if (fields)
		started_fields = *fields;

	if (sp_empty(started_fields.action_id))
		started_fields.action_id = tracing_new_action_id(event_type_str(started_type));

	started_fields.status = EVENT_STATUS_STARTED;
	started = trace_emitter_emit(self, started_type, task_id, &started_fields);

	return trace_span_new(self, started, finished_type, failed_type);
}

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
				  enum event_type finished_type, enum event_type failed_type)
{
	struct trace_span *self = SP_NEW(struct trace_span);

	self->emitter = emitter;
	self->started = started;
	self->finished_type = finished_type;
	self->failed_type = failed_type;
	self->started_ns = monotonic_ns();
	self->closed = false;

	return self;
}

/**
 * @brief Fields of a closing event: the caller's, plus what links it to the span.
 *
 * @param self    The span.
 * @param fields  The caller's fields; NULL for none.
 * @param status  Status used when the caller states none.
 * @return The fields to emit.
 */

static struct trace_fields closing_fields(const struct trace_span *self,
					  const struct trace_fields *fields,
					  enum event_status status)
{
	struct trace_fields result = { 0 };

	if (fields)
		result = *fields;

	if (!result.session_id)
		result.session_id = self->started->session_id;

	result.parent_event_id = self->started->event_id;
	result.action_id = self->started->action_id;
	result.duration_ms = spv_float((double)(monotonic_ns() - self->started_ns) / 1000000.0);

	if (result.status == EVENT_STATUS_NONE)
		result.status = status;

	return result;
}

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
				      const struct trace_fields *fields)
{
	struct trace_fields closing;

	if (!self->emitter)
		return NULL;

	/*
	 * A span closes once: a second finish or fail would report the same
	 * work twice and double its duration in any aggregate.
	 */

	if (self->closed)
		return NULL;

	self->closed = true;
	closing = closing_fields(self, fields, EVENT_STATUS_OK);

	return trace_emitter_emit(self->emitter, self->finished_type, self->started->task_id,
				  &closing);
}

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
				    const struct trace_fields *fields)
{
	struct trace_fields closing;

	if (!self->emitter)
		return NULL;

	if (self->closed)
		return NULL;

	self->closed = true;
	closing = closing_fields(self, fields, EVENT_STATUS_FAILED);

	if (!closing.error_category)
		closing.error_category = error_type ? error_type->name : "error";

	closing.error_summary = sp_cpslice(sp_or(error, ""), 0, 240);

	return trace_emitter_emit(self->emitter, self->failed_type, self->started->task_id,
				  &closing);
}

/**
 * @brief Creates a span that emits nothing.
 *
 * @return The span.
 */

struct null_trace_span *null_trace_span_new(void)
{
	struct null_trace_span *self = SP_NEW(struct null_trace_span);

	self->base.emitter = NULL;
	self->base.closed = false;

	return self;
}

/**
 * @brief Does nothing.
 *
 * @param self    The span.
 * @param fields  Ignored.
 */

void null_trace_span_finish(struct null_trace_span *self, const struct trace_fields *fields)
{
}

/**
 * @brief Does nothing.
 *
 * @param self        The span.
 * @param error_type  Ignored.
 * @param error       Ignored.
 * @param fields      Ignored.
 */

void null_trace_span_fail(struct null_trace_span *self, const struct sp_exc_type *error_type,
			  const char *error, const struct trace_fields *fields)
{
}

/**
 * @brief Reads a variable from a given environment or from the process one.
 *
 * @param environment  Variables (values are `const char *`), or NULL.
 * @param name         Variable name.
 * @return The value, or NULL when it is not set.
 */

static const char *env_lookup(const struct sp_map *environment, const char *name)
{
	if (!environment)
		return sp_env_get(name, NULL);

	return static_cast<const char*>(sp_map_get(environment, name));
}

/**
 * @brief Tells whether SPEAR_TRACE asks for tracing.
 *
 * @param environment  Variables to read (values are `const char *`); NULL for
 *                     the process environment.
 * @return true when the variable is "1", "true", "yes" or "on", in any case.
 */

bool tracing_tracing_enabled(const struct sp_map *environment)
{
	char *value = sp_lower(sp_strip(sp_or(env_lookup(environment, "SPEAR_TRACE"), "")));

	return sp_streq(value, "1") || sp_streq(value, "true") || sp_streq(value, "yes") ||
	       sp_streq(value, "on");
}

/**
 * @brief Creates the emitter the environment asks for.
 *
 * @param default_path  Trace file used when SPEAR_TRACE_FILE names none.
 * @param environment   Variables to read (values are `const char *`); NULL
 *                      for the process environment.
 * @return An emitter writing JSONL when tracing is enabled, else a disabled one.
 */

struct trace_emitter *tracing_create_trace_emitter(const char *default_path,
						   const struct sp_map *environment)
{
	const char *path;

	if (!tracing_tracing_enabled(environment))
		return trace_emitter_new(&null_trace_recorder_new()->base);

	path = env_lookup(environment, "SPEAR_TRACE_FILE");

	if (sp_empty(path))
		path = default_path;

	return trace_emitter_new(&jsonl_trace_recorder_new(path)->base);
}
