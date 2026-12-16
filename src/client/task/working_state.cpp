/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

const char *StateEvent::type_str(enum state_event_type type)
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

bool StateEvent::type_parse(const char *text, enum state_event_type *out)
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

const char *PlanStep::status_str(enum plan_step_status status)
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

bool PlanStep::status_parse(const char *text, enum plan_step_status *out)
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

static Strv *string_tuple(const sp_val *data, const char *name)
{
	Strv *found = Strv::create();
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

		found->push(spv_as_str(item));
	}

	return found;

invalid:
	return static_cast<Strv*>(sp_raise(&StateTransitionError, "%s must be a list of non-empty strings", name));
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

StateEvent *StateEvent::create_(enum state_event_type event_type, const char *task_id,
					enum state_source source, const sp_val *data,
					const char *event_id, const char *timestamp_text,
					const sp_val *monotonic)
{
	StateEvent *event;
	const char *reason;
	char *text;

	if (!event_id)
		event_id = opaque_id("stateevt");

	if (sp_empty(task_id))
		return static_cast<StateEvent*>(sp_raise(&StateTransitionError, "event task_id must be a non-empty string"));

	if (!*event_id)
		return static_cast<StateEvent*>(sp_raise(&StateTransitionError, "event_id must be a non-empty string"));

	if (data && !spv_is_dict(data))
		return static_cast<StateEvent*>(sp_raise(&StateTransitionError, "event data must be a mapping"));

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

		return static_cast<StateEvent*>(sp_raise(&StateTransitionError, "event data is not JSON-compatible: %s",
				reason));
	}

	event = SP_NEW(StateEvent);
	event->event_type = event_type;
	event->task_id = sp_strdup(task_id);
	event->source = source;
	event->data = sp_json_loads(text);
	event->event_id = sp_strdup(event_id);
	event->timestamp = timestamp_text ? sp_strdup(timestamp_text) : ::timestamp();
	event->monotonic_ns = monotonic ? spv_as_int(monotonic, 0) : ::monotonic_ns();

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
 * @exception StateTransitionError as StateEvent::create_().
 */

StateEvent *StateEvent::create(enum state_event_type event_type, const char *task_id,
				       enum state_source source, const sp_val *data)
{
	return StateEvent::create_(event_type, task_id, source, data, NULL, NULL, NULL);
}

/**
 * @brief The event as a dict, for the event log.
 *
 * @return {"event_id", "event_type", "task_id", "source", "timestamp",
 *         "monotonic_ns", "data"}; NULL with a pending error.
 * @exception SerializationError when the payload is not JSON-compatible.
 */

sp_val *StateEvent::to_val() const
{
	const char *reason;
	sp_val *data;
	char *text;

	text = sp_json_dumps_ex(this->data, SP_JSON_UNICODE, -1);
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

	return spv_dict_of("event_id", spv_str(this->event_id),
			   "event_type", spv_str(StateEvent::type_str(this->event_type)),
			   "task_id", spv_str(this->task_id),
			   "source", spv_str(state_source_str(this->source)),
			   "timestamp", spv_str(this->timestamp),
			   "monotonic_ns", spv_int(this->monotonic_ns),
			   "data", data, NULL);
}

/**
 * @brief Restores an event from its dict form.
 *
 * @param raw  What StateEvent::to_val() produced; unknown keys are ignored.
 * @return The event; NULL with a pending error.
 * @exception SerializationError when raw is not a dict, a field is missing or
 *            mistyped, or the event fails validation.
 */

StateEvent *StateEvent::from_val(const sp_val *raw)
{
	static const char *const required[] = {
		"event_type", "source", "task_id", "event_id", "timestamp", "monotonic_ns",
	};
	enum state_event_type event_type = STATE_EVENT_TYPE_TASK_STARTED;
	enum state_source source = STATE_SOURCE_USER;
	const sp_val *task_id, *event_id, *timestamp_val, *monotonic, *data;
	StateEvent *event;
	const char *reason;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event must be an object"));

	/* The fields are looked up in order; the first failure names the event's fault. */

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		const sp_val *value = spv_get(raw, required[i]);

		if (!spv_has(raw, required[i]))
			return static_cast<StateEvent*>(sp_raise(&SerializationError, "malformed state event: '%s'",
					required[i]));

		if (i == 0 && !StateEvent::type_parse(spv_as_str(value), &event_type))
			return static_cast<StateEvent*>(sp_raise(&SerializationError,
					"malformed state event: %s is not a valid StateEventType",
					spv_repr(value)));

		if (i == 1 && !state_source_parse(spv_as_str(value), &source))
			return static_cast<StateEvent*>(sp_raise(&SerializationError,
					"malformed state event: %s is not a valid StateSource",
					spv_repr(value)));
	}

	task_id = spv_get(raw, "task_id");
	event_id = spv_get(raw, "event_id");
	timestamp_val = spv_get(raw, "timestamp");
	monotonic = spv_get(raw, "monotonic_ns");
	data = spv_has(raw, "data") ? spv_get(raw, "data") : spv_dict();

	if (!spv_is_str(timestamp_val) || !*spv_as_str(timestamp_val))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event timestamp must be a non-empty string"));

	if (!spv_is_int(monotonic))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event monotonic_ns must be an integer"));

	/*
	 * Construction validates the payload again; a rejection here is a
	 * deserialization failure, not a live transition failure.
	 */

	if (!spv_is_str(task_id))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event task_id must be a non-empty string"));

	if (!spv_is_str(event_id))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event_id must be a non-empty string"));

	if (!spv_is_dict(data))
		return static_cast<StateEvent*>(sp_raise(&SerializationError, "event data must be a mapping"));

	event = StateEvent::create_(event_type, spv_as_str(task_id), source, data,
				spv_as_str(event_id), spv_as_str(timestamp_val), monotonic);

	if (!event && sp_err_is(&WorkingStateError)) {
		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<StateEvent*>(sp_raise(&SerializationError, "%s", reason));
	}

	return event;
}

/**
 * @brief A plan step with the defaults: pending, no evidence, no dependencies.
 *
 * @return The step; step_id and description are for the caller to fill.
 */

PlanStep *PlanStep::create()
{
	PlanStep *step = SP_NEW(PlanStep);

	step->step_id = "";
	step->description = "";
	step->status = PLAN_STEP_STATUS_PENDING;
	step->evidence_action_ids = Strv::create();
	step->dependencies = Strv::create();
	step->completion_criteria = Strv::create();
	step->requires_evidence = false;

	return step;
}

/**
 * @brief An empty plan revision record.
 *
 * @return The record, for the caller to fill.
 */

PlanRevision *PlanRevision::create()
{
	PlanRevision *revision = SP_NEW(PlanRevision);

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

Discovery *Discovery::create()
{
	Discovery *found = SP_NEW(Discovery);

	found->summary = "";

	return found;
}

/**
 * @brief An empty decision.
 *
 * @return The record, for the caller to fill.
 */

WorkingStateDecision *WorkingStateDecision::create()
{
	WorkingStateDecision *decision = SP_NEW(WorkingStateDecision);

	decision->summary = "";

	return decision;
}

/**
 * @brief An empty action record.
 *
 * @return The record, for the caller to fill.
 */

ActionRecord *ActionRecord::create()
{
	ActionRecord *record = SP_NEW(ActionRecord);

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

FailureRecord *FailureRecord::create()
{
	FailureRecord *record = SP_NEW(FailureRecord);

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

VerificationRecord *VerificationRecord::create()
{
	VerificationRecord *record = SP_NEW(VerificationRecord);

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

ReviewRecord *ReviewRecord::create()
{
	ReviewRecord *record = SP_NEW(ReviewRecord);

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

WorkingState *WorkingState::create(const char *task_id)
{
	WorkingState *state;

	if (sp_empty(task_id))
		return static_cast<WorkingState*>(sp_raise(&StateTransitionError, "task_id must be a non-empty string"));

	state = SP_NEW(WorkingState);
	state->task_id = sp_strdup(task_id);
	state->objective = "";
	state->user_constraints = Strv::create();
	state->acceptance_criteria = Strv::create();
	state->plan_steps = Map::create();
	state->plan_revisions = Vec::create();
	state->discoveries = Vec::create();
	state->decisions = Vec::create();
	state->files_read = Set::create();
	state->modified_files = Set::create();
	state->created_files = Set::create();
	state->deleted_files = Set::create();
	state->actions = Vec::create();
	state->failures = Map::create();
	state->verifications = Vec::create();
	state->reviews = Vec::create();
	state->mutation_action_ids = Set::create();
	state->terminal_status = TERMINAL_STATUS_RUNNING;
	state->events = Vec::create();
	state->applied_event_ids = Set::create();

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

WorkingState *WorkingState::start(const char *task_id, const char *objective,
					  const sp_val *max_model_rounds,
					  const sp_val *max_tool_actions)
{
	WorkingState *state = WorkingState::create(task_id);
	StateEvent *event;

	if (!state)
		return NULL;

	event = StateEvent::create(STATE_EVENT_TYPE_TASK_STARTED, task_id, STATE_SOURCE_USER,
				   spv_dict_of("objective", spv_str(objective),
					       "max_model_rounds", spv_copy(max_model_rounds),
					       "max_tool_actions", spv_copy(max_tool_actions),
					       NULL));

	if (!event || state->apply(event) < 0)
		return NULL;

	return state;
}

/**
 * @brief Lists the plan steps holding one status, in plan order.
 *
 * @param self    State.
 * @param status  Status wanted.
 * @return The steps (PlanStep *).
 */

static Vec *steps_with_status(const WorkingState *self,
					enum plan_step_status status)
{
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; i < self->plan_steps->len; i++) {
		PlanStep *step = static_cast<PlanStep*>(self->plan_steps->entries[i].value);

		if (step->status == status)
			found->push(step);
	}

	return found;
}

/**
 * @brief The plan steps already completed, in plan order.
 *
 * @return The steps (PlanStep *).
 */

Vec *WorkingState::completed_steps() const
{
	return steps_with_status(this, PLAN_STEP_STATUS_COMPLETED);
}

/**
 * @brief The plan steps not started yet, in plan order.
 *
 * @return The steps (PlanStep *).
 */

Vec *WorkingState::pending_steps() const
{
	return steps_with_status(this, PLAN_STEP_STATUS_PENDING);
}

/**
 * @brief The plan steps that are blocked, in plan order.
 *
 * @return The steps (PlanStep *).
 */

Vec *WorkingState::blocked_steps() const
{
	return steps_with_status(this, PLAN_STEP_STATUS_BLOCKED);
}

/**
 * @brief The one active plan step.
 *
 * @return The step, or NULL when none is active.
 */

PlanStep *WorkingState::current_step() const
{
	size_t i;

	for (i = 0; i < this->plan_steps->len; i++) {
		PlanStep *step = static_cast<PlanStep*>(this->plan_steps->entries[i].value);

		if (step->status == PLAN_STEP_STATUS_ACTIVE)
			return step;
	}

	return NULL;
}

/**
 * @brief The recorded failures nothing has resolved yet.
 *
 * @return The failures (FailureRecord *), in recording order.
 */

Vec *WorkingState::unresolved_failures() const
{
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; i < this->failures->len; i++) {
		FailureRecord *failure = static_cast<FailureRecord*>(this->failures->entries[i].value);

		if (!failure->resolved)
			found->push(failure);
	}

	return found;
}

/**
 * @brief What the latest verification of the current mutation generation said.
 *
 * Older generations describe code that has since changed, and a verification
 * whose coverage is "none" covers nothing: neither counts.
 *
 * @return The outcome, NOT_RUN when no verification counts.
 */

enum verification_outcome WorkingState::verification_outcome() const
{
	enum verification_outcome outcome = VERIFICATION_OUTCOME_NOT_RUN;
	size_t i;

	/*
	 * Only verifications covering the current mutation generation count;
	 * anything older describes code that has since changed.
	 */

	for (i = 0; i < this->verifications->len; i++) {
		VerificationRecord *item =
			SP_VEC_AT(VerificationRecord, this->verifications, i);

		if (item->mutation_generation == this->mutation_generation &&
		    !sp_streq(item->coverage, "none"))
			outcome = item->outcome;
	}

	return outcome;
}

/**
 * @brief The latest review of the current mutation generation.
 *
 * @return The review, or NULL when the current generation was not reviewed.
 */

ReviewRecord *WorkingState::current_review() const
{
	size_t i;

	for (i = this->reviews->len; i > 0; i--) {
		ReviewRecord *item = SP_VEC_AT(ReviewRecord, this->reviews, i - 1);

		if (item->mutation_generation == this->mutation_generation)
			return item;
	}

	return NULL;
}

/**
 * @brief Whether the current generation was accepted without blockers.
 *
 * @return True when the current review's verdict is "accept" with no blocking finding.
 */

bool WorkingState::current_review_accepted() const
{
	ReviewRecord *review = this->current_review();

	return review && sp_streq(review->verdict, "accept") && review->blocking_count == 0;
}

/**
 * @brief Every file the task read, changed or made a discovery about.
 *
 * @return A fresh set of paths.
 */

Set *WorkingState::relevant_files() const
{
	Set *paths = this->files_read->copy();
	size_t i;

	paths->update(this->modified_files);
	paths->update(this->created_files);
	paths->update(this->deleted_files);

	for (i = 0; i < this->discoveries->len; i++) {
		Discovery *item = SP_VEC_AT(Discovery, this->discoveries, i);

		if (!sp_empty(item->file_path))
			Set::add(paths, item->file_path);
	}

	return paths;
}

/**
 * @brief Copies a plan step, so a recorded step is replaced and never edited.
 *
 * @param step  Step to copy.
 * @return The copy; its lists are shared with the original.
 */

static PlanStep *plan_step_copy(const PlanStep *step)
{
	PlanStep *copy = SP_NEW(PlanStep);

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

static bool other_step_active(const WorkingState *self, const char *step_id)
{
	size_t i;

	for (i = 0; i < self->plan_steps->len; i++) {
		PlanStep *item = static_cast<PlanStep*>(self->plan_steps->entries[i].value);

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

static ActionRecord *find_action(const WorkingState *self, const char *action_id)
{
	size_t i;

	for (i = 0; i < self->actions->len; i++) {
		ActionRecord *item = SP_VEC_AT(ActionRecord, self->actions, i);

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

static int update_plan_step(WorkingState *self, const StateEvent *event)
{
	const sp_val *data = event->data;
	Strv *evidence = Strv::create();
	enum plan_step_status status;
	PlanStep *step, *updated;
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

	step = static_cast<PlanStep*>(self->plan_steps->get(step_id));

	if (!step)
		return SP_RAISE_INT(&StateTransitionError, "unknown plan step: %s", step_id);

	if (!PlanStep::status_parse(spv_as_str(spv_get(data, "status")), &status))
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
				    PlanStep::status_str(step->status),
				    PlanStep::status_str(status));

	if (status == PLAN_STEP_STATUS_ACTIVE && other_step_active(self, step_id))
		return SP_RAISE_INT(&StateTransitionError, "only one plan step may be active");

	if (spv_has(data, "evidence_action_ids")) {
		raw_evidence = spv_get(data, "evidence_action_ids");

		if (!spv_is_list(raw_evidence))
			goto bad_evidence;

		SPV_LIST_FOREACH(raw_evidence, item) {
			if (!spv_is_str(item) || !*spv_as_str(item))
				goto bad_evidence;

			evidence->push(spv_as_str(item));
		}
	}

	if (status == PLAN_STEP_STATUS_ACTIVE) {
		for (i = 0; i < step->dependencies->len; i++) {
			PlanStep *needed =
				static_cast<PlanStep*>(self->plan_steps->get(step->dependencies->items[i]));

			if (needed->status != PLAN_STEP_STATUS_COMPLETED &&
			    needed->status != PLAN_STEP_STATUS_SKIPPED)
				return SP_RAISE_INT(&StateTransitionError,
						    "plan step dependencies are incomplete");
		}
	}

	if (status == PLAN_STEP_STATUS_COMPLETED && step->requires_evidence) {
		Set *grounded = Set::create();

		if (event->source == STATE_SOURCE_MODEL || evidence->len == 0)
			return SP_RAISE_INT(&StateTransitionError,
					    "grounded plan completion requires evidence");

		/*
		 * Only outcomes something other than the model observed can
		 * serve as evidence: a successful action, a discovery it
		 * produced, a passing verification, an accepted review.
		 */

		for (i = 0; i < self->actions->len; i++) {
			ActionRecord *action =
				SP_VEC_AT(ActionRecord, self->actions, i);

			if (action->status == ACTION_STATUS_SUCCEEDED)
				Set::add(grounded, action->action_id);
		}

		for (i = 0; i < self->discoveries->len; i++) {
			Discovery *found = SP_VEC_AT(Discovery, self->discoveries, i);

			if (!sp_empty(found->action_id))
				Set::add(grounded, found->action_id);
		}

		for (i = 0; i < self->verifications->len; i++) {
			VerificationRecord *record =
				SP_VEC_AT(VerificationRecord, self->verifications, i);

			if (record->outcome != VERIFICATION_OUTCOME_PASSED)
				continue;

			Set::add(grounded, record->verification_id);

			if (!sp_empty(record->action_id))
				Set::add(grounded, record->action_id);
		}

		for (i = 0; i < self->reviews->len; i++) {
			ReviewRecord *review =
				SP_VEC_AT(ReviewRecord, self->reviews, i);

			if (sp_streq(review->verdict, "accept") && review->blocking_count == 0)
				Set::add(grounded, review->review_id);
		}

		for (i = 0; i < evidence->len; i++) {
			if (!Set::has(grounded, evidence->items[i]))
				return SP_RAISE_INT(&StateTransitionError,
						    "plan completion references ungrounded evidence");
		}
	}

	updated = plan_step_copy(step);
	updated->status = status;
	updated->evidence_action_ids = evidence;
	self->plan_steps->set(step_id, updated);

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

static int record_file_event(WorkingState *self, const StateEvent *event)
{
	ActionRecord *action;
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
		Set::add(self->files_read, path);
	} else if (event->event_type == STATE_EVENT_TYPE_FILE_MODIFIED) {
		Set::add(self->modified_files, path);
	} else if (event->event_type == STATE_EVENT_TYPE_FILE_CREATED) {
		Set::add(self->created_files, path);
		Set::del(self->deleted_files, path);
	} else {
		Set::add(self->deleted_files, path);
		Set::del(self->created_files, path);
		Set::del(self->modified_files, path);
	}

	/*
	 * The generation counts mutating actions, not mutated paths, so one
	 * action touching several files still advances it exactly once.
	 */

	if (event->event_type != STATE_EVENT_TYPE_FILE_READ &&
	    Set::add(self->mutation_action_ids, action_id))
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

static int record_action(WorkingState *self, const StateEvent *event)
{
	const sp_val *data = event->data;
	const sp_val *round_number, *output_chars, *exit_code;
	const char *action_id, *expected, *name, *summary, *category;
	const char *failure_category = NULL;
	ActionRecord *record;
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
				    StateEvent::type_str(event->event_type), sp_repr(expected));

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

	record = ActionRecord::create();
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
	self->actions->push(record);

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
		FailureRecord *failure = FailureRecord::create();

		failure->failure_id = sp_fmt("failure:%s", action_id);
		failure->action_id = action_id;
		failure->category = failure_category;
		failure->summary = record->summary ? record->summary
						   : sp_fmt("%s failed", record->name);
		failure->resolved = false;
		failure->event_id = event->event_id;
		failure->timestamp = event->timestamp;
		self->failures->set(failure->failure_id, failure);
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

static int record_verification(WorkingState *self, const StateEvent *event)
{
	const sp_val *data = event->data;
	const sp_val *executed = spv_get(data, "executed");
	const char *verification_id, *category, *coverage, *kind;
	const char *action_id, *summary, *result_reference, *command;
	int64_t generation = self->mutation_generation;
	VerificationRecord *record;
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
		VerificationRecord *item =
			SP_VEC_AT(VerificationRecord, self->verifications, i);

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

	record = VerificationRecord::create();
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
	self->verifications->push(record);

	/*
	 * A failure that covered nothing is not evidence of a problem, so only
	 * a failure with real coverage opens a failure record.
	 */

	if (outcome == VERIFICATION_OUTCOME_FAILED && !sp_streq(coverage, "none")) {
		FailureRecord *failure = FailureRecord::create();

		failure->failure_id = sp_fmt("verification:%s", verification_id);
		failure->action_id = record->action_id;
		failure->category = "verification_failed";
		failure->summary = record->summary
					   ? record->summary
					   : sp_fmt("verification %s failed", verification_id);
		failure->resolved = false;
		failure->event_id = event->event_id;
		failure->timestamp = event->timestamp;
		self->failures->set(failure->failure_id, failure);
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

static int reduce(WorkingState *self, const StateEvent *event)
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

		if (!self->user_constraints->contains(text))
			self->user_constraints->push(text);

		return 0;

	case STATE_EVENT_TYPE_ACCEPTANCE_CRITERION_RECORDED:
		if (event->source != STATE_SOURCE_USER)
			return SP_RAISE_INT(&StateTransitionError,
					    "acceptance criteria must originate from the user");

		text = required_text(data, "criterion");

		if (!text)
			return -1;

		if (!self->acceptance_criteria->contains(text))
			self->acceptance_criteria->push(text);

		return 0;

	case STATE_EVENT_TYPE_PLAN_STEP_ADDED: {
		Strv *dependencies, *criteria;
		bool requires_evidence = false;
		PlanStep *step;

		if (event->source != STATE_SOURCE_USER && event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "plans must originate from the user or harness validation");

		text = required_text(data, "step_id");

		if (!text)
			return -1;

		if (self->plan_steps->has(text))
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
			    !self->plan_steps->has(dependencies->items[i]))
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

		step = PlanStep::create();
		step->step_id = text;
		step->description = other;
		step->dependencies = dependencies;
		step->completion_criteria = criteria;
		step->requires_evidence = requires_evidence;
		self->plan_steps->set(text, step);

		return 0;
	}

	case STATE_EVENT_TYPE_PLAN_STEP_UPDATED:
		return update_plan_step(self, event);

	case STATE_EVENT_TYPE_PLAN_STEP_REVISED: {
		enum plan_step_status status = PLAN_STEP_STATUS_PENDING;
		PlanStep *step, *revised;
		PlanRevision *revision;
		const char *reason;

		if (event->source != STATE_SOURCE_HARNESS)
			return SP_RAISE_INT(&StateTransitionError,
					    "plan revisions must originate from orchestration");

		text = required_text(data, "step_id");

		if (!text)
			return -1;

		step = static_cast<PlanStep*>(self->plan_steps->get(text));

		if (!step)
			return SP_RAISE_INT(&StateTransitionError, "unknown plan step: %s", text);

		other = required_text(data, "description");

		if (!other)
			return -1;

		reason = required_text(data, "reason");

		if (!reason)
			return -1;

		if (spv_has(data, "status") &&
		    !PlanStep::status_parse(spv_as_str(spv_get(data, "status")), &status))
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

		revision = PlanRevision::create();
		revision->step_id = text;
		revision->prior_description = step->description;
		revision->revised_description = other;
		revision->reason = reason;
		revision->event_id = event->event_id;
		revision->timestamp = event->timestamp;
		self->plan_revisions->push(revision);

		/* The old evidence proved the old description; it is dropped. */

		revised = plan_step_copy(step);
		revised->description = other;
		revised->status = status;
		revised->evidence_action_ids = Strv::create();
		self->plan_steps->set(text, revised);

		return 0;
	}

	case STATE_EVENT_TYPE_DISCOVERY_RECORDED: {
		Discovery *found;
		const char *file_path, *symbol, *action_id;

		if (!grounded_fact_source(event->source))
			return SP_RAISE_INT(&StateTransitionError,
					    "discoveries require grounded harness/runtime evidence");

		text = required_text(data, "summary");

		if (!text || optional_text(data, "file_path", &file_path) < 0 ||
		    optional_text(data, "symbol", &symbol) < 0 ||
		    optional_text(data, "action_id", &action_id) < 0)
			return -1;

		found = Discovery::create();
		found->summary = text;
		found->file_path = file_path;
		found->symbol = symbol;
		found->action_id = action_id;
		self->discoveries->push(found);

		return 0;
	}

	case STATE_EVENT_TYPE_DECISION_RECORDED: {
		WorkingStateDecision *decision;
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

		decision = WorkingStateDecision::create();
		decision->summary = text;
		decision->rationale = rationale;
		decision->action_id = action_id;
		self->decisions->push(decision);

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
		FailureRecord *failure, *resolved;

		text = required_text(data, "failure_id");

		if (!text)
			return -1;

		failure = static_cast<FailureRecord*>(self->failures->get(text));

		if (!failure)
			return SP_RAISE_INT(&StateTransitionError, "unknown failure: %s", text);

		if (failure->resolved)
			return SP_RAISE_INT(&StateTransitionError, "failure already resolved: %s",
					    text);

		resolved = SP_NEW(FailureRecord);
		*resolved = *failure;
		resolved->resolved = true;
		resolved->resolved_by_event_id = event->event_id;
		self->failures->set(text, resolved);

		return 0;
	}

	case STATE_EVENT_TYPE_VERIFICATION_RECORDED:
		return record_verification(self, event);

	case STATE_EVENT_TYPE_REVIEW_RECORDED: {
		const sp_val *generation = spv_get(data, "mutation_generation");
		const sp_val *blocking = spv_get(data, "blocking_count");
		ReviewRecord *review;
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
			if (sp_streq(SP_VEC_AT(ReviewRecord, self->reviews, i)->review_id,
				     other))
				return SP_RAISE_INT(&StateTransitionError,
						    "review already recorded: %s", other);
		}

		if (sp_streq(text, "accept") && blocking->u.i)
			return SP_RAISE_INT(&StateTransitionError,
					    "accepted review cannot contain blockers");

		if (optional_text(data, "evidence_reference", &evidence_reference) < 0)
			return -1;

		review = ReviewRecord::create();
		review->review_id = other;
		review->mutation_generation = generation->u.i;
		review->verdict = text;
		review->blocking_count = blocking->u.i;
		review->evidence_reference = evidence_reference;
		review->event_id = event->event_id;
		review->timestamp = event->timestamp;
		self->reviews->push(review);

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
			    StateEvent::type_str(kind));
}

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

int WorkingState::apply(StateEvent *event)
{
	if (!sp_streq(event->task_id, this->task_id))
		return SP_RAISE_INT(&StateTransitionError,
				    "event task_id does not match WorkingState");

	if (Set::has(this->applied_event_ids, event->event_id))
		return SP_RAISE_INT(&DuplicateEventError, "duplicate state event: %s",
				    event->event_id);

	/*
	 * A finished task accepts only the two events that can legitimately
	 * follow it: resolving a recorded failure, and resuming an interrupt.
	 */

	if (this->terminal_status != TERMINAL_STATUS_RUNNING &&
	    event->event_type != STATE_EVENT_TYPE_FAILURE_RESOLVED &&
	    event->event_type != STATE_EVENT_TYPE_TASK_RESUMED)
		return SP_RAISE_INT(&StateTransitionError, "cannot apply %s after %s",
				    StateEvent::type_str(event->event_type),
				    terminal_status_str(this->terminal_status));

	/* Reduce first: a rejected event must leave the log untouched. */

	if (reduce(this, event) < 0)
		return -1;

	this->events->push(event);
	Set::add(this->applied_event_ids, event->event_id);

	return 0;
}

/**
 * @brief The persisted form: the schema version, the task id and the event log.
 *
 * @return {"schema_version", "task_id", "events"}; NULL with a pending error.
 * @exception SerializationError when an event payload is not JSON-compatible.
 */

sp_val *WorkingState::to_val() const
{
	sp_val *events = spv_list();
	size_t i;

	/*
	 * Only the event log is persisted; every derived field is rebuilt by
	 * replaying it in WorkingState::from_val().
	 */

	for (i = 0; i < this->events->len; i++) {
		sp_val *event = SP_VEC_AT(StateEvent, this->events, i)->to_val();

		if (!event)
			return NULL;

		spv_append(events, event);
	}

	return spv_dict_of("schema_version", spv_int(WORKING_STATE_SCHEMA_VERSION),
			   "task_id", spv_str(this->task_id), "events", events, NULL);
}

/**
 * @brief The persisted form as one line of JSON with sorted keys.
 *
 * @return The JSON text; NULL with a pending error.
 * @exception SerializationError as WorkingState::to_val().
 */

char *WorkingState::to_json() const
{
	sp_val *raw = this->to_val();

	if (!raw)
		return NULL;

	return sp_json_dumps_ex(raw, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);
}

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

WorkingState *WorkingState::from_val(const sp_val *raw)
{
	const sp_val *version, *task_id, *events;
	WorkingState *state;
	const char *reason;
	sp_val *raw_event;

	if (!spv_is_dict(raw))
		return static_cast<WorkingState*>(sp_raise(&SerializationError, "working state must be an object"));

	version = spv_get(raw, "schema_version");

	if (!spv_is_int(version) || version->u.i != WORKING_STATE_SCHEMA_VERSION)
		return static_cast<WorkingState*>(sp_raise(&SerializationError, "unsupported working state schema: %s",
				spv_repr(version)));

	task_id = spv_get(raw, "task_id");
	events = spv_get(raw, "events");

	if (!spv_is_str(task_id) || !*spv_as_str(task_id))
		return static_cast<WorkingState*>(sp_raise(&SerializationError,
				"working state task_id must be a non-empty string"));

	if (!spv_is_list(events))
		return static_cast<WorkingState*>(sp_raise(&SerializationError, "working state events must be an array"));

	state = WorkingState::create(spv_as_str(task_id));

	if (!state)
		return NULL;

	/*
	 * Replay goes through WorkingState::apply(), so a stored log is held
	 * to exactly the same invariants as a live one.
	 */

	SPV_LIST_FOREACH(events, raw_event) {
		StateEvent *event = StateEvent::from_val(raw_event);

		if (event && state->apply(event) == 0)
			continue;

		if (sp_err_is(&SerializationError) ||
		    (!sp_err_is(&ValueError) && !sp_err_is(&TypeError)))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<WorkingState*>(sp_raise(&SerializationError, "could not restore working state: %s", reason));
	}

	return state;
}

/**
 * @brief Rebuilds a state from its JSON text.
 *
 * @param value  What WorkingState::to_json() produced.
 * @return The state; NULL with a pending error.
 * @exception SerializationError when value is not valid JSON, or as
 *            WorkingState::from_val().
 */

WorkingState *WorkingState::from_json(const char *value)
{
	const char *reason;
	sp_val *raw;

	if (!value)
		return static_cast<WorkingState*>(sp_raise(&SerializationError,
				"invalid working state JSON: the JSON object must be str, bytes "
				"or bytearray, not NoneType"));

	raw = sp_json_loads(value);

	if (!raw && sp_err()) {
		if (!sp_err_is(&JSONDecodeError) && !sp_err_is(&TypeError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<WorkingState*>(sp_raise(&SerializationError, "invalid working state JSON: %s", reason));
	}

	return WorkingState::from_val(raw);
}

/**
 * @brief Builds a state by applying events in order.
 *
 * @param task_id  Identifier of the task.
 * @param events   Events to apply (StateEvent *); may be NULL.
 * @return The state; NULL with a pending error.
 * @exception DuplicateEventError as WorkingState::apply().
 * @exception StateTransitionError as WorkingState::apply() and WorkingState::create().
 */

WorkingState *WorkingState::replay_state(const char *task_id, const Vec *events)
{
	WorkingState *state = WorkingState::create(task_id);
	size_t i;

	if (!state)
		return NULL;

	for (i = 0; events && i < events->len; i++) {
		if (state->apply(SP_VEC_AT(StateEvent, events, i)) < 0)
			return NULL;
	}

	return state;
}
