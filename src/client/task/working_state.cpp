/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provider-neutral, event-reduced truth for one agent task: the events, the
 * reducer that applies each of them once, and the replay that rebuilds the
 * state from its persisted event log.
 */

#include <client/task/working_state.h>

#include <time.h>

#include <common/sp_hash.h>

SP_EXC_DEFINE(WorkingStateError, ValueError);
SP_EXC_DEFINE(DuplicateEventError, WorkingStateError);
SP_EXC_DEFINE(StateTransitionError, WorkingStateError);
SP_EXC_DEFINE(SerializationError, WorkingStateError);

static const char *const state_source_names[] = {
	"user", "harness", "tool_runtime", "retrieval", "model",
};

static const char *const state_event_type_names[] = {
	"task_started",
	"objective_recorded",
	"constraint_recorded",
	"acceptance_criterion_recorded",
	"plan_step_added",
	"plan_step_updated",
	"plan_step_revised",
	"discovery_recorded",
	"decision_recorded",
	"file_read",
	"file_modified",
	"file_created",
	"file_deleted",
	"action_succeeded",
	"action_failed",
	"action_cancelled",
	"failure_resolved",
	"verification_recorded",
	"review_recorded",
	"checkpoint_recorded",
	"checkpoint_status_updated",
	"round_started",
	"retry_recorded",
	"repeated_action_recorded",
	"verification_reprompt_recorded",
	"budget_reached",
	"task_completed",
	"task_failed",
	"task_interrupted",
	"task_resumed",
	"budget_exhausted",
};

static const char *const terminal_status_names[] = {
	"running", "completed", "failed", "interrupted", "budget_exhausted",
};

static const char *const plan_step_status_names[] = {
	"pending", "active", "completed", "blocked", "skipped",
};

static const char *const action_kind_names[] = { "model", "tool", "command" };

static const char *const action_status_names[] = { "succeeded", "failed", "cancelled" };

static const char *const verification_outcome_names[] = { "not_run", "passed", "failed" };

/**
 * @brief Finds a wire value in a table of enumerator names.
 *
 * @param names  Names, indexed by enumerator.
 * @param count  Number of names.
 * @param text   Wire value; may be NULL.
 * @return The enumerator, or -1 when text names none.
 */

static int enum_lookup(const char *const *names, size_t count, const char *text)
{
	size_t i;

	if (!text)
		return -1;

	for (i = 0; i < count; i++) {
		if (strcmp(names[i], text) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * @brief The wire value of a state source.
 *
 * @param source  Source to name.
 * @return Its lower-case name, e.g. "tool_runtime".
 */

const char *state_source_str(enum state_source source)
{
	return state_source_names[source];
}

/**
 * @brief Reads a state source from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the source on success.
 * @return False when text names no source.
 */

bool state_source_parse(const char *text, enum state_source *out)
{
	int found = enum_lookup(state_source_names, SP_ARRAY_LEN(state_source_names), text);

	if (found < 0)
		return false;

	*out = (enum state_source)found;

	return true;
}

/**
 * @brief The wire value of an event type.
 *
 * @param type  Event type to name.
 * @return Its lower-case name, e.g. "plan_step_added".
 */

const char *state_event_type_str(enum state_event_type type)
{
	if ((size_t)type >= SP_ARRAY_LEN(state_event_type_names))
		return "unknown";

	return state_event_type_names[type];
}

/**
 * @brief Reads an event type from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the type on success.
 * @return False when text names no event type.
 */

bool state_event_type_parse(const char *text, enum state_event_type *out)
{
	int found = enum_lookup(state_event_type_names, SP_ARRAY_LEN(state_event_type_names),
				text);

	if (found < 0)
		return false;

	*out = (enum state_event_type)found;

	return true;
}

/**
 * @brief The wire value of a terminal status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "budget_exhausted".
 */

const char *terminal_status_str(enum terminal_status status)
{
	return terminal_status_names[status];
}

/**
 * @brief Reads a terminal status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no terminal status.
 */

bool terminal_status_parse(const char *text, enum terminal_status *out)
{
	int found = enum_lookup(terminal_status_names, SP_ARRAY_LEN(terminal_status_names), text);

	if (found < 0)
		return false;

	*out = (enum terminal_status)found;

	return true;
}

/**
 * @brief The wire value of a plan step status.
 *
 * @param status  Status to name.
 * @return Its lower-case name, e.g. "active".
 */

const char *plan_step_status_str(enum plan_step_status status)
{
	return plan_step_status_names[status];
}

/**
 * @brief Reads a plan step status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no plan step status.
 */

bool plan_step_status_parse(const char *text, enum plan_step_status *out)
{
	int found = enum_lookup(plan_step_status_names, SP_ARRAY_LEN(plan_step_status_names),
				text);

	if (found < 0)
		return false;

	*out = (enum plan_step_status)found;

	return true;
}

/**
 * @brief The wire value of an action kind.
 *
 * @param kind  Kind to name.
 * @return "model", "tool" or "command".
 */

const char *action_kind_str(enum action_kind kind)
{
	return action_kind_names[kind];
}

/**
 * @brief Reads an action kind from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the kind on success.
 * @return False when text names no action kind.
 */

bool action_kind_parse(const char *text, enum action_kind *out)
{
	int found = enum_lookup(action_kind_names, SP_ARRAY_LEN(action_kind_names), text);

	if (found < 0)
		return false;

	*out = (enum action_kind)found;

	return true;
}

/**
 * @brief The wire value of an action status.
 *
 * @param status  Status to name.
 * @return "succeeded", "failed" or "cancelled".
 */

const char *action_status_str(enum action_status status)
{
	return action_status_names[status];
}

/**
 * @brief Reads an action status from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the status on success.
 * @return False when text names no action status.
 */

bool action_status_parse(const char *text, enum action_status *out)
{
	int found = enum_lookup(action_status_names, SP_ARRAY_LEN(action_status_names), text);

	if (found < 0)
		return false;

	*out = (enum action_status)found;

	return true;
}

/**
 * @brief The wire value of a verification outcome.
 *
 * @param outcome  Outcome to name.
 * @return "not_run", "passed" or "failed".
 */

const char *verification_outcome_str(enum verification_outcome outcome)
{
	return verification_outcome_names[outcome];
}

/**
 * @brief Reads a verification outcome from its wire value.
 *
 * @param text  Wire value; may be NULL.
 * @param out   Receives the outcome on success.
 * @return False when text names no verification outcome.
 */

bool verification_outcome_parse(const char *text, enum verification_outcome *out)
{
	int found = enum_lookup(verification_outcome_names,
				SP_ARRAY_LEN(verification_outcome_names), text);

	if (found < 0)
		return false;

	*out = (enum verification_outcome)found;

	return true;
}

/**
 * @brief Generates an identifier nobody can guess or collide with.
 *
 * @param prefix  What the identifier names, e.g. "stateevt".
 * @return "<prefix>_<32 hexadecimal digits>".
 */

static char *opaque_id(const char *prefix)
{
	return sp_fmt("%s_%s", prefix, sp_uuid4_hex());
}

/**
 * @brief The current UTC time, ISO 8601 with milliseconds and a +00:00 offset.
 *
 * @return The timestamp, e.g. "2026-01-31T08:15:30.123+00:00".
 */

static char *timestamp(void)
{
	struct timespec now;
	struct tm utc;

	clock_gettime(CLOCK_REALTIME, &now);
	gmtime_r(&now.tv_sec, &utc);

	return sp_fmt("%04d-%02d-%02dT%02d:%02d:%02d.%03ld+00:00", utc.tm_year + 1900,
		      utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
		      now.tv_nsec / 1000000L);
}

/**
 * @brief Reads the monotonic clock.
 *
 * @return Nanoseconds since an arbitrary fixed point.
 */

static int64_t monotonic_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

/**
 * @brief Reads a mandatory text field of an event payload, stripped.
 *
 * @param data  Event payload.
 * @param name  Field name.
 * @return The stripped text; NULL with a pending error.
 * @exception StateTransitionError when the field is absent, not text, or blank.
 */

static const char *required_text(const sp_val *data, const char *name)
{
	const sp_val *value = spv_get(data, name);
	const char *text;

	if (!spv_is_str(value))
		return static_cast<const char*>(sp_raise(&StateTransitionError, "%s must be a non-empty string", name));

	text = sp_strip(spv_as_str(value));

	if (!*text)
		return static_cast<const char*>(sp_raise(&StateTransitionError, "%s must be a non-empty string", name));

	return text;
}

/**
 * @brief Reads an optional text field of an event payload, stripped.
 *
 * @param data  Event payload.
 * @param name  Field name.
 * @param out   Receives the stripped text, or NULL when absent, null or blank.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the field holds something other than text.
 */

static int optional_text(const sp_val *data, const char *name, const char **out)
{
	const sp_val *value = spv_get(data, name);
	const char *text;

	*out = NULL;

	if (spv_is_none(value))
		return 0;

	if (!spv_is_str(value))
		return SP_RAISE_INT(&StateTransitionError, "%s must be a string or null", name);

	text = sp_strip(spv_as_str(value));

	if (*text)
		*out = text;

	return 0;
}

/**
 * @brief Reads a mandatory integer field of an event payload.
 *
 * @param data     Event payload.
 * @param name     Field name.
 * @param minimum  Smallest value accepted.
 * @param out      Receives the value.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the field is not a real int or is too small.
 */

static int required_int(const sp_val *data, const char *name, int64_t minimum, int64_t *out)
{
	const sp_val *value = spv_get(data, name);

	/* A bool is its own kind here, so it is refused with everything else. */

	if (!spv_is_int(value) || value->u.i < minimum)
		return SP_RAISE_INT(&StateTransitionError, "%s must be an integer >= %lld", name,
				    (long long)minimum);

	*out = value->u.i;

	return 0;
}

/**
 * @brief Reads a field holding a list of non-blank strings; absent reads as empty.
 *
 * @param data  Event payload.
 * @param name  Field name.
 * @return The strings as written; NULL with a pending error.
 * @exception StateTransitionError when the field is not such a list.
 */

static struct sp_strv *string_tuple(const sp_val *data, const char *name)
{
	struct sp_strv *found = sp_strv_new();
	const sp_val *value;
	sp_val *item;

	if (!spv_has(data, name))
		return found;

	value = spv_get(data, name);

	if (!spv_is_list(value))
		goto invalid;

	SPV_LIST_FOREACH(value, item) {
		if (!spv_is_str(item) || !*sp_strip(spv_as_str(item)))
			goto invalid;

		sp_strv_push(found, spv_as_str(item));
	}

	return found;

invalid:
	return static_cast<struct sp_strv*>(sp_raise(&StateTransitionError, "%s must be a list of non-empty strings", name));
}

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
				    const char *event_id, const char *timestamp_text,
				    const sp_val *monotonic)
{
	struct state_event *event;
	const char *reason;
	char *text;

	if (!event_id)
		event_id = opaque_id("stateevt");

	if (sp_empty(task_id))
		return static_cast<struct state_event*>(sp_raise(&StateTransitionError, "event task_id must be a non-empty string"));

	if (!*event_id)
		return static_cast<struct state_event*>(sp_raise(&StateTransitionError, "event_id must be a non-empty string"));

	if (data && !spv_is_dict(data))
		return static_cast<struct state_event*>(sp_raise(&StateTransitionError, "event data must be a mapping"));

	/*
	 * The JSON round trip gives the event an independent, JSON-compatible
	 * payload instead of a view of the caller's mutable data. NaN and the
	 * infinities are refused: JSONL consumers need not accept them.
	 */

	text = sp_json_dumps_ex(data ? data : spv_dict(), SP_JSON_UNICODE | SP_JSON_NO_NAN, -1);

	if (!text) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError) &&
		    !sp_err_is(&OverflowError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<struct state_event*>(sp_raise(&StateTransitionError, "event data is not JSON-compatible: %s",
				reason));
	}

	event = SP_NEW(struct state_event);
	event->event_type = event_type;
	event->task_id = sp_strdup(task_id);
	event->source = source;
	event->data = sp_json_loads(text);
	event->event_id = sp_strdup(event_id);
	event->timestamp = timestamp_text ? sp_strdup(timestamp_text) : timestamp();
	event->monotonic_ns = monotonic ? spv_as_int(monotonic, 0) : monotonic_ns();

	if (!event->data && sp_err())
		return NULL;

	return event;
}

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
				       enum state_source source, const sp_val *data)
{
	return state_event_new(event_type, task_id, source, data, NULL, NULL, NULL);
}

/**
 * @brief The event as a dict, for the event log.
 *
 * @param self  Event.
 * @return {"event_id", "event_type", "task_id", "source", "timestamp",
 *         "monotonic_ns", "data"}; NULL with a pending error.
 * @exception SerializationError when the payload is not JSON-compatible.
 */

sp_val *state_event_to_val(const struct state_event *self)
{
	const char *reason;
	sp_val *data;
	char *text;

	text = sp_json_dumps_ex(self->data, SP_JSON_UNICODE, -1);
	data = text ? sp_json_loads(text) : NULL;

	if (sp_err()) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError) &&
		    !sp_err_is(&OverflowError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&SerializationError, "event data is not JSON-compatible: %s",
				reason));
	}

	return spv_dict_of("event_id", spv_str(self->event_id),
			   "event_type", spv_str(state_event_type_str(self->event_type)),
			   "task_id", spv_str(self->task_id),
			   "source", spv_str(state_source_str(self->source)),
			   "timestamp", spv_str(self->timestamp),
			   "monotonic_ns", spv_int(self->monotonic_ns),
			   "data", data, NULL);
}

/**
 * @brief Restores an event from its dict form.
 *
 * @param raw  What state_event_to_val() produced; unknown keys are ignored.
 * @return The event; NULL with a pending error.
 * @exception SerializationError when raw is not a dict, a field is missing or
 *            mistyped, or the event fails validation.
 */

struct state_event *state_event_from_val(const sp_val *raw)
{
	static const char *const required[] = {
		"event_type", "source", "task_id", "event_id", "timestamp", "monotonic_ns",
	};
	enum state_event_type event_type = STATE_EVENT_TYPE_TASK_STARTED;
	enum state_source source = STATE_SOURCE_USER;
	const sp_val *task_id, *event_id, *timestamp_val, *monotonic, *data;
	struct state_event *event;
	const char *reason;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event must be an object"));

	/* The fields are looked up in order; the first failure names the event's fault. */

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		const sp_val *value = spv_get(raw, required[i]);

		if (!spv_has(raw, required[i]))
			return static_cast<struct state_event*>(sp_raise(&SerializationError, "malformed state event: '%s'",
					required[i]));

		if (i == 0 && !state_event_type_parse(spv_as_str(value), &event_type))
			return static_cast<struct state_event*>(sp_raise(&SerializationError,
					"malformed state event: %s is not a valid StateEventType",
					spv_repr(value)));

		if (i == 1 && !state_source_parse(spv_as_str(value), &source))
			return static_cast<struct state_event*>(sp_raise(&SerializationError,
					"malformed state event: %s is not a valid StateSource",
					spv_repr(value)));
	}

	task_id = spv_get(raw, "task_id");
	event_id = spv_get(raw, "event_id");
	timestamp_val = spv_get(raw, "timestamp");
	monotonic = spv_get(raw, "monotonic_ns");
	data = spv_has(raw, "data") ? spv_get(raw, "data") : spv_dict();

	if (!spv_is_str(timestamp_val) || !*spv_as_str(timestamp_val))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event timestamp must be a non-empty string"));

	if (!spv_is_int(monotonic))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event monotonic_ns must be an integer"));

	/*
	 * Construction validates the payload again; a rejection here is a
	 * deserialization failure, not a live transition failure.
	 */

	if (!spv_is_str(task_id))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event task_id must be a non-empty string"));

	if (!spv_is_str(event_id))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event_id must be a non-empty string"));

	if (!spv_is_dict(data))
		return static_cast<struct state_event*>(sp_raise(&SerializationError, "event data must be a mapping"));

	event = state_event_new(event_type, spv_as_str(task_id), source, data,
				spv_as_str(event_id), spv_as_str(timestamp_val), monotonic);

	if (!event && sp_err_is(&WorkingStateError)) {
		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<struct state_event*>(sp_raise(&SerializationError, "%s", reason));
	}

	return event;
}

/**
 * @brief A plan step with the defaults: pending, no evidence, no dependencies.
 *
 * @return The step; step_id and description are for the caller to fill.
 */

struct plan_step *plan_step_new(void)
{
	struct plan_step *step = SP_NEW(struct plan_step);

	step->step_id = "";
	step->description = "";
	step->status = PLAN_STEP_STATUS_PENDING;
	step->evidence_action_ids = sp_strv_new();
	step->dependencies = sp_strv_new();
	step->completion_criteria = sp_strv_new();
	step->requires_evidence = false;

	return step;
}

/**
 * @brief An empty plan revision record.
 *
 * @return The record, for the caller to fill.
 */

struct plan_revision *plan_revision_new(void)
{
	struct plan_revision *revision = SP_NEW(struct plan_revision);

	revision->step_id = "";
	revision->prior_description = "";
	revision->revised_description = "";
	revision->reason = "";
	revision->event_id = "";
	revision->timestamp = "";

	return revision;
}

/**
 * @brief An empty discovery.
 *
 * @return The record, for the caller to fill.
 */

struct discovery *discovery_new(void)
{
	struct discovery *found = SP_NEW(struct discovery);

	found->summary = "";

	return found;
}

/**
 * @brief An empty decision.
 *
 * @return The record, for the caller to fill.
 */

struct working_state_decision *working_state_decision_new(void)
{
	struct working_state_decision *decision = SP_NEW(struct working_state_decision);

	decision->summary = "";

	return decision;
}

/**
 * @brief An empty action record.
 *
 * @return The record, for the caller to fill.
 */

struct action_record *action_record_new(void)
{
	struct action_record *record = SP_NEW(struct action_record);

	record->action_id = "";
	record->name = "";
	record->event_id = "";
	record->timestamp = "";

	return record;
}

/**
 * @brief An empty, unresolved failure record.
 *
 * @return The record, for the caller to fill.
 */

struct failure_record *failure_record_new(void)
{
	struct failure_record *record = SP_NEW(struct failure_record);

	record->failure_id = "";
	record->category = "";
	record->summary = "";
	record->event_id = "";
	record->timestamp = "";

	return record;
}

/**
 * @brief A verification record with the defaults: unknown category and coverage.
 *
 * @return The record, for the caller to fill.
 */

struct verification_record *verification_record_new(void)
{
	struct verification_record *record = SP_NEW(struct verification_record);

	record->verification_id = "";
	record->kind = "";
	record->event_id = "";
	record->timestamp = "";
	record->category = "unknown";
	record->coverage = "unknown";

	return record;
}

/**
 * @brief An empty review record.
 *
 * @return The record, for the caller to fill.
 */

struct review_record *review_record_new(void)
{
	struct review_record *record = SP_NEW(struct review_record);

	record->review_id = "";
	record->verdict = "";
	record->event_id = "";
	record->timestamp = "";

	return record;
}

/**
 * @brief Whether a source may assert a file fact: only the tool runtime observes files.
 *
 * @param source  Source of the event.
 * @return True for the tool runtime.
 */

static bool grounded_file_source(enum state_source source)
{
	return source == STATE_SOURCE_TOOL_RUNTIME;
}

/**
 * @brief Whether a source may assert a discovery or plan progress.
 *
 * @param source  Source of the event.
 * @return True for the harness, the tool runtime and retrieval; never the model.
 */

static bool grounded_fact_source(enum state_source source)
{
	return source == STATE_SOURCE_HARNESS || source == STATE_SOURCE_TOOL_RUNTIME ||
	       source == STATE_SOURCE_RETRIEVAL;
}

/**
 * @brief Whether a source may assert an action or a verification.
 *
 * @param source  Source of the event.
 * @return True for the harness and the tool runtime.
 */

static bool grounded_action_source(enum state_source source)
{
	return source == STATE_SOURCE_HARNESS || source == STATE_SOURCE_TOOL_RUNTIME;
}

/**
 * @brief An empty state for a task, before its TASK_STARTED event.
 *
 * @param task_id  Identifier of the task.
 * @return The state; NULL with a pending error.
 * @exception StateTransitionError when task_id is empty.
 */

struct working_state *working_state_new(const char *task_id)
{
	struct working_state *state;

	if (sp_empty(task_id))
		return static_cast<struct working_state*>(sp_raise(&StateTransitionError, "task_id must be a non-empty string"));

	state = SP_NEW(struct working_state);
	state->task_id = sp_strdup(task_id);
	state->objective = "";
	state->user_constraints = sp_strv_new();
	state->acceptance_criteria = sp_strv_new();
	state->plan_steps = sp_map_new();
	state->plan_revisions = sp_vec_new();
	state->discoveries = sp_vec_new();
	state->decisions = sp_vec_new();
	state->files_read = sp_set_new();
	state->modified_files = sp_set_new();
	state->created_files = sp_set_new();
	state->deleted_files = sp_set_new();
	state->actions = sp_vec_new();
	state->failures = sp_map_new();
	state->verifications = sp_vec_new();
	state->reviews = sp_vec_new();
	state->mutation_action_ids = sp_set_new();
	state->terminal_status = TERMINAL_STATUS_RUNNING;
	state->events = sp_vec_new();
	state->applied_event_ids = sp_set_new();

	return state;
}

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
					  const sp_val *max_tool_actions)
{
	struct working_state *state = working_state_new(task_id);
	struct state_event *event;

	if (!state)
		return NULL;

	event = state_event_create(STATE_EVENT_TYPE_TASK_STARTED, task_id, STATE_SOURCE_USER,
				   spv_dict_of("objective", spv_str(objective),
					       "max_model_rounds", spv_copy(max_model_rounds),
					       "max_tool_actions", spv_copy(max_tool_actions),
					       NULL));

	if (!event || working_state_apply(state, event) < 0)
		return NULL;

	return state;
}

/**
 * @brief Lists the plan steps holding one status, in plan order.
 *
 * @param self    State.
 * @param status  Status wanted.
 * @return The steps (struct plan_step *).
 */

static struct sp_vec *steps_with_status(const struct working_state *self,
					enum plan_step_status status)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->plan_steps->len; i++) {
		struct plan_step *step = static_cast<struct plan_step*>(self->plan_steps->entries[i].value);

		if (step->status == status)
			sp_vec_push(found, step);
	}

	return found;
}

/**
 * @brief The plan steps already completed, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_completed_steps(const struct working_state *self)
{
	return steps_with_status(self, PLAN_STEP_STATUS_COMPLETED);
}

/**
 * @brief The plan steps not started yet, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_pending_steps(const struct working_state *self)
{
	return steps_with_status(self, PLAN_STEP_STATUS_PENDING);
}

/**
 * @brief The plan steps that are blocked, in plan order.
 *
 * @param self  State.
 * @return The steps (struct plan_step *).
 */

struct sp_vec *working_state_blocked_steps(const struct working_state *self)
{
	return steps_with_status(self, PLAN_STEP_STATUS_BLOCKED);
}

/**
 * @brief The one active plan step.
 *
 * @param self  State.
 * @return The step, or NULL when none is active.
 */

struct plan_step *working_state_current_step(const struct working_state *self)
{
	size_t i;

	for (i = 0; i < self->plan_steps->len; i++) {
		struct plan_step *step = static_cast<struct plan_step*>(self->plan_steps->entries[i].value);

		if (step->status == PLAN_STEP_STATUS_ACTIVE)
			return step;
	}

	return NULL;
}

/**
 * @brief The recorded failures nothing has resolved yet.
 *
 * @param self  State.
 * @return The failures (struct failure_record *), in recording order.
 */

struct sp_vec *working_state_unresolved_failures(const struct working_state *self)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->failures->len; i++) {
		struct failure_record *failure = static_cast<struct failure_record*>(self->failures->entries[i].value);

		if (!failure->resolved)
			sp_vec_push(found, failure);
	}

	return found;
}

/**
 * @brief What the latest verification of the current mutation generation said.
 *
 * Older generations describe code that has since changed, and a verification
 * whose coverage is "none" covers nothing: neither counts.
 *
 * @param self  State.
 * @return The outcome, NOT_RUN when no verification counts.
 */

enum verification_outcome working_state_verification_outcome(const struct working_state *self)
{
	enum verification_outcome outcome = VERIFICATION_OUTCOME_NOT_RUN;
	size_t i;

	/*
	 * Only verifications covering the current mutation generation count;
	 * anything older describes code that has since changed.
	 */

	for (i = 0; i < self->verifications->len; i++) {
		struct verification_record *item =
			SP_VEC_AT(struct verification_record, self->verifications, i);

		if (item->mutation_generation == self->mutation_generation &&
		    !sp_streq(item->coverage, "none"))
			outcome = item->outcome;
	}

	return outcome;
}

/**
 * @brief The latest review of the current mutation generation.
 *
 * @param self  State.
 * @return The review, or NULL when the current generation was not reviewed.
 */

struct review_record *working_state_current_review(const struct working_state *self)
{
	size_t i;

	for (i = self->reviews->len; i > 0; i--) {
		struct review_record *item = SP_VEC_AT(struct review_record, self->reviews, i - 1);

		if (item->mutation_generation == self->mutation_generation)
			return item;
	}

	return NULL;
}

/**
 * @brief Whether the current generation was accepted without blockers.
 *
 * @param self  State.
 * @return True when the current review's verdict is "accept" with no blocking finding.
 */

bool working_state_current_review_accepted(const struct working_state *self)
{
	struct review_record *review = working_state_current_review(self);

	return review && sp_streq(review->verdict, "accept") && review->blocking_count == 0;
}

/**
 * @brief Every file the task read, changed or made a discovery about.
 *
 * @param self  State.
 * @return A fresh set of paths.
 */

struct sp_set *working_state_relevant_files(const struct working_state *self)
{
	struct sp_set *paths = sp_set_copy(self->files_read);
	size_t i;

	sp_set_update(paths, self->modified_files);
	sp_set_update(paths, self->created_files);
	sp_set_update(paths, self->deleted_files);

	for (i = 0; i < self->discoveries->len; i++) {
		struct discovery *item = SP_VEC_AT(struct discovery, self->discoveries, i);

		if (!sp_empty(item->file_path))
			sp_set_add(paths, item->file_path);
	}

	return paths;
}

/**
 * @brief Copies a plan step, so a recorded step is replaced and never edited.
 *
 * @param step  Step to copy.
 * @return The copy; its lists are shared with the original.
 */

static struct plan_step *plan_step_copy(const struct plan_step *step)
{
	struct plan_step *copy = SP_NEW(struct plan_step);

	*copy = *step;

	return copy;
}

/**
 * @brief Whether another plan step than the named one is active.
 *
 * @param self     State.
 * @param step_id  Step that may be active without counting.
 * @return True when a different step is active.
 */

static bool other_step_active(const struct working_state *self, const char *step_id)
{
	size_t i;

	for (i = 0; i < self->plan_steps->len; i++) {
		struct plan_step *item = static_cast<struct plan_step*>(self->plan_steps->entries[i].value);

		if (item->status == PLAN_STEP_STATUS_ACTIVE && !sp_streq(item->step_id, step_id))
			return true;
	}

	return false;
}

/**
 * @brief Finds a recorded action by its identifier.
 *
 * @param self       State.
 * @param action_id  Identifier wanted.
 * @return The action, or NULL when none was recorded under it.
 */

static struct action_record *find_action(const struct working_state *self, const char *action_id)
{
	size_t i;

	for (i = 0; i < self->actions->len; i++) {
		struct action_record *item = SP_VEC_AT(struct action_record, self->actions, i);

		if (sp_streq(item->action_id, action_id))
			return item;
	}

	return NULL;
}

/**
 * @brief Whether a payload field is absent, null, or a real int of at least a minimum.
 *
 * @param value    The field's value.
 * @param minimum  Smallest int accepted.
 * @return True when the value is acceptable.
 */

static bool null_or_int_from(const sp_val *value, int64_t minimum)
{
	return spv_is_none(value) || (spv_is_int(value) && value->u.i >= minimum);
}

/**
 * @brief Applies a PLAN_STEP_UPDATED event: one step moves to another status.
 *
 * @param self   State.
 * @param event  The event.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the source, the step, the transition
 *            or the evidence is not acceptable.
 */

static int update_plan_step(struct working_state *self, const struct state_event *event)
{
	const sp_val *data = event->data;
	struct sp_strv *evidence = sp_strv_new();
	enum plan_step_status status;
	struct plan_step *step, *updated;
	const sp_val *raw_evidence;
	const char *step_id;
	bool allowed;
	sp_val *item;
	size_t i;

	if (!grounded_fact_source(event->source))
		return SP_RAISE_INT(&StateTransitionError,
				    "plan progress requires grounded harness/runtime evidence");

	step_id = required_text(data, "step_id");

	if (!step_id)
		return -1;

	step = static_cast<struct plan_step*>(sp_map_get(self->plan_steps, step_id));

	if (!step)
		return SP_RAISE_INT(&StateTransitionError, "unknown plan step: %s", step_id);

	if (!plan_step_status_parse(spv_as_str(spv_get(data, "status")), &status))
		return SP_RAISE_INT(&StateTransitionError, "invalid plan step status");

	/*
	 * COMPLETED and SKIPPED are terminal: a step cannot be reopened, which
	 * is what keeps the evidence attached to it meaningful.
	 */

	switch (step->status) {
	case PLAN_STEP_STATUS_PENDING:
		allowed = status == PLAN_STEP_STATUS_ACTIVE || status == PLAN_STEP_STATUS_BLOCKED ||
			  status == PLAN_STEP_STATUS_SKIPPED;
		break;
	case PLAN_STEP_STATUS_ACTIVE:
		allowed = status == PLAN_STEP_STATUS_COMPLETED ||
			  status == PLAN_STEP_STATUS_BLOCKED || status == PLAN_STEP_STATUS_SKIPPED;
		break;
	case PLAN_STEP_STATUS_BLOCKED:
		allowed = status == PLAN_STEP_STATUS_ACTIVE || status == PLAN_STEP_STATUS_SKIPPED;
		break;
	default:
		allowed = false;
		break;
	}

	if (!allowed)
		return SP_RAISE_INT(&StateTransitionError, "invalid plan transition: %s -> %s",
				    plan_step_status_str(step->status),
				    plan_step_status_str(status));

	if (status == PLAN_STEP_STATUS_ACTIVE && other_step_active(self, step_id))
		return SP_RAISE_INT(&StateTransitionError, "only one plan step may be active");

	if (spv_has(data, "evidence_action_ids")) {
		raw_evidence = spv_get(data, "evidence_action_ids");

		if (!spv_is_list(raw_evidence))
			goto bad_evidence;

		SPV_LIST_FOREACH(raw_evidence, item) {
			if (!spv_is_str(item) || !*spv_as_str(item))
				goto bad_evidence;

			sp_strv_push(evidence, spv_as_str(item));
		}
	}

	if (status == PLAN_STEP_STATUS_ACTIVE) {
		for (i = 0; i < step->dependencies->len; i++) {
			struct plan_step *needed =
				static_cast<struct plan_step*>(sp_map_get(self->plan_steps, step->dependencies->items[i]));

			if (needed->status != PLAN_STEP_STATUS_COMPLETED &&
			    needed->status != PLAN_STEP_STATUS_SKIPPED)
				return SP_RAISE_INT(&StateTransitionError,
						    "plan step dependencies are incomplete");
		}
	}

	if (status == PLAN_STEP_STATUS_COMPLETED && step->requires_evidence) {
		struct sp_set *grounded = sp_set_new();

		if (event->source == STATE_SOURCE_MODEL || evidence->len == 0)
			return SP_RAISE_INT(&StateTransitionError,
					    "grounded plan completion requires evidence");

		/*
		 * Only outcomes something other than the model observed can
		 * serve as evidence: a successful action, a discovery it
		 * produced, a passing verification, an accepted review.
		 */

		for (i = 0; i < self->actions->len; i++) {
			struct action_record *action =
				SP_VEC_AT(struct action_record, self->actions, i);

			if (action->status == ACTION_STATUS_SUCCEEDED)
				sp_set_add(grounded, action->action_id);
		}

		for (i = 0; i < self->discoveries->len; i++) {
			struct discovery *found = SP_VEC_AT(struct discovery, self->discoveries, i);

			if (!sp_empty(found->action_id))
				sp_set_add(grounded, found->action_id);
		}

		for (i = 0; i < self->verifications->len; i++) {
			struct verification_record *record =
				SP_VEC_AT(struct verification_record, self->verifications, i);

			if (record->outcome != VERIFICATION_OUTCOME_PASSED)
				continue;

			sp_set_add(grounded, record->verification_id);

			if (!sp_empty(record->action_id))
				sp_set_add(grounded, record->action_id);
		}

		for (i = 0; i < self->reviews->len; i++) {
			struct review_record *review =
				SP_VEC_AT(struct review_record, self->reviews, i);

			if (sp_streq(review->verdict, "accept") && review->blocking_count == 0)
				sp_set_add(grounded, review->review_id);
		}

		for (i = 0; i < evidence->len; i++) {
			if (!sp_set_has(grounded, evidence->items[i]))
				return SP_RAISE_INT(&StateTransitionError,
						    "plan completion references ungrounded evidence");
		}
	}

	updated = plan_step_copy(step);
	updated->status = status;
	updated->evidence_action_ids = evidence;
	sp_map_set(self->plan_steps, step_id, updated);

	return 0;

bad_evidence:
	return SP_RAISE_INT(&StateTransitionError, "evidence_action_ids must be a list of strings");
}

/**
 * @brief Applies a file event: a path was read, modified, created or deleted.
 *
 * Every file fact names the action that produced it, so the file sets can
 * never drift from the actions actually recorded.
 *
 * @param self   State.
 * @param event  The event.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the source is not the tool runtime, or
 *            the action is unknown or cannot have mutated a file.
 */

static int record_file_event(struct working_state *self, const struct state_event *event)
{
	struct action_record *action;
	const char *path, *action_id;

	if (!grounded_file_source(event->source))
		return SP_RAISE_INT(&StateTransitionError,
				    "file state requires grounded tool-runtime evidence");

	path = required_text(event->data, "path");

	if (!path)
		return -1;

	action_id = required_text(event->data, "action_id");

	if (!action_id)
		return -1;

	action = find_action(self, action_id);

	if (!action)
		return SP_RAISE_INT(&StateTransitionError,
				    "file state must reference a recorded runtime action");

	if (event->event_type != STATE_EVENT_TYPE_FILE_READ &&
	    (action->kind != ACTION_KIND_TOOL || action->status != ACTION_STATUS_SUCCEEDED))
		return SP_RAISE_INT(&StateTransitionError,
				    "file mutation requires a successful grounded tool action");

	/*
	 * A path holds one status at a time: creating undoes a deletion, and
	 * deleting withdraws the creation and any modification claimed for it.
	 */

	if (event->event_type == STATE_EVENT_TYPE_FILE_READ) {
		sp_set_add(self->files_read, path);
	} else if (event->event_type == STATE_EVENT_TYPE_FILE_MODIFIED) {
		sp_set_add(self->modified_files, path);
	} else if (event->event_type == STATE_EVENT_TYPE_FILE_CREATED) {
		sp_set_add(self->created_files, path);
		sp_set_del(self->deleted_files, path);
	} else {
		sp_set_add(self->deleted_files, path);
		sp_set_del(self->created_files, path);
		sp_set_del(self->modified_files, path);
	}

	/*
	 * The generation counts mutating actions, not mutated paths, so one
	 * action touching several files still advances it exactly once.
	 */

	if (event->event_type != STATE_EVENT_TYPE_FILE_READ &&
	    sp_set_add(self->mutation_action_ids, action_id))
		self->mutation_generation++;

	return 0;
}

/**
 * @brief Applies an action event: a model turn, tool call or command ended.
 *
 * @param self   State.
 * @param event  The event.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the source is not grounded, the action
 *            was already recorded, or its payload contradicts the event kind.
 */

static int record_action(struct working_state *self, const struct state_event *event)
{
	const sp_val *data = event->data;
	const sp_val *round_number, *output_chars, *exit_code;
	const char *action_id, *expected, *name, *summary, *category;
	const char *failure_category = NULL;
	struct action_record *record;
	enum action_status status;
	enum action_kind kind;

	if (!grounded_action_source(event->source))
		return SP_RAISE_INT(&StateTransitionError,
				    "actions require grounded harness/runtime evidence");

	action_id = required_text(data, "action_id");

	if (!action_id)
		return -1;

	if (find_action(self, action_id))
		return SP_RAISE_INT(&StateTransitionError, "action already recorded: %s",
				    action_id);

	if (!action_kind_parse(spv_as_str(spv_get(data, "kind")), &kind))
		return SP_RAISE_INT(&StateTransitionError, "invalid action kind");

	if (event->event_type == STATE_EVENT_TYPE_ACTION_SUCCEEDED) {
		status = ACTION_STATUS_SUCCEEDED;
		expected = "ok";
	} else if (event->event_type == STATE_EVENT_TYPE_ACTION_FAILED) {
		status = ACTION_STATUS_FAILED;
		expected = "failed";
	} else {
		status = ACTION_STATUS_CANCELLED;
		expected = "cancelled";
	}

	/*
	 * The event kind and the status the runtime actually observed must
	 * agree, so a mislabelled event cannot record a success that failed.
	 */

	if (!sp_streq(spv_as_str(spv_get(data, "observed_status")), expected))
		return SP_RAISE_INT(&StateTransitionError, "%s requires observed_status=%s",
				    state_event_type_str(event->event_type), sp_repr(expected));

	round_number = spv_get(data, "round_number");

	if (!null_or_int_from(round_number, 0))
		return SP_RAISE_INT(&StateTransitionError,
				    "round_number must be null or a non-negative integer");

	output_chars = spv_get(data, "output_chars");

	if (!null_or_int_from(output_chars, 0))
		return SP_RAISE_INT(&StateTransitionError,
				    "output_chars must be null or non-negative");

	exit_code = spv_get(data, "exit_code");

	if (!null_or_int_from(exit_code, INT64_MIN))
		return SP_RAISE_INT(&StateTransitionError, "exit_code must be null or an integer");

	if (kind == ACTION_KIND_COMMAND && status == ACTION_STATUS_SUCCEEDED &&
	    !spv_is_none(exit_code) && exit_code->u.i != 0)
		return SP_RAISE_INT(&StateTransitionError,
				    "a nonzero command exit cannot be successful");

	name = required_text(data, "name");

	if (!name || optional_text(data, "summary", &summary) < 0)
		return -1;

	if (status == ACTION_STATUS_FAILED) {
		if (optional_text(data, "category", &category) < 0)
			return -1;

		failure_category = category ? category : "action_failed";
	}

	record = action_record_new();
	record->action_id = action_id;
	record->kind = kind;
	record->name = name;
	record->status = status;
	record->summary = summary;
	record->round_number = spv_copy(round_number);
	record->output_chars = spv_copy(output_chars);
	record->exit_code = spv_copy(exit_code);
	record->event_id = event->event_id;
	record->timestamp = event->timestamp;
	sp_vec_push(self->actions, record);

	/*
	 * Model turns and tool work draw on separate budgets; a command is a
	 * tool action that additionally counts against the command tally.
	 */

	if (kind == ACTION_KIND_MODEL) {
		self->model_rounds++;
	} else {
		self->tool_actions++;
		self->tool_budget_used++;

		if (kind == ACTION_KIND_COMMAND)
			self->command_actions++;
	}

	/*
	 * A failed action opens a failure keyed by that action, so resolving
	 * it later needs no separate bookkeeping to find it.
	 */

	if (status == ACTION_STATUS_FAILED) {
		struct failure_record *failure = failure_record_new();

		failure->failure_id = sp_fmt("failure:%s", action_id);
		failure->action_id = action_id;
		failure->category = failure_category;
		failure->summary = record->summary ? record->summary
						   : sp_fmt("%s failed", record->name);
		failure->resolved = false;
		failure->event_id = event->event_id;
		failure->timestamp = event->timestamp;
		sp_map_set(self->failures, failure->failure_id, failure);
	}

	return 0;
}

/**
 * @brief Applies a VERIFICATION_RECORDED event.
 *
 * "Did it run" and "what did it say" have to agree in both directions, which
 * is what stops an unrun check from being recorded as a pass.
 *
 * @param self   State.
 * @param event  The event.
 * @return 0; -1 with a pending error.
 * @exception StateTransitionError when the source is not grounded or the
 *            payload is inconsistent or already recorded.
 */

static int record_verification(struct working_state *self, const struct state_event *event)
{
	const sp_val *data = event->data;
	const sp_val *executed = spv_get(data, "executed");
	const char *verification_id, *category, *coverage, *kind;
	const char *action_id, *summary, *result_reference, *command;
	int64_t generation = self->mutation_generation;
	struct verification_record *record;
	enum verification_outcome outcome;
	bool project_bench = false;
	size_t i;

	if (!grounded_action_source(event->source))
		return SP_RAISE_INT(&StateTransitionError,
				    "verification requires grounded harness/runtime evidence");

	if (!spv_is_bool(executed))
		return SP_RAISE_INT(&StateTransitionError, "verification executed must be boolean");

	if (!verification_outcome_parse(spv_as_str(spv_get(data, "outcome")), &outcome))
		return SP_RAISE_INT(&StateTransitionError, "invalid verification outcome");

	if (!executed->u.b && outcome != VERIFICATION_OUTCOME_NOT_RUN)
		return SP_RAISE_INT(&StateTransitionError,
				    "verification that did not execute cannot pass or fail");

	if (executed->u.b && outcome == VERIFICATION_OUTCOME_NOT_RUN)
		return SP_RAISE_INT(&StateTransitionError,
				    "executed verification needs a pass/fail outcome");

	verification_id = required_text(data, "verification_id");

	if (!verification_id)
		return -1;

	for (i = 0; i < self->verifications->len; i++) {
		struct verification_record *item =
			SP_VEC_AT(struct verification_record, self->verifications, i);

		if (sp_streq(item->verification_id, verification_id))
			return SP_RAISE_INT(&StateTransitionError,
					    "verification already recorded: %s", verification_id);
	}

	if (spv_has(data, "mutation_generation")) {
		const sp_val *value = spv_get(data, "mutation_generation");

		if (!spv_is_int(value) || value->u.i < 0)
			return SP_RAISE_INT(&StateTransitionError,
					    "verification mutation_generation must be non-negative");

		generation = value->u.i;
	}

	if (optional_text(data, "category", &category) < 0)
		return -1;

	if (!category) {
		category = required_text(data, "kind");

		if (!category)
			return -1;
	}

	if (optional_text(data, "coverage", &coverage) < 0)
		return -1;

	if (!coverage)
		coverage = "unknown";

	if (spv_has(data, "project_bench")) {
		const sp_val *value = spv_get(data, "project_bench");

		if (!spv_is_bool(value))
			return SP_RAISE_INT(&StateTransitionError,
					    "verification project_bench must be boolean");

		project_bench = value->u.b;
	}

	kind = required_text(data, "kind");

	if (!kind || optional_text(data, "action_id", &action_id) < 0 ||
	    optional_text(data, "summary", &summary) < 0 ||
	    optional_text(data, "result_reference", &result_reference) < 0 ||
	    optional_text(data, "command", &command) < 0)
		return -1;

	record = verification_record_new();
	record->verification_id = verification_id;
	record->kind = kind;
	record->executed = executed->u.b;
	record->outcome = outcome;
	record->action_id = action_id;
	record->summary = summary;
	record->event_id = event->event_id;
	record->timestamp = event->timestamp;
	record->category = category;
	record->coverage = coverage;
	record->mutation_generation = generation;
	record->result_reference = result_reference;
	record->command = command;
	record->project_bench = project_bench;
	sp_vec_push(self->verifications, record);

	/*
	 * A failure that covered nothing is not evidence of a problem, so only
	 * a failure with real coverage opens a failure record.
	 */

	if (outcome == VERIFICATION_OUTCOME_FAILED && !sp_streq(coverage, "none")) {
		struct failure_record *failure = failure_record_new();

		failure->failure_id = sp_fmt("verification:%s", verification_id);
		failure->action_id = record->action_id;
		failure->category = "verification_failed";
		failure->summary = record->summary
					   ? record->summary
					   : sp_fmt("verification %s failed", verification_id);
		failure->resolved = false;
		failure->event_id = event->event_id;
		failure->timestamp = event->timestamp;
		sp_map_set(self->failures, failure->failure_id, failure);
	}

	return 0;
}

/**
 * @brief Reduces one event into the derived fields, without logging it.
 *
 * @param self   State.
 * @param event  The event.
 * @return 0; -1 with a pending error, the state being left as it was.
 * @exception StateTransitionError when the event is not acceptable.
 * @exception ValueError when a revised plan step names an unknown status.
 */

static int reduce(struct working_state *self, const struct state_event *event)
{
	enum state_event_type kind = event->event_type;
	const sp_val *data = event->data;
	const char *text, *other;
	size_t i;

	switch (kind) {
	case STATE_EVENT_TYPE_TASK_STARTED: {
		static const char *const limits[] = { "max_model_rounds", "max_tool_actions" };

		if (self->started)
			return SP_RAISE_INT(&StateTransitionError, "task has already started");

		if (event->source != STATE_SOURCE_USER)
			return SP_RAISE_INT(&StateTransitionError,
					    "task definition must originate from the user");

		text = required_text(data, "objective");

		if (!text)
			return -1;

		for (i = 0; i < SP_ARRAY_LEN(limits); i++) {
			if (!null_or_int_from(spv_get(data, limits[i]), 1))
				return SP_RAISE_INT(&StateTransitionError,
						    "%s must be null or a positive integer",
						    limits[i]);
		}

		self->objective = text;
		self->max_model_rounds = spv_get(data, "max_model_rounds");
		self->max_tool_actions = spv_get(data, "max_tool_actions");
		self->started = true;

		return 0;
	}

	case STATE_EVENT_TYPE_OBJECTIVE_RECORDED:
		if (event->source != STATE_SOURCE_USER)
			return SP_RAISE_INT(&StateTransitionError,
					    "objective updates must originate from the user");

		text = required_text(data, "objective");

		if (!text)
			return -1;

		self->objective = text;

		return 0;

	case STATE_EVENT_TYPE_CONSTRAINT_RECORDED:
		if (event->source != STATE_SOURCE_USER)
			return SP_RAISE_INT(&StateTransitionError,
					    "constraints must originate from the user");

		text = required_text(data, "constraint");

		if (!text)
			return -1;

		if (!sp_strv_contains(self->user_constraints, text))
			sp_strv_push(self->user_constraints, text);

		return 0;

	case STATE_EVENT_TYPE_ACCEPTANCE_CRITERION_RECORDED:
		if (event->source != STATE_SOURCE_USER)
			return SP_RAISE_INT(&StateTransitionError,
					    "acceptance criteria must originate from the user");

		text = required_text(data, "criterion");

		if (!text)
			return -1;

		if (!sp_strv_contains(self->acceptance_criteria, text))
			sp_strv_push(self->acceptance_criteria, text);

		return 0;

	case STATE_EVENT_TYPE_PLAN_STEP_ADDED: {
		struct sp_strv *dependencies, *criteria;
		bool requires_evidence = false;
		struct plan_step *step;

		if (event->source != STATE_SOURCE_USER && event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "plans must originate from the user or harness validation");

		text = required_text(data, "step_id");

		if (!text)
			return -1;

		if (sp_map_has(self->plan_steps, text))
			return SP_RAISE_INT(&StateTransitionError, "plan step already exists: %s",
					    text);

		/*
		 * Steps are appended in order, so a dependency that is not
		 * already present is either forward-looking or the step
		 * depending on itself.
		 */

		dependencies = string_tuple(data, "dependencies");

		if (!dependencies)
			return -1;

		for (i = 0; i < dependencies->len; i++) {
			if (sp_streq(dependencies->items[i], text) ||
			    !sp_map_has(self->plan_steps, dependencies->items[i]))
				return SP_RAISE_INT(&StateTransitionError,
						    "plan dependencies must reference earlier steps");
		}

		criteria = string_tuple(data, "completion_criteria");

		if (!criteria)
			return -1;

		if (spv_has(data, "requires_evidence")) {
			const sp_val *value = spv_get(data, "requires_evidence");

			if (!spv_is_bool(value))
				return SP_RAISE_INT(&StateTransitionError,
						    "requires_evidence must be boolean");

			requires_evidence = value->u.b;
		}

		other = required_text(data, "description");

		if (!other)
			return -1;

		step = plan_step_new();
		step->step_id = text;
		step->description = other;
		step->dependencies = dependencies;
		step->completion_criteria = criteria;
		step->requires_evidence = requires_evidence;
		sp_map_set(self->plan_steps, text, step);

		return 0;
	}

	case STATE_EVENT_TYPE_PLAN_STEP_UPDATED:
		return update_plan_step(self, event);

	case STATE_EVENT_TYPE_PLAN_STEP_REVISED: {
		enum plan_step_status status = PLAN_STEP_STATUS_PENDING;
		struct plan_step *step, *revised;
		struct plan_revision *revision;
		const char *reason;

		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "plan revisions must originate from orchestration");

		text = required_text(data, "step_id");

		if (!text)
			return -1;

		step = static_cast<struct plan_step*>(sp_map_get(self->plan_steps, text));

		if (!step)
			return SP_RAISE_INT(&StateTransitionError, "unknown plan step: %s", text);

		other = required_text(data, "description");

		if (!other)
			return -1;

		reason = required_text(data, "reason");

		if (!reason)
			return -1;

		if (spv_has(data, "status") &&
		    !plan_step_status_parse(spv_as_str(spv_get(data, "status")), &status))
			return SP_RAISE_INT(&ValueError, "%s is not a valid PlanStepStatus",
					    spv_repr(spv_get(data, "status")));

		/*
		 * A revision rewrites what the step means, so it cannot land
		 * on COMPLETED: nobody has done the new description yet.
		 */

		if (status == PLAN_STEP_STATUS_COMPLETED)
			return SP_RAISE_INT(&StateTransitionError,
					    "revised plan step cannot remain completed");

		if (status == PLAN_STEP_STATUS_ACTIVE && other_step_active(self, text))
			return SP_RAISE_INT(&StateTransitionError,
					    "only one plan step may be active");

		revision = plan_revision_new();
		revision->step_id = text;
		revision->prior_description = step->description;
		revision->revised_description = other;
		revision->reason = reason;
		revision->event_id = event->event_id;
		revision->timestamp = event->timestamp;
		sp_vec_push(self->plan_revisions, revision);

		/* The old evidence proved the old description; it is dropped. */

		revised = plan_step_copy(step);
		revised->description = other;
		revised->status = status;
		revised->evidence_action_ids = sp_strv_new();
		sp_map_set(self->plan_steps, text, revised);

		return 0;
	}

	case STATE_EVENT_TYPE_DISCOVERY_RECORDED: {
		struct discovery *found;
		const char *file_path, *symbol, *action_id;

		if (!grounded_fact_source(event->source))
			return SP_RAISE_INT(&StateTransitionError,
					    "discoveries require grounded harness/runtime evidence");

		text = required_text(data, "summary");

		if (!text || optional_text(data, "file_path", &file_path) < 0 ||
		    optional_text(data, "symbol", &symbol) < 0 ||
		    optional_text(data, "action_id", &action_id) < 0)
			return -1;

		found = discovery_new();
		found->summary = text;
		found->file_path = file_path;
		found->symbol = symbol;
		found->action_id = action_id;
		sp_vec_push(self->discoveries, found);

		return 0;
	}

	case STATE_EVENT_TYPE_DECISION_RECORDED: {
		struct working_state_decision *decision;
		const char *rationale, *action_id;

		/*
		 * Unlike a discovery, a decision is a judgement rather than an
		 * observation, so the model is allowed to be its source.
		 */

		if (event->source != STATE_SOURCE_HARNESS && event->source != STATE_SOURCE_MODEL)
			return SP_RAISE_INT(&StateTransitionError,
					    "decisions must originate from the harness or model");

		text = required_text(data, "summary");

		if (!text || optional_text(data, "rationale", &rationale) < 0 ||
		    optional_text(data, "action_id", &action_id) < 0)
			return -1;

		decision = working_state_decision_new();
		decision->summary = text;
		decision->rationale = rationale;
		decision->action_id = action_id;
		sp_vec_push(self->decisions, decision);

		return 0;
	}

	case STATE_EVENT_TYPE_FILE_READ:
	case STATE_EVENT_TYPE_FILE_MODIFIED:
	case STATE_EVENT_TYPE_FILE_CREATED:
	case STATE_EVENT_TYPE_FILE_DELETED:
		return record_file_event(self, event);

	case STATE_EVENT_TYPE_ACTION_SUCCEEDED:
	case STATE_EVENT_TYPE_ACTION_FAILED:
	case STATE_EVENT_TYPE_ACTION_CANCELLED:
		return record_action(self, event);

	case STATE_EVENT_TYPE_FAILURE_RESOLVED: {
		struct failure_record *failure, *resolved;

		text = required_text(data, "failure_id");

		if (!text)
			return -1;

		failure = static_cast<struct failure_record*>(sp_map_get(self->failures, text));

		if (!failure)
			return SP_RAISE_INT(&StateTransitionError, "unknown failure: %s", text);

		if (failure->resolved)
			return SP_RAISE_INT(&StateTransitionError, "failure already resolved: %s",
					    text);

		resolved = SP_NEW(struct failure_record);
		*resolved = *failure;
		resolved->resolved = true;
		resolved->resolved_by_event_id = event->event_id;
		sp_map_set(self->failures, text, resolved);

		return 0;
	}

	case STATE_EVENT_TYPE_VERIFICATION_RECORDED:
		return record_verification(self, event);

	case STATE_EVENT_TYPE_REVIEW_RECORDED: {
		const sp_val *generation = spv_get(data, "mutation_generation");
		const sp_val *blocking = spv_get(data, "blocking_count");
		struct review_record *review;
		const char *evidence_reference;

		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "reviews must originate from orchestration");

		/*
		 * A review of a generation that does not exist yet cannot be
		 * honoured, so future generations are rejected with garbage.
		 */

		if (!spv_is_int(generation) || generation->u.i < 0 ||
		    generation->u.i > self->mutation_generation)
			return SP_RAISE_INT(&StateTransitionError,
					    "invalid review mutation generation");

		if (!spv_is_int(blocking) || blocking->u.i < 0)
			return SP_RAISE_INT(&StateTransitionError, "invalid review blocking count");

		text = required_text(data, "verdict");

		if (!text)
			return -1;

		if (!sp_streq(text, "accept") && !sp_streq(text, "repair_required") &&
		    !sp_streq(text, "blocked"))
			return SP_RAISE_INT(&StateTransitionError, "invalid review verdict");

		other = required_text(data, "review_id");

		if (!other)
			return -1;

		for (i = 0; i < self->reviews->len; i++) {
			if (sp_streq(SP_VEC_AT(struct review_record, self->reviews, i)->review_id,
				     other))
				return SP_RAISE_INT(&StateTransitionError,
						    "review already recorded: %s", other);
		}

		if (sp_streq(text, "accept") && blocking->u.i)
			return SP_RAISE_INT(&StateTransitionError,
					    "accepted review cannot contain blockers");

		if (optional_text(data, "evidence_reference", &evidence_reference) < 0)
			return -1;

		review = review_record_new();
		review->review_id = other;
		review->mutation_generation = generation->u.i;
		review->verdict = text;
		review->blocking_count = blocking->u.i;
		review->evidence_reference = evidence_reference;
		review->event_id = event->event_id;
		review->timestamp = event->timestamp;
		sp_vec_push(self->reviews, review);

		return 0;
	}

	case STATE_EVENT_TYPE_CHECKPOINT_RECORDED:
		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "checkpoint state must originate from harness");

		if (self->checkpoint_id)
			return SP_RAISE_INT(&StateTransitionError, "task already has a checkpoint");

		text = required_text(data, "checkpoint_id");

		if (!text)
			return -1;

		self->checkpoint_id = text;
		other = required_text(data, "status");

		if (!other)
			return -1;

		self->checkpoint_status = other;

		return 0;

	case STATE_EVENT_TYPE_CHECKPOINT_STATUS_UPDATED:
		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "checkpoint state must originate from harness");

		text = required_text(data, "checkpoint_id");

		if (!text)
			return -1;

		if (!sp_streq(text, self->checkpoint_id))
			return SP_RAISE_INT(&StateTransitionError,
					    "checkpoint ID does not match task");

		other = required_text(data, "status");

		if (!other)
			return -1;

		self->checkpoint_status = other;

		return 0;

	case STATE_EVENT_TYPE_ROUND_STARTED: {
		int64_t round_number;

		if (required_int(data, "round_number", 1, &round_number) < 0)
			return -1;

		if (round_number <= self->current_round)
			return SP_RAISE_INT(&StateTransitionError, "round numbers must increase");

		self->current_round = round_number;

		return 0;
	}

	case STATE_EVENT_TYPE_RETRY_RECORDED:
		self->retry_count++;

		return 0;

	case STATE_EVENT_TYPE_REPEATED_ACTION_RECORDED:
		self->repeated_action_count++;

		return 0;

	case STATE_EVENT_TYPE_VERIFICATION_REPROMPT_RECORDED:
		self->verification_reprompt_count++;

		return 0;

	case STATE_EVENT_TYPE_BUDGET_REACHED:
		self->budget_reached = true;

		return 0;

	case STATE_EVENT_TYPE_TASK_RESUMED:
		if (self->terminal_status != TERMINAL_STATUS_INTERRUPTED)
			return SP_RAISE_INT(&StateTransitionError,
					    "only an interrupted task may be resumed");

		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "task resume must originate from the harness");

		self->terminal_status = TERMINAL_STATUS_RUNNING;
		self->outcome_summary = NULL;

		return 0;

	case STATE_EVENT_TYPE_TASK_COMPLETED:
	case STATE_EVENT_TYPE_TASK_FAILED:
	case STATE_EVENT_TYPE_TASK_INTERRUPTED:
	case STATE_EVENT_TYPE_BUDGET_EXHAUSTED:
		if (optional_text(data, "summary", &text) < 0)
			return -1;

		if (kind == STATE_EVENT_TYPE_TASK_COMPLETED)
			self->terminal_status = TERMINAL_STATUS_COMPLETED;
		else if (kind == STATE_EVENT_TYPE_TASK_FAILED)
			self->terminal_status = TERMINAL_STATUS_FAILED;
		else if (kind == STATE_EVENT_TYPE_TASK_INTERRUPTED)
			self->terminal_status = TERMINAL_STATUS_INTERRUPTED;
		else
			self->terminal_status = TERMINAL_STATUS_BUDGET_EXHAUSTED;

		self->outcome_summary = text;

		return 0;
	}

	return SP_RAISE_INT(&StateTransitionError, "unsupported state event: %s",
			    state_event_type_str(kind));
}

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

int working_state_apply(struct working_state *self, struct state_event *event)
{
	if (!sp_streq(event->task_id, self->task_id))
		return SP_RAISE_INT(&StateTransitionError,
				    "event task_id does not match WorkingState");

	if (sp_set_has(self->applied_event_ids, event->event_id))
		return SP_RAISE_INT(&DuplicateEventError, "duplicate state event: %s",
				    event->event_id);

	/*
	 * A finished task accepts only the two events that can legitimately
	 * follow it: resolving a recorded failure, and resuming an interrupt.
	 */

	if (self->terminal_status != TERMINAL_STATUS_RUNNING &&
	    event->event_type != STATE_EVENT_TYPE_FAILURE_RESOLVED &&
	    event->event_type != STATE_EVENT_TYPE_TASK_RESUMED)
		return SP_RAISE_INT(&StateTransitionError, "cannot apply %s after %s",
				    state_event_type_str(event->event_type),
				    terminal_status_str(self->terminal_status));

	/* Reduce first: a rejected event must leave the log untouched. */

	if (reduce(self, event) < 0)
		return -1;

	sp_vec_push(self->events, event);
	sp_set_add(self->applied_event_ids, event->event_id);

	return 0;
}

/**
 * @brief The persisted form: the schema version, the task id and the event log.
 *
 * @param self  State.
 * @return {"schema_version", "task_id", "events"}; NULL with a pending error.
 * @exception SerializationError when an event payload is not JSON-compatible.
 */

sp_val *working_state_to_val(const struct working_state *self)
{
	sp_val *events = spv_list();
	size_t i;

	/*
	 * Only the event log is persisted; every derived field is rebuilt by
	 * replaying it in working_state_from_val().
	 */

	for (i = 0; i < self->events->len; i++) {
		sp_val *event = state_event_to_val(SP_VEC_AT(struct state_event, self->events, i));

		if (!event)
			return NULL;

		spv_append(events, event);
	}

	return spv_dict_of("schema_version", spv_int(WORKING_STATE_SCHEMA_VERSION),
			   "task_id", spv_str(self->task_id), "events", events, NULL);
}

/**
 * @brief The persisted form as one line of JSON with sorted keys.
 *
 * @param self  State.
 * @return The JSON text; NULL with a pending error.
 * @exception SerializationError as working_state_to_val().
 */

char *working_state_to_json(const struct working_state *self)
{
	sp_val *raw = working_state_to_val(self);

	if (!raw)
		return NULL;

	return sp_json_dumps_ex(raw, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);
}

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

struct working_state *working_state_from_val(const sp_val *raw)
{
	const sp_val *version, *task_id, *events;
	struct working_state *state;
	const char *reason;
	sp_val *raw_event;

	if (!spv_is_dict(raw))
		return static_cast<struct working_state*>(sp_raise(&SerializationError, "working state must be an object"));

	version = spv_get(raw, "schema_version");

	if (!spv_is_int(version) || version->u.i != WORKING_STATE_SCHEMA_VERSION)
		return static_cast<struct working_state*>(sp_raise(&SerializationError, "unsupported working state schema: %s",
				spv_repr(version)));

	task_id = spv_get(raw, "task_id");
	events = spv_get(raw, "events");

	if (!spv_is_str(task_id) || !*spv_as_str(task_id))
		return static_cast<struct working_state*>(sp_raise(&SerializationError,
				"working state task_id must be a non-empty string"));

	if (!spv_is_list(events))
		return static_cast<struct working_state*>(sp_raise(&SerializationError, "working state events must be an array"));

	state = working_state_new(spv_as_str(task_id));

	if (!state)
		return NULL;

	/*
	 * Replay goes through working_state_apply(), so a stored log is held
	 * to exactly the same invariants as a live one.
	 */

	SPV_LIST_FOREACH(events, raw_event) {
		struct state_event *event = state_event_from_val(raw_event);

		if (event && working_state_apply(state, event) == 0)
			continue;

		if (sp_err_is(&SerializationError) ||
		    (!sp_err_is(&ValueError) && !sp_err_is(&TypeError)))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<struct working_state*>(sp_raise(&SerializationError, "could not restore working state: %s", reason));
	}

	return state;
}

/**
 * @brief Rebuilds a state from its JSON text.
 *
 * @param value  What working_state_to_json() produced.
 * @return The state; NULL with a pending error.
 * @exception SerializationError when value is not valid JSON, or as
 *            working_state_from_val().
 */

struct working_state *working_state_from_json(const char *value)
{
	const char *reason;
	sp_val *raw;

	if (!value)
		return static_cast<struct working_state*>(sp_raise(&SerializationError,
				"invalid working state JSON: the JSON object must be str, bytes "
				"or bytearray, not NoneType"));

	raw = sp_json_loads(value);

	if (!raw && sp_err()) {
		if (!sp_err_is(&JSONDecodeError) && !sp_err_is(&TypeError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<struct working_state*>(sp_raise(&SerializationError, "invalid working state JSON: %s", reason));
	}

	return working_state_from_val(raw);
}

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
						 const struct sp_vec *events)
{
	struct working_state *state = working_state_new(task_id);
	size_t i;

	if (!state)
		return NULL;

	for (i = 0; events && i < events->len; i++) {
		if (working_state_apply(state, SP_VEC_AT(struct state_event, events, i)) < 0)
			return NULL;
	}

	return state;
}
