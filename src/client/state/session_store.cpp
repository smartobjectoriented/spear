/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Append-only resumable task sessions with atomic derived snapshots.
 *
 * Session records are authoritative for continuation, not for task truth:
 * the working state remains the reducer-owned authority embedded in each
 * snapshot.
 */

#include <client/state/session_store.h>

#include <fcntl.h>
#include <time.h>

#include <client/context/context_engine.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/runtime/compaction.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>

#define ID_RE "^[A-Za-z][A-Za-z0-9_-]{7,95}$"

SP_EXC_DEFINE(SessionError, RuntimeError);
SP_EXC_DEFINE(SessionCompatibilityError, SessionError);

static const char *const event_type_values[] = {
	"session_started", /* SESSION_EVENT_TYPE_SESSION_STARTED */
	"session_resumed", /* SESSION_EVENT_TYPE_SESSION_RESUMED */
	"task_started", /* SESSION_EVENT_TYPE_TASK_STARTED */
	"working_state_transition", /* SESSION_EVENT_TYPE_WORKING_STATE_TRANSITION */
	"model_turn_started", /* SESSION_EVENT_TYPE_MODEL_TURN_STARTED */
	"model_turn_completed", /* SESSION_EVENT_TYPE_MODEL_TURN_COMPLETED */
	"tool_action_started", /* SESSION_EVENT_TYPE_TOOL_ACTION_STARTED */
	"tool_action_completed", /* SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED */
	"compaction_completed", /* SESSION_EVENT_TYPE_COMPACTION_COMPLETED */
	"verification_recorded", /* SESSION_EVENT_TYPE_VERIFICATION_RECORDED */
	"checkpoint_recorded", /* SESSION_EVENT_TYPE_CHECKPOINT_RECORDED */
	"rollback_recorded", /* SESSION_EVENT_TYPE_ROLLBACK_RECORDED */
	"exploration_completed", /* SESSION_EVENT_TYPE_EXPLORATION_COMPLETED */
	"review_completed", /* SESSION_EVENT_TYPE_REVIEW_COMPLETED */
	"plan_recorded", /* SESSION_EVENT_TYPE_PLAN_RECORDED */
	"delegation_completed", /* SESSION_EVENT_TYPE_DELEGATION_COMPLETED */
	"budget_updated", /* SESSION_EVENT_TYPE_BUDGET_UPDATED */
	"task_interrupted", /* SESSION_EVENT_TYPE_TASK_INTERRUPTED */
	"task_failed", /* SESSION_EVENT_TYPE_TASK_FAILED */
	"task_completed", /* SESSION_EVENT_TYPE_TASK_COMPLETED */
	"session_closed", /* SESSION_EVENT_TYPE_SESSION_CLOSED */
	"standard_binding_set", /* SESSION_EVENT_TYPE_STANDARD_BINDING_SET */
	"standard_binding_cleared", /* SESSION_EVENT_TYPE_STANDARD_BINDING_CLEARED */
	"standard_search_completed", /* SESSION_EVENT_TYPE_STANDARD_SEARCH_COMPLETED */
	"standard_source_fetched", /* SESSION_EVENT_TYPE_STANDARD_SOURCE_FETCHED */
	"standard_index_changed", /* SESSION_EVENT_TYPE_STANDARD_INDEX_CHANGED */
	"standard_retrieval_changed", /* SESSION_EVENT_TYPE_STANDARD_RETRIEVAL_CHANGED */
	"standard_binding_mismatch", /* SESSION_EVENT_TYPE_STANDARD_BINDING_MISMATCH */
};
static_assert(SESSION_EVENT_TYPE_SESSION_STARTED == 0 &&
	      SESSION_EVENT_TYPE_SESSION_RESUMED == 1 && SESSION_EVENT_TYPE_TASK_STARTED == 2 &&
	      SESSION_EVENT_TYPE_WORKING_STATE_TRANSITION == 3 &&
	      SESSION_EVENT_TYPE_MODEL_TURN_STARTED == 4 &&
	      SESSION_EVENT_TYPE_MODEL_TURN_COMPLETED == 5 &&
	      SESSION_EVENT_TYPE_TOOL_ACTION_STARTED == 6 &&
	      SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED == 7 &&
	      SESSION_EVENT_TYPE_COMPACTION_COMPLETED == 8 &&
	      SESSION_EVENT_TYPE_VERIFICATION_RECORDED == 9 &&
	      SESSION_EVENT_TYPE_CHECKPOINT_RECORDED == 10 &&
	      SESSION_EVENT_TYPE_ROLLBACK_RECORDED == 11 &&
	      SESSION_EVENT_TYPE_EXPLORATION_COMPLETED == 12 &&
	      SESSION_EVENT_TYPE_REVIEW_COMPLETED == 13 &&
	      SESSION_EVENT_TYPE_PLAN_RECORDED == 14 &&
	      SESSION_EVENT_TYPE_DELEGATION_COMPLETED == 15 &&
	      SESSION_EVENT_TYPE_BUDGET_UPDATED == 16 &&
	      SESSION_EVENT_TYPE_TASK_INTERRUPTED == 17 && SESSION_EVENT_TYPE_TASK_FAILED == 18 &&
	      SESSION_EVENT_TYPE_TASK_COMPLETED == 19 && SESSION_EVENT_TYPE_SESSION_CLOSED == 20 &&
	      SESSION_EVENT_TYPE_STANDARD_BINDING_SET == 21 &&
	      SESSION_EVENT_TYPE_STANDARD_BINDING_CLEARED == 22 &&
	      SESSION_EVENT_TYPE_STANDARD_SEARCH_COMPLETED == 23 &&
	      SESSION_EVENT_TYPE_STANDARD_SOURCE_FETCHED == 24 &&
	      SESSION_EVENT_TYPE_STANDARD_INDEX_CHANGED == 25 &&
	      SESSION_EVENT_TYPE_STANDARD_RETRIEVAL_CHANGED == 26 &&
	      SESSION_EVENT_TYPE_STANDARD_BINDING_MISMATCH == 27,
	      "the table follows the order of its enum");

/*
 * Exact key names, not a substring match: "token" is redacted, but the
 * token accounting fields ("input_tokens", "token_estimate") must survive,
 * and a substring rule would blank the harness's own budget numbers.
 */

static const char *const session_secret_keys[] = {
	"api_key", "apikey", "authorization", "cookie", "credential", "passwd", "password",
	"secret", "token", "access_token", "refresh_token",
};

/**
 * @brief The string value of a session event type, e.g. "session_started".
 *
 * @param type  The event type.
 * @return The value written in the event log; NULL for a value out of range.
 */

const char *session_event_type_str(enum session_event_type type)
{
	if ((unsigned)type >= SP_ARRAY_LEN(event_type_values))
		return NULL;

	return event_type_values[type];
}

/**
 * @brief Finds the session event type that has this string value.
 *
 * @param value  A value such as "task_started".
 * @param out    Receives the event type.
 * @return false when no event type has this value; *out is then untouched.
 */

bool session_event_type_parse(const char *value, enum session_event_type *out)
{
	size_t i;

	for (i = 0; value && i < SP_ARRAY_LEN(event_type_values); i++) {
		if (sp_streq(event_type_values[i], value)) {
			*out = (enum session_event_type)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Returns a new opaque session identifier.
 *
 * @return "session_" followed by 32 hexadecimal digits.
 */

char *session_store_new_session_id(void)
{
	return sp_cat("session_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Checks that an identifier is an opaque, safe token.
 *
 * @param value  The identifier.
 * @param name   Its field name, for the message.
 * @return 0, or -1 with a pending error.
 * @exception SessionError when the identifier does not match the pattern.
 */

static int validate_id(const char *value, const char *name)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile(ID_RE, 0);

	if (!value || !sp_re_fullmatch(re, value))
		return SP_RAISE_INT(&SessionError, "invalid %s", name);

	return 0;
}

/**
 * @brief The current UTC time as ISO 8601 with milliseconds and "+00:00".
 *
 * @return For example "2026-01-31T12:00:00.123+00:00".
 */

static char *now_text(void)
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
 * @brief An independent copy of a value through strict JSON.
 *
 * @param value  Any value.
 * @return The copy (NULL for None); test sp_err() for a failure.
 * @exception SessionError when the value is not JSON-compatible.
 */

static sp_val *json_copy(const sp_val *value)
{
	char *text = sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_NO_NAN, -1);
	const char *message;

	if (!text) {
		message = sp_err_msg();
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&SessionError, "session value is not JSON-compatible: %s", message));
	}

	return sp_json_loads(text);
}

/**
 * @brief Redacts credentials without mistaking token accounting for a secret.
 *
 * @param value  Any value.
 * @return The redacted copy.
 */

static sp_val *session_safe(const sp_val *value)
{
	const sp_val *item;
	sp_val *result;
	size_t i, k;

	if (spv_is_str(value))
		return tracing_safe_value(value);

	if (spv_is_dict(value)) {
		struct sp_strv *keys = spv_keys(value);

		result = spv_dict();

		for (k = 0; k < keys->len; k++) {
			const char *key = keys->items[k];
			char *normal = sp_replace(sp_lower(key), "-", "_");
			bool secret = false;

			for (i = 0; i < SP_ARRAY_LEN(session_secret_keys); i++)
				secret = secret || sp_streq(normal, session_secret_keys[i]);

			spv_set(result, key, secret ? spv_str("[REDACTED]")
				: session_safe(spv_get(value, key)));
		}

		return result;
	}

	if (spv_is_list(value)) {
		result = spv_list();

		SPV_LIST_FOREACH(value, item)
			spv_append(result, session_safe(item));

		return result;
	}

	return (sp_val *)value;
}

/**
 * @brief Raises the KeyError a missing dict key gives.
 *
 * @param key  The key.
 * @return Always NULL.
 */

static void *key_error(const char *key)
{
	return sp_raise(&KeyError, "%s", sp_repr(key));
}

/**
 * @brief A dict's value under a key that must be present.
 *
 * @param raw  The dict.
 * @param key  The key.
 * @param out  Receives the value (NULL for a stored null).
 * @return 0, or -1 with a pending error.
 * @exception KeyError when the key is missing.
 * @exception TypeError when raw is not a dict.
 */

static int need(const sp_val *raw, const char *key, sp_val **out)
{
	if (!spv_is_dict(raw))
		return SP_RAISE_INT(&TypeError, "%s indices must be integers",
				    spv_is_list(raw) ? "list" : "string");

	if (!spv_has(raw, key)) {
		key_error(key);

		return -1;
	}

	*out = spv_get(raw, key);

	return 0;
}

/**
 * @brief A dict's value under a key, or a default when the key is missing.
 *
 * @param d     The dict.
 * @param key   The key.
 * @param dflt  Returned when the key is missing.
 * @return The value (NULL for a stored null), or dflt.
 */

static sp_val *lookup(const sp_val *d, const char *key, sp_val *dflt)
{
	return spv_has(d, key) ? spv_get(d, key) : dflt;
}

/**
 * @brief The text of a value as a conversion to str gives it.
 *
 * @param value  Any value.
 * @return The text; NULL stays NULL.
 */

static const char *opt_text(const sp_val *value)
{
	return value ? spv_to_str(value) : NULL;
}

/**
 * @brief Converts a value to an integer as an int() conversion does.
 *
 * @param value  A number, a boolean or a decimal string.
 * @param out    Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception TypeError for None, a list, a dict or an object.
 * @exception ValueError for a string that is not an integer.
 */

static int int_of(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_int(value, 0);

		return 0;
	case SPV_STR:
		if (sp_parse_int(sp_strip(spv_as_str(value)), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(value)));
	default:
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
				    "object or a real number, not '%s'",
				    value ? (spv_is_list(value) ? "list" : "dict") : "NoneType");
	}
}

/**
 * @brief The message of a missing or unknown keyword when a dataclass is built from a dict.
 *
 * @param cls      Name of the class.
 * @param raw      The dict.
 * @param fields   Every field name, in order.
 * @param n        Number of fields.
 * @param n_req    Number of leading fields that are required.
 * @return 0 when raw fits, or -1 with a pending TypeError.
 */

static int check_fields(const char *cls, const sp_val *raw, const char *const *fields, size_t n,
			size_t n_req)
{
	struct sp_strv *keys, *missing;
	size_t i, k;

	if (!spv_is_dict(raw))
		return SP_RAISE_INT(&TypeError, "%s() argument after ** must be a mapping",
				    cls);

	keys = spv_keys(raw);

	for (k = 0; k < keys->len; k++) {
		bool found = false;

		for (i = 0; i < n; i++)
			found = found || sp_streq(fields[i], keys->items[k]);

		if (!found)
			return SP_RAISE_INT(&TypeError, "%s.__init__() got an unexpected keyword "
					    "argument '%s'", cls, keys->items[k]);
	}

	missing = sp_strv_new();

	for (i = 0; i < n_req; i++) {
		if (!spv_has(raw, fields[i]))
			sp_strv_push(missing, sp_fmt("'%s'", fields[i]));
	}

	if (missing->len == 1)
		return SP_RAISE_INT(&TypeError, "%s.__init__() missing 1 required positional "
				    "argument: %s", cls, missing->items[0]);

	if (missing->len == 2)
		return SP_RAISE_INT(&TypeError, "%s.__init__() missing 2 required positional "
				    "arguments: %s and %s", cls, missing->items[0],
				    missing->items[1]);

	if (missing->len > 2) {
		const char *last = sp_strv_pop(missing, -1);

		return SP_RAISE_INT(&TypeError, "%s.__init__() missing %zu required positional "
				    "arguments: %s, and %s", cls, missing->len + 1,
				    sp_join(", ", missing), last);
	}

	return 0;
}

/**
 * @brief Creates a configuration with the default policy and registry versions.
 *
 * @param workspace       Workspace root.
 * @param project         Project name.
 * @param execution_mode  Execution mode of the runtime.
 * @return The configuration, without provider or model.
 */

struct session_configuration *session_configuration_new(const char *workspace,
							const char *project,
							const char *execution_mode)
{
	struct session_configuration *self = SP_NEW(struct session_configuration);

	self->workspace = workspace;
	self->project = project;
	self->execution_mode = execution_mode;
	self->context_policy_version = "context-v1";
	self->tool_registry_version = "tools-v1";
	self->provider = NULL;
	self->model = NULL;

	return self;
}

/**
 * @brief Tells whether a session stored under this configuration may resume under another.
 *
 * Provider and model are informational and intentionally resume-compatible.
 *
 * @param self     The stored configuration.
 * @param current  The configuration of the resuming process.
 * @return true when workspace, project, execution mode and both versions match.
 */

bool session_configuration_compatible_with(const struct session_configuration *self,
					   const struct session_configuration *current)
{
	return sp_streq(self->workspace, current->workspace) &&
	       sp_streq(self->project, current->project) &&
	       sp_streq(self->execution_mode, current->execution_mode) &&
	       sp_streq(self->context_policy_version, current->context_policy_version) &&
	       sp_streq(self->tool_registry_version, current->tool_registry_version);
}

/**
 * @brief The configuration as a dict of its seven fields.
 *
 * @param self  The configuration.
 * @return The dict.
 */

sp_val *session_configuration_to_val(const struct session_configuration *self)
{
	return spv_dict_of("workspace", spv_str(self->workspace),
			   "project", spv_str(self->project),
			   "execution_mode", spv_str(self->execution_mode),
			   "context_policy_version", spv_str(self->context_policy_version),
			   "tool_registry_version", spv_str(self->tool_registry_version),
			   "provider", spv_str(self->provider),
			   "model", spv_str(self->model), NULL);
}

/**
 * @brief Reads a configuration back from its dict.
 *
 * @param raw  A dict as session_configuration_to_val() makes it.
 * @return The configuration; NULL with a pending error.
 * @exception TypeError when a required field is missing, a field is unknown
 *            or raw is not a dict.
 */

struct session_configuration *session_configuration_from_val(const sp_val *raw)
{
	static const char *const fields[] = {
		"workspace", "project", "execution_mode", "context_policy_version",
		"tool_registry_version", "provider", "model",
	};
	struct session_configuration *self;

	if (check_fields("SessionConfiguration", raw, fields, SP_ARRAY_LEN(fields), 3) < 0)
		return NULL;

	self = session_configuration_new(opt_text(spv_get(raw, "workspace")),
					 opt_text(spv_get(raw, "project")),
					 opt_text(spv_get(raw, "execution_mode")));

	if (spv_has(raw, "context_policy_version"))
		self->context_policy_version = opt_text(spv_get(raw, "context_policy_version"));

	if (spv_has(raw, "tool_registry_version"))
		self->tool_registry_version = opt_text(spv_get(raw, "tool_registry_version"));

	self->provider = opt_text(spv_get(raw, "provider"));
	self->model = opt_text(spv_get(raw, "model"));

	return self;
}

/**
 * @brief Creates an in-flight operation.
 *
 * @param kind          "tool" or "model".
 * @param operation_id  Tool call id, or id of the model turn's event.
 * @param name          Tool name, or "model_complete".
 * @param mutating      Whether the operation could change the workspace.
 * @return The operation.
 */

struct in_flight_operation *in_flight_operation_new(const char *kind, const char *operation_id,
						    const char *name, bool mutating)
{
	struct in_flight_operation *self = SP_NEW(struct in_flight_operation);

	self->kind = kind;
	self->operation_id = operation_id;
	self->name = name;
	self->mutating = mutating;

	return self;
}

/**
 * @brief The operation as a dict of its four fields.
 *
 * @param self  The operation.
 * @return The dict.
 */

sp_val *in_flight_operation_to_val(const struct in_flight_operation *self)
{
	return spv_dict_of("kind", spv_str(self->kind),
			   "operation_id", spv_str(self->operation_id),
			   "name", spv_str(self->name),
			   "mutating", spv_bool(self->mutating), NULL);
}

/**
 * @brief Reads an operation back from its dict.
 *
 * @param raw  A dict as in_flight_operation_to_val() makes it; "mutating" may
 *             be missing.
 * @return The operation; NULL with a pending error.
 * @exception TypeError when a required field is missing, a field is unknown
 *            or raw is not a dict.
 */

struct in_flight_operation *in_flight_operation_from_val(const sp_val *raw)
{
	static const char *const fields[] = { "kind", "operation_id", "name", "mutating" };

	if (check_fields("InFlightOperation", raw, fields, SP_ARRAY_LEN(fields), 3) < 0)
		return NULL;

	return in_flight_operation_new(opt_text(spv_get(raw, "kind")),
				       opt_text(spv_get(raw, "operation_id")),
				       opt_text(spv_get(raw, "name")),
				       spv_truthy(spv_get(raw, "mutating")));
}

/**
 * @brief Creates an event with an explicit id, time and schema version.
 *
 * @param event_type      What the event records.
 * @param session_id      Session the event belongs to.
 * @param task_id         Task the event belongs to.
 * @param sequence        Position in the log; a number at least 1.
 * @param payload         A dict, or NULL for an empty one.
 * @param event_id        Identifier of the event.
 * @param timestamp       When it happened.
 * @param schema_version  Format version.
 * @return The event; NULL with a pending error.
 * @exception SessionError for an invalid id or a payload that is not JSON.
 * @exception TypeError when the sequence or the payload is of the wrong type.
 */

static struct session_event *event_build(enum session_event_type event_type,
					 const char *session_id, const char *task_id,
					 const sp_val *sequence, const sp_val *payload,
					 const char *event_id, const char *timestamp,
					 int64_t schema_version)
{
	struct session_event *self;
	sp_val *copy;

	if (validate_id(session_id, "session_id") < 0 || validate_id(task_id, "task_id") < 0)
		return NULL;

	if (!spv_is_number(sequence))
		return static_cast<struct session_event*>(sp_raise(&TypeError, "'<' not supported between instances of '%s' and "
				"'int'", spv_is_str(sequence) ? "str" : "NoneType"));

	if (spv_as_float(sequence, 0) < 1)
		return static_cast<struct session_event*>(sp_raise(&SessionError, "event sequence must be positive"));

	if (payload && !spv_is_dict(payload))
		return static_cast<struct session_event*>(sp_raise(&TypeError, "cannot convert dictionary update sequence element #0 "
				"to a sequence"));

	copy = json_copy(session_safe(payload ? payload : spv_dict()));

	if (sp_err())
		return NULL;

	self = SP_NEW(struct session_event);
	self->event_type = event_type;
	self->session_id = session_id;
	self->task_id = task_id;
	self->sequence = spv_as_int(sequence, 0);
	self->payload = copy;
	self->event_id = event_id;
	self->timestamp = timestamp;
	self->schema_version = schema_version;

	return self;
}

/**
 * @brief Creates an event stamped with a new id and the current time.
 *
 * The payload is copied with its credentials redacted.
 *
 * @param event_type  What the event records.
 * @param session_id  Session the event belongs to.
 * @param task_id     Task the event belongs to.
 * @param sequence    Position in the session's log, at least 1.
 * @param payload     A dict, or NULL for an empty one.
 * @return The event; NULL with a pending error.
 * @exception SessionError for an invalid id, sequence or event type, or a
 *            payload that is not JSON-compatible.
 */

struct session_event *session_event_new(enum session_event_type event_type,
					const char *session_id, const char *task_id,
					int64_t sequence, const sp_val *payload)
{
	if ((unsigned)event_type >= SP_ARRAY_LEN(event_type_values))
		return static_cast<struct session_event*>(sp_raise(&SessionError, "invalid session event type"));

	return event_build(event_type, session_id, task_id, spv_int(sequence), payload,
			   sp_cat("sessionevt_", sp_uuid4_hex(), NULL), now_text(),
			   SESSION_STORE_SESSION_SCHEMA_VERSION);
}

/**
 * @brief The event as the dict written in the log.
 *
 * @param self  The event.
 * @return The dict; NULL with a pending error.
 * @exception SessionError when the payload is not JSON-compatible.
 */

sp_val *session_event_to_val(const struct session_event *self)
{
	sp_val *payload = json_copy(self->payload);
	sp_val *result;

	if (sp_err())
		return NULL;

	result = spv_dict_of("schema_version", spv_int(self->schema_version),
			     "event_id", spv_str(self->event_id),
			     "event_type", spv_str(session_event_type_str(self->event_type)),
			     "session_id", spv_str(self->session_id),
			     "task_id", spv_str(self->task_id),
			     "sequence", spv_int(self->sequence),
			     "timestamp", spv_str(self->timestamp),
			     "payload", payload, NULL);
	result = json_copy(session_safe(result));

	return sp_err() ? NULL : result;
}

/**
 * @brief Reads an event back from a log line.
 *
 * @param raw  The parsed line.
 * @return The event; NULL with a pending error.
 * @exception SessionError when raw is not a dict of the supported schema or
 *            a field is missing or invalid.
 */

struct session_event *session_event_from_val(const sp_val *raw)
{
	sp_val *type_value, *session_id, *task_id, *sequence, *event_id, *timestamp, *version;
	enum session_event_type type;
	struct session_event *event;

	if (!spv_is_dict(raw) ||
	    !spv_eq(spv_get(raw, "schema_version"), spv_int(SESSION_STORE_SESSION_SCHEMA_VERSION)))
		return static_cast<struct session_event*>(sp_raise(&SessionError, "unsupported or malformed session event"));

	if (need(raw, "event_type", &type_value) < 0)
		goto malformed;

	if (!session_event_type_parse(spv_as_str(type_value), &type)) {
		sp_raise(&ValueError, "%s is not a valid SessionEventType", spv_repr(type_value));
		goto malformed;
	}

	if (need(raw, "session_id", &session_id) < 0 || need(raw, "task_id", &task_id) < 0 ||
	    need(raw, "sequence", &sequence) < 0 || need(raw, "event_id", &event_id) < 0 ||
	    need(raw, "timestamp", &timestamp) < 0 || need(raw, "schema_version", &version) < 0)
		goto malformed;

	event = event_build(type, spv_as_str(session_id), spv_as_str(task_id), sequence,
			    lookup(raw, "payload", spv_dict()), opt_text(event_id),
			    opt_text(timestamp), spv_as_int(version, 0));

	if (event || sp_err_is(&SessionError))
		return event;

malformed:
	if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) && !sp_err_is(&ValueError))
		return NULL;

	type_value = spv_str(sp_err_msg());
	sp_err_clear();

	return static_cast<struct session_event*>(sp_raise(&SessionError, "malformed session event: %s", spv_as_str(type_value)));
}

/**
 * @brief A conversation block as the dict written in a snapshot.
 *
 * @param block  The block.
 * @return The dict; NULL with a pending error.
 * @exception SessionError for a block of an unknown type or tool arguments
 *            that are not JSON-compatible.
 */

static sp_val *block_to_val(const struct content_block *block)
{
	const struct tool_use_block *use;
	const struct tool_result_block *result;
	sp_val *arguments;

	switch (block->kind) {
	case CONTENT_BLOCK_TEXT:
		return spv_dict_of("type", spv_str("text"),
				   "text", spv_str(((const struct text_block *)block)->text), NULL);
	case CONTENT_BLOCK_TOOL_USE:
		use = (const struct tool_use_block *)block;
		arguments = json_copy(use->arguments);

		if (sp_err())
			return NULL;

		return spv_dict_of("type", spv_str("tool_use"), "id", spv_str(use->id),
				   "name", spv_str(use->name), "arguments", arguments, NULL);
	case CONTENT_BLOCK_TOOL_RESULT:
		result = (const struct tool_result_block *)block;

		return spv_dict_of("type", spv_str("tool_result"),
				   "tool_call_id", spv_str(result->tool_call_id),
				   "content", spv_str(result->content),
				   "is_error", spv_bool(result->is_error), NULL);
	default:
		return static_cast<sp_val*>(sp_raise(&SessionError, "unsupported conversation block: object"));
	}
}

/**
 * @brief The name of a value's type, as an error message names it.
 *
 * @param value  Any value.
 * @return "NoneType", "bool", "int", "float", "str", "list", "dict" or "object".
 */

static const char *type_name(const sp_val *value)
{
	static const char *const names[] = {
		"NoneType", /* SPV_NONE */
		"bool", /* SPV_BOOL */
		"int", /* SPV_INT */
		"float", /* SPV_FLOAT */
		"str", /* SPV_STR */
		"list", /* SPV_LIST */
		"dict", /* SPV_DICT */
		"object", /* SPV_PTR */
	};
static_assert(SPV_NONE == 0 && SPV_BOOL == 1 && SPV_INT == 2 && SPV_FLOAT == 3 &&
	      SPV_STR == 4 && SPV_LIST == 5 && SPV_DICT == 6 && SPV_PTR == 7,
	      "the table follows the order of its enum");

	return names[spv_kind(value)];
}

/**
 * @brief Reads a conversation message back from its snapshot dict.
 *
 * @param raw  The dict.
 * @return The message; NULL with a pending error.
 * @exception SessionError for a malformed or unknown block, or a message the
 *            conversation type refuses.
 * @exception SessionError when raw is not a dict.
 * @exception KeyError when a block lacks a required field.
 * @exception TypeError when the content cannot be iterated.
 */

static struct conversation_message *message_from_val(const sp_val *raw)
{
	struct sp_vec *blocks = sp_vec_new();
	struct conversation_message *message;
	const sp_val *content, *item;
	sp_val *role, *field;
	const char *message_text;

	if (!spv_is_dict(raw))
		return static_cast<struct conversation_message*>(sp_raise(&SessionError, "malformed conversation message"));

	content = lookup(raw, "content", spv_list());

	if ((spv_is_str(content) || spv_is_dict(content)) && spv_len(content))
		return static_cast<struct conversation_message*>(sp_raise(&SessionError, "malformed conversation block"));

	if (!spv_is_list(content) && !spv_is_str(content) && !spv_is_dict(content))
		return static_cast<struct conversation_message*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(content)));

	if (spv_is_list(content)) {
		SPV_LIST_FOREACH(content, item) {
			const char *kind;

			if (!spv_is_dict(item))
				return static_cast<struct conversation_message*>(sp_raise(&SessionError, "malformed conversation block"));

			kind = spv_as_str(spv_get(item, "type"));

			if (sp_streq(kind, "text")) {
				sp_vec_push(blocks, text_block_new(spv_to_str(
							    lookup(item, "text", spv_str("")))));
			} else if (sp_streq(kind, "tool_use")) {
				sp_val *args = lookup(item, "arguments", spv_dict());
				sp_val *id, *name;

				if (!spv_is_dict(args))
					return static_cast<struct conversation_message*>(sp_raise(&SessionError,
							"tool arguments must be an object"));

				if (need(item, "id", &id) < 0 || need(item, "name", &name) < 0)
					return NULL;

				sp_vec_push(blocks, tool_use_block_new(spv_to_str(id),
								       spv_to_str(name), args));
			} else if (sp_streq(kind, "tool_result")) {
				if (need(item, "tool_call_id", &field) < 0)
					return NULL;

				sp_vec_push(blocks, tool_result_block_new(
						    spv_to_str(field),
						    spv_to_str(lookup(item, "content", spv_str(""))),
						    spv_truthy(lookup(item, "is_error",
								      spv_bool(false)))));
			} else {
				return static_cast<struct conversation_message*>(sp_raise(&SessionError, "unknown conversation block type"));
			}
		}
	}

	if (need(raw, "role", &role) < 0)
		goto malformed;

	message = conversation_message_new(spv_to_str(role), blocks,
					   spv_to_str(lookup(raw, "authored_by",
							     spv_str("operator"))));

	if (message)
		return message;

malformed:
	if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) && !sp_err_is(&ValueError))
		return NULL;

	message_text = sp_err_msg();
	sp_err_clear();

	return static_cast<struct conversation_message*>(sp_raise(&SessionError, "malformed conversation message: %s", message_text));
}

/**
 * @brief A compaction artifact as the dict written in a snapshot.
 *
 * @param artifact  The artifact, or NULL.
 * @return The dict, or NULL for no artifact.
 */

static sp_val *artifact_to_val(const struct compaction_artifact *artifact)
{
	const struct conversation_summary *summary;

	if (!artifact)
		return NULL;

	summary = artifact->conversation_summary;

	return spv_dict_of(
		"structured_state", structured_compaction_state_to_val(artifact->structured_state),
		"conversation_summary",
		spv_dict_of("generation", spv_int(summary->generation),
			    "content", spv_str(summary->content),
			    "token_estimate", spv_int(summary->token_estimate),
			    "summary_derived", spv_bool(summary->summary_derived), NULL),
		"compacted_item_ids", spv_from_strv(sp_set_sorted(artifact->compacted_item_ids)),
		"messages_compacted", spv_int(artifact->messages_compacted),
		"tool_evidence_compacted", spv_int(artifact->tool_evidence_compacted),
		"tokens_before", spv_int(artifact->tokens_before),
		"tokens_after", spv_int(artifact->tokens_after),
		"trigger_reason", spv_str(artifact->trigger_reason),
		"retries", spv_int(artifact->retries), NULL);
}

/**
 * @brief Reads the integer fields of a stored artifact.
 *
 * @param raw     The dict.
 * @param names   The field names.
 * @param n       Number of fields.
 * @param values  Receives the integers, in order.
 * @return 0, or -1 with a pending error.
 */

static int int_fields(const sp_val *raw, const char *const *names, size_t n, int64_t *values)
{
	sp_val *value;
	size_t i;

	for (i = 0; i < n; i++) {
		if (need(raw, names[i], &value) < 0 || int_of(value, &values[i]) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Reads a compaction artifact back from its snapshot dict.
 *
 * @param raw      The dict, or NULL.
 * @param task_id  Task the snapshot belongs to.
 * @param out      Receives the artifact, or NULL when raw is NULL.
 * @return 0, or -1 with a pending error.
 * @exception SessionError when raw is not a dict, a field is missing or
 *            mistyped, or the artifact belongs to another task.
 */

static int artifact_from_val(const sp_val *raw, const char *task_id,
			     struct compaction_artifact **out)
{
	static const char *const summary_names[] = { "generation", "token_estimate" };
	static const char *const names[] = {
		"messages_compacted", "tool_evidence_compacted", "tokens_before", "tokens_after",
	};
	struct structured_compaction_state *structured;
	struct conversation_summary *summary;
	sp_val *field, *summary_raw, *content, *ids_raw, *trigger;
	int64_t summary_ints[2], ints[4], retries;
	struct sp_set *ids;
	const sp_val *item;
	const char *message;

	*out = NULL;

	if (!raw)
		return 0;

	if (!spv_is_dict(raw))
		return SP_RAISE_INT(&SessionError, "compaction artifact must be an object");

	if (need(raw, "structured_state", &field) < 0)
		goto malformed;

	structured = structured_compaction_state_from_val(field);

	if (!structured || need(raw, "conversation_summary", &summary_raw) < 0 ||
	    int_fields(summary_raw, summary_names, 1, &summary_ints[0]) < 0 ||
	    need(summary_raw, "content", &content) < 0 ||
	    int_fields(summary_raw, summary_names + 1, 1, &summary_ints[1]) < 0)
		goto malformed;

	summary = conversation_summary_new(summary_ints[0], spv_to_str(content), summary_ints[1],
					   spv_truthy(lookup(summary_raw, "summary_derived",
							     spv_bool(true))));

	if (need(raw, "compacted_item_ids", &ids_raw) < 0)
		goto malformed;

	if (!spv_is_list(ids_raw)) {
		sp_raise(&TypeError, "'%s' object is not iterable", type_name(ids_raw));
		goto malformed;
	}

	ids = sp_set_new();

	SPV_LIST_FOREACH(ids_raw, item)
		sp_set_add(ids, spv_to_str(item));

	if (int_fields(raw, names, SP_ARRAY_LEN(names), ints) < 0 ||
	    need(raw, "trigger_reason", &trigger) < 0 || need(raw, "retries", &field) < 0 ||
	    int_of(field, &retries) < 0)
		goto malformed;

	*out = compaction_artifact_new(structured, summary, ids, ints[0], ints[1], ints[2],
				       ints[3], spv_to_str(trigger), retries);

	if (!sp_streq((*out)->structured_state->task_id, task_id)) {
		*out = NULL;

		return SP_RAISE_INT(&SessionError, "compaction artifact belongs to another task");
	}

	return 0;

malformed:
	if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) && !sp_err_is(&ValueError))
		return -1;

	message = sp_err_msg();
	sp_err_clear();

	return SP_RAISE_INT(&SessionError, "malformed compaction artifact: %s", message);
}

/**
 * @brief Creates a snapshot whose other fields are empty.
 *
 * The collections are empty, never NULL; the caller fills in what it has.
 *
 * @param session_id     Session the snapshot belongs to.
 * @param task_id        Task the snapshot belongs to.
 * @param sequence       Sequence of the last event the snapshot reflects.
 * @param configuration  What the session runs under.
 * @param working_state  The task's working state; must be this task's.
 * @param conversation   The conversation so far (struct conversation_message *).
 * @return The snapshot; NULL with a pending error.
 * @exception SessionError for an invalid id or a working state of another task.
 */

struct session_snapshot *session_snapshot_new(const char *session_id, const char *task_id,
					      int64_t sequence,
					      struct session_configuration *configuration,
					      struct working_state *working_state,
					      struct sp_vec *conversation)
{
	struct session_snapshot *self;

	if (validate_id(session_id, "session_id") < 0 || validate_id(task_id, "task_id") < 0)
		return NULL;

	if (!sp_streq(working_state->task_id, task_id))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "snapshot WorkingState belongs to another task"));

	self = SP_NEW(struct session_snapshot);
	self->session_id = session_id;
	self->task_id = task_id;
	self->sequence = sequence;
	self->configuration = configuration;
	self->working_state = working_state;
	self->conversation = conversation ? conversation : sp_vec_new();
	self->context_items = sp_vec_new();
	self->compaction_artifact = NULL;
	self->result_references = sp_strv_new();
	self->in_flight = NULL;
	self->tool_log = sp_strv_new();
	self->trajectory = spv_list();
	self->progress_state = spv_dict();
	self->checkpoint_id = NULL;
	self->checkpoint_status = NULL;
	self->checkpoint_paths = sp_strv_new();
	self->exploration_reports = spv_list();
	self->review_results = spv_list();
	self->budget_state = spv_dict();
	self->delegation_results = spv_list();
	self->tool_exposure = spv_dict();
	self->schema_version = SESSION_STORE_SESSION_SCHEMA_VERSION;
	self->standard_binding = NULL;
	self->standard_source_ids_used = sp_strv_new();
	self->standard_retrieval_cache_fingerprint = NULL;

	return self;
}

/**
 * @brief A context item as the dict written in a snapshot.
 *
 * @param item  The item.
 * @return The dict.
 */

static sp_val *context_item_to_snapshot(const struct context_item *item)
{
	return spv_dict_of("item_id", spv_str(item->item_id),
			   "layer", spv_str(context_layer_str(item->layer)),
			   "source", spv_str(item->source),
			   "content", spv_str(item->content),
			   "priority", spv_int(item->priority),
			   "freshness", spv_str(freshness_str(item->freshness)),
			   "protected", spv_bool(item->protected_),
			   "token_estimate", spv_copy(item->token_estimate),
			   "token_overhead", spv_int(item->token_overhead),
			   "inclusion_reason", spv_str(item->inclusion_reason),
			   "eviction_group", spv_str(item->eviction_group),
			   "truncatable", spv_bool(item->truncatable), NULL);
}

/**
 * @brief The snapshot as the dict written in snapshot.json.
 *
 * Context items of the working-state layer are left out: the working state
 * is stored once. Credentials are redacted.
 *
 * @param self  The snapshot.
 * @return The dict; NULL with a pending error.
 * @exception SessionError for a conversation block of an unknown type or a
 *            value that is not JSON-compatible.
 */

sp_val *session_snapshot_to_val(const struct session_snapshot *self)
{
	sp_val *result = spv_dict(), *conversation = spv_list(), *items = spv_list();
	sp_val *state, *copy;
	size_t i, j;

	state = working_state_to_val(self->working_state);

	if (!state)
		return NULL;

	for (i = 0; i < self->conversation->len; i++) {
		const struct conversation_message *message = static_cast<const struct conversation_message*>(self->conversation->items[i]);
		sp_val *blocks = spv_list();

		for (j = 0; j < message->content->len; j++) {
			sp_val *block = block_to_val(static_cast<const struct content_block*>(message->content->items[j]));

			if (!block)
				return NULL;

			spv_append(blocks, block);
		}

		spv_append(conversation, spv_dict_of("role", spv_str(message->role),
						     "authored_by", spv_str(message->authored_by),
						     "content", blocks, NULL));
	}

	for (i = 0; i < self->context_items->len; i++) {
		const struct context_item *item = static_cast<const struct context_item*>(self->context_items->items[i]);

		if (item->layer != CONTEXT_LAYER_TASK_WORKING_STATE)
			spv_append(items, context_item_to_snapshot(item));
	}

	spv_set_int(result, "schema_version", self->schema_version);
	spv_set_str(result, "session_id", self->session_id);
	spv_set_str(result, "task_id", self->task_id);
	spv_set_int(result, "sequence", self->sequence);
	spv_set(result, "configuration", session_configuration_to_val(self->configuration));
	spv_set(result, "working_state", state);
	spv_set(result, "conversation", conversation);
	spv_set(result, "context_items", items);
	spv_set(result, "compaction_artifact", artifact_to_val(self->compaction_artifact));
	spv_set(result, "result_references", spv_from_strv(self->result_references));
	spv_set(result, "in_flight",
		self->in_flight ? in_flight_operation_to_val(self->in_flight) : NULL);
	spv_set(result, "tool_log", spv_from_strv(self->tool_log));

#define COPY_INTO(key, value)                           \
	do {                                            \
		copy = json_copy(value);                \
		if (sp_err())                           \
			return NULL;                    \
		spv_set(result, key, copy);             \
	} while (0)

	COPY_INTO("trajectory", self->trajectory);
	COPY_INTO("progress_state", self->progress_state);

	if (!sp_empty(self->checkpoint_id))
		spv_set(result, "checkpoint",
			spv_dict_of("checkpoint_id", spv_str(self->checkpoint_id),
				    "status", spv_str(self->checkpoint_status),
				    "affected_paths", spv_from_strv(self->checkpoint_paths), NULL));
	else
		spv_set(result, "checkpoint", NULL);

	COPY_INTO("exploration_reports", self->exploration_reports);
	COPY_INTO("review_results", self->review_results);
	COPY_INTO("budget_state", self->budget_state);
	COPY_INTO("delegation_results", self->delegation_results);
	COPY_INTO("tool_exposure", self->tool_exposure);
	COPY_INTO("standard_binding", self->standard_binding);

#undef COPY_INTO

	spv_set(result, "standard_source_ids_used", spv_from_strv(self->standard_source_ids_used));
	spv_set_str(result, "standard_retrieval_cache_fingerprint",
		    self->standard_retrieval_cache_fingerprint);
	result = json_copy(session_safe(result));

	return sp_err() ? NULL : result;
}

/**
 * @brief Reads one stored context item, typed as the item type requires.
 *
 * @param item  The dict.
 * @return The item; NULL with a pending error.
 * @exception KeyError when a required field is missing.
 * @exception ValueError for an unknown layer or freshness, or a field the
 *            item type refuses.
 */

static struct context_item *context_item_from_snapshot(const sp_val *item)
{
	struct context_item *result = context_item_new();
	sp_val *id, *layer, *source, *content, *priority, *freshness, *protect, *reason;
	sp_val *estimate, *overhead, *group;

	if (need(item, "item_id", &id) < 0 || need(item, "layer", &layer) < 0)
		return NULL;

	if (!context_layer_parse(spv_as_str(layer), &result->layer))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "%s is not a valid ContextLayer", spv_repr(layer)));

	if (need(item, "source", &source) < 0 || need(item, "content", &content) < 0 ||
	    need(item, "priority", &priority) < 0 || need(item, "freshness", &freshness) < 0)
		return NULL;

	if (!freshness_parse(spv_as_str(freshness), &result->freshness))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "%s is not a valid Freshness", spv_repr(freshness)));

	if (need(item, "protected", &protect) < 0 || need(item, "inclusion_reason", &reason) < 0)
		return NULL;

	estimate = spv_get(item, "token_estimate");
	overhead = lookup(item, "token_overhead", spv_int(0));
	group = spv_get(item, "eviction_group");

	if (!spv_is_str(id) || sp_empty(sp_strip(spv_as_str(id))))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "context item id must be a non-empty string"));

	if (!spv_is_str(source) || sp_empty(sp_strip(spv_as_str(source))))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "context item source must be a non-empty string"));

	if (!spv_is_str(content))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "context item content must be text"));

	if (!spv_is_int(priority))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "context item priority must be an integer"));

	if (estimate && (!spv_is_int(estimate) || spv_as_int(estimate, 0) < 0))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "token estimate must be null or non-negative"));

	if (!spv_is_int(overhead) || spv_as_int(overhead, 0) < 0)
		return static_cast<struct context_item*>(sp_raise(&ValueError, "token overhead must be non-negative"));

	if (!spv_is_str(reason) || sp_empty(spv_as_str(reason)))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "inclusion reason must be a non-empty string"));

	if (group && (!spv_is_str(group) || sp_empty(spv_as_str(group))))
		return static_cast<struct context_item*>(sp_raise(&ValueError, "eviction group must be null or non-empty text"));

	result->item_id = spv_as_str(id);
	result->source = spv_as_str(source);
	result->content = spv_as_str(content);
	result->priority = spv_as_int(priority, 0);
	result->protected_ = spv_truthy(protect);
	result->token_estimate = estimate ? spv_copy(estimate) : NULL;
	result->token_overhead = spv_as_int(overhead, 0);
	result->inclusion_reason = spv_as_str(reason);
	result->reference = NULL;
	result->eviction_group = group ? spv_as_str(group) : NULL;
	result->truncatable = spv_truthy(lookup(item, "truncatable", spv_bool(true)));

	if (context_item_validate(result) < 0) {
		const char *message = sp_err_msg();

		sp_err_clear();

		return static_cast<struct context_item*>(sp_raise(&ValueError, "%s", message));
	}

	return result;
}

/**
 * @brief Tells whether a value is a list whose every item is a dict.
 *
 * @param value  The value.
 * @return true for a list of dicts, the empty list included.
 */

static bool list_of_dicts(const sp_val *value)
{
	const sp_val *item;

	if (!spv_is_list(value))
		return false;

	SPV_LIST_FOREACH(value, item) {
		if (!spv_is_dict(item))
			return false;
	}

	return true;
}

/**
 * @brief The items of a stored list, each as text.
 *
 * @param value  A list, or NULL.
 * @return The strings.
 * @exception TypeError when value is neither a list nor NULL.
 */

static struct sp_strv *text_items(const sp_val *value)
{
	struct sp_strv *result = sp_strv_new();
	const sp_val *item;

	if (spv_is_list(value)) {
		SPV_LIST_FOREACH(value, item)
			sp_strv_push(result, spv_to_str(item));

		return result;
	}

	if (spv_is_str(value) || spv_is_dict(value)) {
		struct sp_strv *keys = spv_is_dict(value) ? spv_keys(value) : NULL;
		const char *p = spv_is_str(value) ? spv_as_str(value) : NULL;

		if (keys)
			return keys;

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			sp_strv_push(result, sp_strndup(start, (size_t)(p - start)));
		}

		return result;
	}

	return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(value)));
}

/**
 * @brief Reads the snapshot fields; every failure is left pending for the caller.
 *
 * @param raw  The parsed snapshot.json, a dict of the supported schema.
 * @return The snapshot; NULL with a pending error.
 */

static struct session_snapshot *snapshot_fields(const sp_val *raw)
{
	struct session_configuration *configuration;
	struct compaction_artifact *artifact = NULL;
	struct in_flight_operation *in_flight = NULL;
	struct session_snapshot *snapshot;
	struct working_state *state;
	struct sp_vec *conversation, *items;
	struct sp_strv *source_ids, *references, *tool_log, *paths;
	sp_val *task_id, *field, *checkpoint, *reports, *reviews, *budget_state, *delegations;
	sp_val *tool_exposure, *standard_binding, *session_id, *trajectory, *copy;
	const sp_val *item;
	int64_t sequence;

	if (need(raw, "task_id", &task_id) < 0 || need(raw, "configuration", &field) < 0)
		return NULL;

	configuration = session_configuration_from_val(field);

	if (!configuration || need(raw, "working_state", &field) < 0)
		return NULL;

	state = working_state_from_val(field);

	if (!state || need(raw, "conversation", &field) < 0)
		return NULL;

	conversation = sp_vec_new();

	if (!spv_is_list(field))
		return static_cast<struct session_snapshot*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(field)));

	SPV_LIST_FOREACH(field, item) {
		struct conversation_message *message = message_from_val(item);

		if (!message)
			return NULL;

		sp_vec_push(conversation, message);
	}

	items = sp_vec_new();
	field = lookup(raw, "context_items", spv_list());

	if (!spv_is_list(field))
		return static_cast<struct session_snapshot*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(field)));

	SPV_LIST_FOREACH(field, item) {
		struct context_item *context = context_item_from_snapshot(item);

		if (!context)
			return NULL;

		sp_vec_push(items, context);
	}

	field = spv_get(raw, "in_flight");

	if (spv_truthy(field)) {
		in_flight = in_flight_operation_from_val(field);

		if (!in_flight)
			return NULL;
	}

	if (artifact_from_val(spv_get(raw, "compaction_artifact"), spv_as_str(task_id),
			      &artifact) < 0) {
		if (!sp_err_is(&SessionError))
			return NULL;

		/*
		 * A stale or malformed summary is expendable: the working
		 * state and the bounded raw conversation remain valid
		 * continuation sources.
		 */

		sp_err_clear();
		artifact = NULL;
	} else if (artifact) {
		struct compaction_validation_result *verdict;

		verdict = compaction_validate_compaction(state, artifact->structured_state,
							 artifact->conversation_summary->content,
							 NULL);

		if (!verdict) {
			if (!sp_err_is(&SessionError))
				return NULL;

			sp_err_clear();
			artifact = NULL;
		} else if (!verdict->valid) {
			artifact = NULL;
		}
	}

	checkpoint = spv_get(raw, "checkpoint");

	if (!spv_truthy(checkpoint))
		checkpoint = spv_dict();

	if (!spv_is_dict(checkpoint))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed checkpoint reference"));

	reports = lookup(raw, "exploration_reports", spv_list());

	if (!list_of_dicts(reports))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed exploration reports"));

	reviews = lookup(raw, "review_results", spv_list());

	if (!list_of_dicts(reviews))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed review results"));

	budget_state = lookup(raw, "budget_state", spv_dict());
	delegations = lookup(raw, "delegation_results", spv_list());
	tool_exposure = lookup(raw, "tool_exposure", spv_dict());

	if (!spv_is_dict(budget_state))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed budget state"));

	if (spv_truthy(budget_state) && !budget_manager_from_val(budget_state)) {
		const char *message = sp_err_msg();

		sp_err_clear();

		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed budget state: %s", message));
	}

	if (!list_of_dicts(delegations))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed delegation results"));

	if (!spv_is_dict(tool_exposure))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed tool exposure"));

	standard_binding = spv_get(raw, "standard_binding");

	if (standard_binding) {
		struct standard_binding *binding;

		if (!spv_is_dict(standard_binding))
			return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed standard binding"));

		binding = standard_binding_from_val(standard_binding);

		if (!binding)
			return NULL;

		standard_binding = standard_binding_to_val(binding);
	}

	field = lookup(raw, "standard_source_ids_used", spv_list());

	if (spv_is_list(field)) {
		SPV_LIST_FOREACH(field, item) {
			if (!spv_is_str(item))
				return static_cast<struct session_snapshot*>(sp_raise(&SessionError,
						"malformed standard source provenance"));
		}
	}

	source_ids = text_items(field);

	if (!source_ids || need(raw, "session_id", &session_id) < 0 ||
	    need(raw, "sequence", &field) < 0 || int_of(field, &sequence) < 0)
		return NULL;

	references = text_items(lookup(raw, "result_references", spv_list()));
	tool_log = references ? text_items(lookup(raw, "tool_log", spv_list())) : NULL;
	trajectory = lookup(raw, "trajectory", spv_list());

	if (!tool_log)
		return NULL;

	if (!spv_is_list(trajectory))
		return static_cast<struct session_snapshot*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(trajectory)));

	paths = text_items(lookup(checkpoint, "affected_paths", spv_list()));

	if (!paths)
		return NULL;

	snapshot = session_snapshot_new(spv_as_str(session_id), spv_as_str(task_id), sequence,
					configuration, state, conversation);

	if (!snapshot)
		return NULL;

	snapshot->context_items = items;
	snapshot->compaction_artifact = artifact;
	snapshot->result_references = references;
	snapshot->in_flight = in_flight;
	snapshot->tool_log = tool_log;
	snapshot->trajectory = spv_copy(trajectory);
	snapshot->progress_state = lookup(raw, "progress_state", spv_dict());
	snapshot->checkpoint_id = opt_text(spv_get(checkpoint, "checkpoint_id"));
	snapshot->checkpoint_status = opt_text(spv_get(checkpoint, "status"));
	snapshot->checkpoint_paths = paths;

#define COPY_FIELD(member, value)                       \
	do {                                            \
		copy = json_copy(value);                \
		if (sp_err())                           \
			return NULL;                    \
		snapshot->member = copy;                \
	} while (0)

	COPY_FIELD(exploration_reports, reports);
	COPY_FIELD(review_results, reviews);
	COPY_FIELD(budget_state, budget_state);
	COPY_FIELD(delegation_results, delegations);
	COPY_FIELD(tool_exposure, tool_exposure);

#undef COPY_FIELD

	snapshot->standard_binding = standard_binding;
	snapshot->standard_source_ids_used = source_ids;
	snapshot->standard_retrieval_cache_fingerprint =
		opt_text(spv_get(raw, "standard_retrieval_cache_fingerprint"));

	return snapshot;
}

/**
 * @brief Reads a snapshot back, re-validating every field.
 *
 * A stale or malformed compaction artifact is expendable and dropped; any
 * other damage refuses the snapshot.
 *
 * @param raw  The parsed snapshot.json.
 * @return The snapshot; NULL with a pending error.
 * @exception SessionError when raw is not a dict of the supported schema or
 *            a field is missing or malformed.
 */

struct session_snapshot *session_snapshot_from_val(const sp_val *raw)
{
	struct session_snapshot *snapshot;
	const char *message;

	if (!spv_is_dict(raw) ||
	    !spv_eq(spv_get(raw, "schema_version"), spv_int(SESSION_STORE_SESSION_SCHEMA_VERSION)))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "unsupported or malformed session snapshot"));

	/*
	 * Every field is validated again: a snapshot is read back after a
	 * crash or a version change, and continuing from a malformed one is
	 * worse than refusing to resume at all.
	 */

	snapshot = snapshot_fields(raw);

	if (snapshot || sp_err_is(&SessionError))
		return snapshot;

	if (!sp_err_is(&KeyError) && !sp_err_is(&TypeError) && !sp_err_is(&ValueError))
		return NULL;

	message = sp_err_msg();
	sp_err_clear();

	return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed session snapshot: %s", message));
}

/**
 * @brief Appends one event to a store.
 *
 * @param self   The store.
 * @param event  The event.
 * @return 0, or -1 with the store's pending error.
 */

int session_store_append(struct session_store *self, const struct session_event *event)
{
	return self->append(self->self, event);
}

/**
 * @brief Reads a session's events from a store.
 *
 * @param self            The store.
 * @param session_id      Session to read.
 * @param after_sequence  Only events with a greater sequence; 0 for all.
 * @return The events (struct session_event *); NULL with the store's pending error.
 */

struct sp_vec *session_store_events(struct session_store *self, const char *session_id,
				    int64_t after_sequence)
{
	return self->events(self->self, session_id, after_sequence);
}

/**
 * @brief Saves a snapshot in a store.
 *
 * @param self      The store.
 * @param snapshot  The snapshot.
 * @return 0, or -1 with the store's pending error.
 */

int session_store_save_snapshot(struct session_store *self,
				const struct session_snapshot *snapshot)
{
	return self->save_snapshot(self->self, snapshot);
}

/**
 * @brief Loads a session's snapshot from a store.
 *
 * @param self        The store.
 * @param session_id  Session to load.
 * @return The snapshot; NULL with the store's pending error.
 */

struct session_snapshot *session_store_load_snapshot(struct session_store *self,
						     const char *session_id)
{
	return self->load_snapshot(self->self, session_id);
}

/**
 * @brief The append entry of the store interface for a file store.
 *
 * @param self   The file store.
 * @param event  The event.
 * @return As file_session_store_append().
 */

static int file_append(void *self, const struct session_event *event)
{
	return file_session_store_append(static_cast<struct file_session_store*>(self), event);
}

/**
 * @brief The events entry of the store interface for a file store.
 *
 * @param self            The file store.
 * @param session_id      Session to read.
 * @param after_sequence  Only events with a greater sequence.
 * @return As file_session_store_events().
 */

static struct sp_vec *file_events(void *self, const char *session_id, int64_t after_sequence)
{
	return file_session_store_events(static_cast<struct file_session_store*>(self), session_id, after_sequence);
}

/**
 * @brief The save entry of the store interface for a file store.
 *
 * @param self      The file store.
 * @param snapshot  The snapshot.
 * @return As file_session_store_save_snapshot().
 */

static int file_save(void *self, const struct session_snapshot *snapshot)
{
	return file_session_store_save_snapshot(static_cast<struct file_session_store*>(self), snapshot);
}

/**
 * @brief The load entry of the store interface for a file store.
 *
 * @param self        The file store.
 * @param session_id  Session to load.
 * @return As file_session_store_load_snapshot().
 */

static struct session_snapshot *file_load(void *self, const char *session_id)
{
	return file_session_store_load_snapshot(static_cast<struct file_session_store*>(self), session_id);
}

/**
 * @brief Opens a store, creating its directory (mode 0700) when missing.
 *
 * @param root  Directory of the store.
 * @return The store; NULL with a pending error.
 * @exception OSError when the directory cannot be created.
 */

struct file_session_store *file_session_store_new(const char *root)
{
	struct file_session_store *self = SP_NEW(struct file_session_store);
	pthread_mutexattr_t attr;

	self->root = sp_path_pure(root);

	if (sp_fs_mkdir(self->root, 0700, true, true) < 0)
		return NULL;

	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&self->lock, &attr);
	pthread_mutexattr_destroy(&attr);
	self->last_sequence = sp_map_new();
	self->base.append = file_append;
	self->base.events = file_events;
	self->base.save_snapshot = file_save;
	self->base.load_snapshot = file_load;
	self->base.self = self;

	return self;
}

/**
 * @brief The directory of a session, created on request.
 *
 * @param self        The store.
 * @param session_id  The session.
 * @param create      Create it (mode 0700) when missing.
 * @return The directory; NULL with a pending error.
 * @exception SessionError for an invalid session id.
 * @exception OSError when the directory cannot be created.
 */

static char *session_dir(struct file_session_store *self, const char *session_id, bool create)
{
	char *path;

	if (validate_id(session_id, "session_id") < 0)
		return NULL;

	path = sp_path_div(self->root, session_id, NULL);

	if (create && sp_fs_mkdir(path, 0700, false, true) < 0)
		return NULL;

	return path;
}

/**
 * @brief The append steps that run under the store's lock.
 *
 * @param self   The store.
 * @param event  The event.
 * @param path   The session's log.
 * @param data   The line to append.
 * @return 0, or -1 with a pending error.
 */

static int append_locked(struct file_session_store *self, const struct session_event *event,
			 const char *path, const char *data)
{
	struct sp_bytes *raw;
	sp_val *cached;
	int64_t previous;
	int fd;

	if (sp_fs_exists(path)) {
		raw = sp_fs_read_bytes(path);

		if (!raw)
			return -1;

		if (raw->len && raw->data[raw->len - 1] != '\n') {
			size_t keep = raw->len;

			/*
			 * Discard only the crash-torn final record before a new
			 * append; complete earlier records were already parsed.
			 */

			while (keep > 0 && raw->data[keep - 1] != '\n')
				keep--;

			if (sp_fs_truncate(path, (int64_t)keep) < 0)
				return -1;
		}
	}

	/*
	 * The sequence is cached after the first append, so the log is read
	 * again once per process rather than on every event.
	 */

	cached = static_cast<sp_val*>(sp_map_get(self->last_sequence, event->session_id));

	if (cached) {
		previous = spv_as_int(cached, 0);
	} else {
		struct sp_vec *existing = file_session_store_events(self, event->session_id, 0);

		if (!existing)
			return -1;

		previous = existing->len
			? ((struct session_event *)existing->items[existing->len - 1])->sequence : 0;
	}

	/* A non-increasing sequence would make replay order ambiguous. */

	if (event->sequence <= previous)
		return SP_RAISE_INT(&SessionError, "session event sequence must increase");

	fd = sp_fd_open(path, O_WRONLY | O_APPEND | O_CREAT, 0666);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, data, strlen(data)) < 0 || sp_fd_fsync(fd) < 0) {
		struct sp_err_state *saved = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(saved);

		return -1;
	}

	if (sp_fd_close(fd) < 0)
		return -1;

	sp_map_set(self->last_sequence, event->session_id, spv_int(event->sequence));

	return 0;
}

/**
 * @brief Appends one event, repairing a crash-torn tail first.
 *
 * The line is flushed to disk before the call returns, and the log is kept
 * private (mode 0600).
 *
 * @param self   The store.
 * @param event  The event; its sequence must exceed the session's last one.
 * @return 0, or -1 with a pending error.
 * @exception SessionError for an invalid session id, a sequence that does
 *            not increase, or a log that cannot be trusted.
 * @exception OSError when the log cannot be written.
 */

int file_session_store_append(struct file_session_store *self,
			      const struct session_event *event)
{
	const char *directory = session_dir(self, event->session_id, true);
	sp_val *value;
	char *path, *data;
	int rc;

	if (!directory)
		return -1;

	path = sp_path_div(directory, "events.jsonl", NULL);
	value = session_event_to_val(event);

	if (!value)
		return -1;

	data = sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!data)
		return -1;

	data = sp_cat(data, "\n", NULL);
	pthread_mutex_lock(&self->lock);
	rc = append_locked(self, event, path, data);
	pthread_mutex_unlock(&self->lock);

	if (rc < 0)
		return -1;

	return sp_fs_chmod(path, 0600);
}

/**
 * @brief Parses one raw log line into an event.
 *
 * @param data  The bytes of the line, terminator included.
 * @param len   Number of bytes.
 * @return The event; NULL with a pending error.
 * @exception JSONDecodeError, UnicodeDecodeError or SessionError for a
 *            line that does not hold a valid event.
 */

static struct session_event *parse_line(const uint8_t *data, size_t len)
{
	sp_val *value;

	if (!sp_utf8_valid((const char *)data, len))
		return static_cast<struct session_event*>(sp_raise(&UnicodeDecodeError, "invalid UTF-8 in session event"));

	if (memchr(data, '\0', len))
		return static_cast<struct session_event*>(sp_raise(&JSONDecodeError, "Invalid control character"));

	value = sp_json_loads(sp_strndup((const char *)data, len));

	if (sp_err())
		return NULL;

	return session_event_from_val(value);
}

/**
 * @brief Reads the log, tolerating only a torn final line.
 *
 * @param self            The store.
 * @param session_id      Session to read.
 * @param after_sequence  Only events with a greater sequence; 0 for all.
 * @return The events (struct session_event *), empty when there is no log;
 *         NULL with a pending error.
 * @exception SessionError for an invalid session id, a malformed line that
 *            is not the torn last one, an event of another session, or a
 *            sequence that does not increase.
 */

struct sp_vec *file_session_store_events(struct file_session_store *self,
					 const char *session_id, int64_t after_sequence)
{
	const char *directory = session_dir(self, session_id, false);
	struct sp_vec *result;
	struct sp_bytes *raw;
	char *path;
	size_t start = 0, index = 0;
	int64_t last_sequence = 0;

	if (!directory)
		return NULL;

	path = sp_path_div(directory, "events.jsonl", NULL);

	if (!sp_fs_exists(path))
		return sp_vec_new();

	raw = sp_fs_read_bytes(path);

	if (!raw)
		return NULL;

	result = sp_vec_new();

	/* Lines end at \n, \r or \r\n, as a byte string splits them. */

	while (start < raw->len) {
		struct session_event *event;
		size_t end = start;
		bool terminated;

		while (end < raw->len && raw->data[end] != '\n' && raw->data[end] != '\r')
			end++;

		terminated = end < raw->len;

		if (terminated && raw->data[end] == '\r' && end + 1 < raw->len &&
		    raw->data[end + 1] == '\n')
			end++;

		if (terminated)
			end++;

		event = parse_line(raw->data + start, end - start);

		if (!event) {
			if (!sp_err_is(&JSONDecodeError) && !sp_err_is(&UnicodeDecodeError) &&
			    !sp_err_is(&SessionError))
				return NULL;

			sp_err_clear();

			/*
			 * An unterminated last line is an interrupted append
			 * and is dropped. Damage anywhere else means the log
			 * cannot be trusted.
			 */

			if (end == raw->len && raw->data[end - 1] != '\n')
				break;

			return static_cast<struct sp_vec*>(sp_raise(&SessionError, "malformed session event at line %zu",
					index + 1));
		}

		if (!sp_streq(event->session_id, session_id))
			return static_cast<struct sp_vec*>(sp_raise(&SessionError, "cross-session event detected"));

		if (event->sequence <= last_sequence)
			return static_cast<struct sp_vec*>(sp_raise(&SessionError, "session event sequence is not increasing"));

		last_sequence = event->sequence;

		if (event->sequence > after_sequence)
			sp_vec_push(result, event);

		start = end;
		index++;
	}

	return result;
}

/**
 * @brief Replaces the snapshot atomically; a resume never reads a partial one.
 *
 * @param self      The store.
 * @param snapshot  The snapshot.
 * @return 0, or -1 with a pending error.
 * @exception SessionError for an invalid session id or a snapshot that
 *            cannot be serialized.
 * @exception OSError when the file cannot be written.
 */

int file_session_store_save_snapshot(struct file_session_store *self,
				     const struct session_snapshot *snapshot)
{
	const char *directory = session_dir(self, snapshot->session_id, true);
	struct sp_atomic_opts opts = {
		.prefix = "snapshot-", .suffix = ".tmp", .mode = 0600, .sync_dir = true,
	};
	sp_val *value;
	char *data;
	int rc;

	if (!directory)
		return -1;

	value = session_snapshot_to_val(snapshot);

	if (!value)
		return -1;

	data = sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!data)
		return -1;

	/*
	 * The directory is flushed too, or a crash can lose the rename itself
	 * and leave the previous snapshot in place.
	 */

	pthread_mutex_lock(&self->lock);
	rc = sp_fs_write_text_atomic(sp_path_div(directory, "snapshot.json", NULL), data, &opts);
	pthread_mutex_unlock(&self->lock);

	return rc;
}

/**
 * @brief Loads and validates a session's snapshot.
 *
 * @param self        The store.
 * @param session_id  Session to load.
 * @return The snapshot; NULL with a pending error.
 * @exception SessionError when the snapshot is missing, malformed or of
 *            another session.
 */

struct session_snapshot *file_session_store_load_snapshot(struct file_session_store *self,
							  const char *session_id)
{
	const char *directory = session_dir(self, session_id, false);
	struct session_snapshot *snapshot;
	const char *text, *message;
	sp_val *value;

	if (!directory)
		return NULL;

	text = sp_fs_read_text(sp_path_div(directory, "snapshot.json", NULL));

	if (!text) {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();

		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "session snapshot not found"));
	}

	value = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();

		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "malformed session snapshot: %s", message));
	}

	snapshot = session_snapshot_from_val(value);

	if (!snapshot)
		return NULL;

	if (!sp_streq(snapshot->session_id, session_id))
		return static_cast<struct session_snapshot*>(sp_raise(&SessionError, "snapshot session ID mismatch"));

	return snapshot;
}

/**
 * @brief Creates a handle.
 *
 * @param store          Where the session is kept.
 * @param session_id     The session's identifier.
 * @param configuration  What the session runs under.
 * @param sequence       Sequence of the last event already in the log; 0 for
 *                       a new session.
 * @return The handle.
 */

struct session_handle *session_handle_new(struct session_store *store, const char *session_id,
					  struct session_configuration *configuration,
					  int64_t sequence)
{
	struct session_handle *self = SP_NEW(struct session_handle);

	self->store = store;
	self->session_id = session_id;
	self->configuration = configuration;
	self->sequence = sequence;

	return self;
}

/**
 * @brief Appends the session's next event.
 *
 * The sequence advances only when the store accepted the event.
 *
 * @param self        The handle.
 * @param event_type  What the event records.
 * @param task_id     Task the event belongs to.
 * @param payload     A dict, or NULL for an empty one.
 * @return The appended event; NULL with a pending error.
 * @exception SessionError for an invalid event, or when the store fails
 *            ("could not append session event: ...").
 */

struct session_event *session_handle_append(struct session_handle *self,
					    enum session_event_type event_type,
					    const char *task_id, const sp_val *payload)
{
	struct session_event *event;
	const char *message;

	self->sequence += 1;
	event = session_event_new(event_type, self->session_id, task_id, self->sequence,
				  spv_truthy(payload) ? payload : NULL);

	if (!event)
		return NULL;

	if (session_store_append(self->store, event) < 0) {
		self->sequence -= 1;

		if (sp_err_is(&SessionError) || !sp_err_is(&Exception))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();

		return static_cast<struct session_event*>(sp_raise(&SessionError, "could not append session event: %s", message));
	}

	return event;
}

/**
 * @brief Saves a snapshot of the session at its current sequence.
 *
 * @param self      The handle.
 * @param snapshot  The snapshot; its session and sequence must be the handle's.
 * @return 0, or -1 with a pending error.
 * @exception SessionError for a snapshot that does not match the handle, or
 *            when the store fails ("could not save session snapshot: ...").
 */

int session_handle_save(struct session_handle *self, const struct session_snapshot *snapshot)
{
	const char *message;

	if (!sp_streq(snapshot->session_id, self->session_id) ||
	    snapshot->sequence != self->sequence)
		return SP_RAISE_INT(&SessionError, "snapshot does not match session handle");

	if (session_store_save_snapshot(self->store, snapshot) < 0) {
		if (sp_err_is(&SessionError) || !sp_err_is(&Exception))
			return -1;

		message = sp_err_msg();
		sp_err_clear();

		return SP_RAISE_INT(&SessionError, "could not save session snapshot: %s", message);
	}

	return 0;
}

/**
 * @brief Refuses a stored configuration the session cannot resume under.
 *
 * @param self    The handle.
 * @param stored  The configuration found in the store.
 * @return 0, or -1 with a pending error.
 * @exception SessionCompatibilityError when workspace, project or runtime
 *            configuration differ.
 */

int session_handle_assert_compatible(const struct session_handle *self,
				     const struct session_configuration *stored)
{
	if (!session_configuration_compatible_with(stored, self->configuration))
		return SP_RAISE_INT(&SessionCompatibilityError,
				    "workspace/project/runtime configuration mismatch");

	return 0;
}

/**
 * @brief The first of two texts that is not empty, else the second.
 *
 * @param first   Preferred text.
 * @param second  Fallback.
 * @return first when it is not NULL or "", else second.
 */

static const char *first_of(const char *first, const char *second)
{
	return sp_empty(first) ? second : first;
}

/**
 * @brief The text of a binding dict's field.
 *
 * @param binding  The dict.
 * @param key      The field.
 * @return Its text, or NULL when absent or null.
 */

static const char *binding_text(const sp_val *binding, const char *key)
{
	return opt_text(spv_get(binding, key));
}

/**
 * @brief Checks the bound standard of a stored session against the store.
 *
 * @param standard_store  The normative-standard store.
 * @param binding         The stored binding dict; replaced by the store's
 *                        when only the indexes changed.
 * @param index_changed   Receives whether the retrieval indexes changed.
 * @param old_index       Receives the stored lexical index fingerprint.
 * @param old_retrieval   Receives the stored retrieval fingerprint.
 * @return 0, or -1 with a pending error.
 * @exception SessionCompatibilityError when the bound source is unavailable
 *            or has changed.
 */

static int check_standard(struct standard_store *standard_store, sp_val **binding,
			  bool *index_changed, const char **old_index, const char **old_retrieval)
{
	struct standard_binding *persisted = standard_binding_from_val(*binding);
	struct standard_binding *available;
	const char *message;

	if (!persisted)
		return -1;

	available = standard_store_binding(standard_store, persisted->standard_id,
					   persisted->revision, persisted->bound_at);

	if (!available) {
		if (!sp_err_is(&Exception))
			return -1;

		message = sp_err_msg();
		sp_err_clear();

		return SP_RAISE_INT(&SessionCompatibilityError,
				    "Resume blocked: bound canonical normative source is unavailable\n"
				    "Bound standard: %s\nrevision %s\ncorpus %s\n"
				    "Current standard: unavailable (%s)", persisted->standard_id,
				    persisted->revision, persisted->corpus_manifest_sha256, message);
	}

	if (!sp_streq(persisted->pdf_sha256, available->pdf_sha256) ||
	    !sp_streq(persisted->corpus_manifest_sha256, available->corpus_manifest_sha256) ||
	    !sp_streq(persisted->revision, available->revision))
		return SP_RAISE_INT(&SessionCompatibilityError,
				    "Bound standard:\n  %s\n  revision %s\n  corpus %s\n"
				    "Current standard:\n  %s\n  revision %s\n  corpus %s\n"
				    "Resume blocked: canonical normative source changed",
				    persisted->standard_id, persisted->revision,
				    persisted->corpus_manifest_sha256, available->standard_id,
				    available->revision, available->corpus_manifest_sha256);

	if (!sp_streq(first_of(persisted->retrieval_fingerprint, persisted->index_fingerprint),
		      first_of(available->retrieval_fingerprint, available->index_fingerprint))) {
		*index_changed = true;
		*old_index = persisted->index_fingerprint;
		*old_retrieval = first_of(persisted->retrieval_fingerprint,
					  persisted->index_fingerprint);
		*binding = standard_binding_to_val(available);
	}

	return 0;
}

/**
 * @brief Replays the logged events after the snapshot onto the restored state.
 *
 * @param store       Where the session is kept.
 * @param session_id  The session.
 * @param stored      The stored snapshot.
 * @param state       The working state to bring forward.
 * @param in_flight   The operation open at the end; updated in place.
 * @param sequence    Receives the last replayed sequence.
 * @return 0, or -1 with a pending error.
 */

static int replay_events(struct session_store *store, const char *session_id,
			 const struct session_snapshot *stored, struct working_state *state,
			 struct in_flight_operation **in_flight, int64_t *sequence)
{
	struct sp_vec *events = session_store_events(store, session_id, stored->sequence);
	size_t i;

	if (!events)
		return -1;

	for (i = 0; i < events->len; i++) {
		const struct session_event *event = static_cast<const struct session_event*>(events->items[i]);
		const sp_val *payload = event->payload;

		*sequence = event->sequence;

		switch (event->event_type) {
		case SESSION_EVENT_TYPE_WORKING_STATE_TRANSITION: {
			const sp_val *raw = spv_get(payload, "state_event");
			struct state_event *transition;

			if (!spv_is_dict(raw))
				break;

			transition = state_event_from_val(raw);

			if (!transition)
				return -1;

			if (!sp_set_has(state->applied_event_ids, transition->event_id) &&
			    working_state_apply(state, transition) < 0)
				return -1;

			break;
		}
		case SESSION_EVENT_TYPE_TOOL_ACTION_STARTED:
			*in_flight = in_flight_operation_new(
				"tool",
				spv_to_str(lookup(payload, "tool_call_id", spv_str("unknown"))),
				spv_to_str(lookup(payload, "tool_name", spv_str("unknown"))),
				spv_truthy(lookup(payload, "mutating", spv_bool(false))));
			break;
		case SESSION_EVENT_TYPE_MODEL_TURN_STARTED:
			*in_flight = in_flight_operation_new("model", event->event_id,
							     "model_complete", false);
			break;
		case SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED:
		case SESSION_EVENT_TYPE_MODEL_TURN_COMPLETED:
			*in_flight = NULL;
			break;
		default:
			break;
		}
	}

	return 0;
}

/**
 * @brief Grounds an interrupted tool call as cancelled and answers it in the conversation.
 *
 * @param state         The restored working state.
 * @param conversation  The restored conversation; a result message is appended.
 * @param in_flight     The interrupted tool call.
 * @return 0, or -1 with a pending error.
 */

static int cancel_in_flight(struct working_state *state, struct sp_vec *conversation,
			    const struct in_flight_operation *in_flight)
{
	char *action_id = sp_cat("resume_interrupted_",
				 sp_re_sub_p("[^A-Za-z0-9_-]", 0, "_", in_flight->operation_id, 0),
				 NULL);
	struct conversation_message *message;
	bool known = false;
	size_t i;

	for (i = 0; i < state->actions->len; i++) {
		const struct action_record *item = static_cast<const struct action_record*>(state->actions->items[i]);

		known = known || sp_streq(item->action_id, action_id);
	}

	if (!known) {
		sp_val *data = spv_dict_of(
			"action_id", spv_str(action_id),
			"kind", spv_str(action_kind_str(ACTION_KIND_TOOL)),
			"name", spv_str(in_flight->name),
			"observed_status", spv_str("cancelled"),
			"category", spv_str("interrupted"),
			"summary", spv_str("tool outcome was not grounded before interruption"),
			"round_number", spv_int(state->current_round), NULL);
		struct state_event *event = state_event_create(STATE_EVENT_TYPE_ACTION_CANCELLED,
							       state->task_id, STATE_SOURCE_HARNESS,
							       data);

		if (!event || working_state_apply(state, event) < 0)
			return -1;
	}

	message = conversation_message_of(
		"user", NULL,
		tool_result_block_new(in_flight->operation_id,
				      "ERROR: the prior tool operation was interrupted; its outcome "
				      "is unknown and it was not automatically repeated.", true),
		NULL);

	if (!message)
		return -1;

	sp_vec_push(conversation, message);

	return 0;
}

/**
 * @brief Answers every tool call of the conversation that has no result.
 *
 * A crash between calls of a multi-tool assistant turn may leave later
 * calls without results: they are cancelled explicitly, never replayed.
 *
 * @param conversation  The restored conversation; a result message is
 *                      appended when calls are missing.
 * @return 0, or -1 with a pending error.
 */

static int cancel_unanswered(struct sp_vec *conversation)
{
	struct sp_vec *outstanding = sp_vec_new(), *results;
	struct sp_set *answered = sp_set_new();
	struct conversation_message *message;
	size_t i, j;

	for (i = 0; i < conversation->len; i++) {
		const struct conversation_message *item = static_cast<const struct conversation_message*>(conversation->items[i]);

		for (j = 0; j < item->content->len; j++) {
			const struct content_block *block = static_cast<const struct content_block*>(item->content->items[j]);

			if (block->kind == CONTENT_BLOCK_TOOL_USE)
				sp_vec_push(outstanding, (void *)block);
			else if (block->kind == CONTENT_BLOCK_TOOL_RESULT)
				sp_set_add(answered,
					   ((const struct tool_result_block *)block)->tool_call_id);
		}
	}

	results = sp_vec_new();

	for (i = 0; i < outstanding->len; i++) {
		const struct tool_use_block *block = static_cast<const struct tool_use_block*>(outstanding->items[i]);

		if (!sp_set_has(answered, block->id))
			sp_vec_push(results, tool_result_block_new(
					    block->id, "ERROR: this tool operation was interrupted; "
					    "it was not automatically repeated.", true));
	}

	if (!results->len)
		return 0;

	message = conversation_message_new("user", results, NULL);

	if (!message)
		return -1;

	sp_vec_push(conversation, message);

	return 0;
}

/**
 * @brief A restored snapshot: the stored one carried forward to a new state.
 *
 * @param stored        The stored snapshot.
 * @param session_id    The session.
 * @param sequence      The sequence the restored snapshot reflects.
 * @param current       The resuming configuration.
 * @param state         The restored working state.
 * @param conversation  The restored conversation.
 * @param in_flight     The operation still open, or NULL.
 * @param binding       The standard binding dict, or NULL.
 * @param fingerprint   The retrieval cache fingerprint, or NULL.
 * @return The snapshot; NULL with a pending error.
 */

static struct session_snapshot *carry_forward(const struct session_snapshot *stored,
					      const char *session_id, int64_t sequence,
					      struct session_configuration *current,
					      struct working_state *state,
					      struct sp_vec *conversation,
					      struct in_flight_operation *in_flight,
					      sp_val *binding, const char *fingerprint)
{
	struct session_snapshot *restored = session_snapshot_new(session_id, stored->task_id,
								 sequence, current, state,
								 conversation);

	if (!restored)
		return NULL;

	restored->context_items = stored->context_items;
	restored->compaction_artifact = stored->compaction_artifact;
	restored->result_references = stored->result_references;
	restored->in_flight = in_flight;
	restored->tool_log = stored->tool_log;
	restored->trajectory = stored->trajectory;
	restored->progress_state = stored->progress_state;
	restored->checkpoint_id = stored->checkpoint_id;
	restored->checkpoint_status = stored->checkpoint_status;
	restored->checkpoint_paths = stored->checkpoint_paths;
	restored->exploration_reports = stored->exploration_reports;
	restored->review_results = stored->review_results;
	restored->budget_state = stored->budget_state;
	restored->delegation_results = stored->delegation_results;
	restored->tool_exposure = stored->tool_exposure;
	restored->standard_binding = binding;
	restored->standard_source_ids_used = stored->standard_source_ids_used;
	restored->standard_retrieval_cache_fingerprint = fingerprint;

	return restored;
}

/**
 * @brief Restores a snapshot and replays the durable reducer events after it.
 *
 * An unmatched tool start becomes a cancelled grounded action and a
 * synthetic error result; it is deliberately never re-executed. Tool calls
 * left without a result by a crash are cancelled the same way. The resume is
 * appended to the log and the restored snapshot is saved.
 *
 * When a standard is bound and a standard store is given, the bound source
 * must still be the one the store holds; an index that changed underneath
 * is recorded and invalidates the cached retrieval.
 *
 * @param store           Where the session is kept.
 * @param session_id      Session to restore.
 * @param current         Configuration of the resuming process.
 * @param standard_store  The normative-standard store, or NULL to skip the
 *                        check of the bound standard.
 * @param handle          Receives the handle of the resumed session.
 * @param snapshot        Receives the restored snapshot.
 * @return 0, or -1 with a pending error.
 * @exception SessionCompatibilityError when the configuration differs or the
 *            bound standard is unavailable or has changed.
 * @exception SessionError when the snapshot or the log cannot be read, or
 *            the resume cannot be recorded.
 */

int session_store_restore_session(struct session_store *store, const char *session_id,
				  struct session_configuration *current,
				  struct standard_store *standard_store,
				  struct session_handle **handle,
				  struct session_snapshot **snapshot)
{
	struct session_snapshot *stored, *restored;
	struct in_flight_operation *in_flight;
	struct working_state *state;
	struct session_handle *live;
	struct sp_vec *conversation;
	sp_val *binding, *state_val;
	const char *old_index = NULL, *old_retrieval = NULL, *fingerprint;
	bool index_changed = false;
	int64_t sequence;

	stored = session_store_load_snapshot(store, session_id);

	if (!stored)
		return -1;

	if (!session_configuration_compatible_with(stored->configuration, current))
		return SP_RAISE_INT(&SessionCompatibilityError,
				    "workspace/project/runtime configuration mismatch");

	binding = stored->standard_binding;

	if (binding && standard_store &&
	    check_standard(standard_store, &binding, &index_changed, &old_index,
			   &old_retrieval) < 0)
		return -1;

	state_val = working_state_to_val(stored->working_state);
	state = state_val ? working_state_from_val(state_val) : NULL;

	if (!state)
		return -1;

	conversation = sp_vec_copy(stored->conversation);
	in_flight = stored->in_flight;
	sequence = stored->sequence;

	if (replay_events(store, session_id, stored, state, &in_flight, &sequence) < 0)
		return -1;

	if (state->terminal_status == TERMINAL_STATUS_INTERRUPTED) {
		struct state_event *event = state_event_create(STATE_EVENT_TYPE_TASK_RESUMED,
							       state->task_id, STATE_SOURCE_HARNESS,
							       NULL);

		if (!event || working_state_apply(state, event) < 0)
			return -1;
	}

	if (in_flight && sp_streq(in_flight->kind, "tool")) {
		if (cancel_in_flight(state, conversation, in_flight) < 0)
			return -1;

		in_flight = NULL;
	}

	if (cancel_unanswered(conversation) < 0)
		return -1;

	if (index_changed && spv_is_dict(binding))
		fingerprint = first_of(binding_text(binding, "retrieval_fingerprint"),
				       binding_text(binding, "index_fingerprint"));
	else
		fingerprint = stored->standard_retrieval_cache_fingerprint;

	restored = carry_forward(stored, session_id, sequence, current, state, conversation,
				 in_flight, binding, fingerprint);

	if (!restored)
		return -1;

	live = session_handle_new(store, session_id, current, sequence);

	if (index_changed) {
		sp_val *payload = spv_dict_of(
			"old_retrieval_fingerprint", spv_str(old_retrieval),
			"new_retrieval_fingerprint",
			spv_str(first_of(binding_text(binding, "retrieval_fingerprint"),
					 binding_text(binding, "index_fingerprint"))),
			"components",
			spv_dict_of("lexical", spv_copy(spv_get(binding, "index_fingerprint")),
				    "vector", spv_copy(spv_get(binding, "vector_index_fingerprint")),
				    "cross_references",
				    spv_copy(spv_get(binding, "cross_reference_index_fingerprint")),
				    NULL),
			"canonical_source_unchanged", spv_bool(true),
			"cached_retrieval_invalidated", spv_bool(true), NULL);

		if (!session_handle_append(live, SESSION_EVENT_TYPE_STANDARD_RETRIEVAL_CHANGED,
					   state->task_id, payload))
			return -1;

		if (!sp_streq(old_index, binding_text(binding, "index_fingerprint"))) {
			payload = spv_dict_of(
				"old_index_fingerprint", spv_str(old_index),
				"new_index_fingerprint",
				spv_copy(spv_get(binding, "index_fingerprint")),
				"canonical_source_unchanged", spv_bool(true),
				"cached_retrieval_invalidated", spv_bool(true), NULL);

			if (!session_handle_append(live, SESSION_EVENT_TYPE_STANDARD_INDEX_CHANGED,
						   state->task_id, payload))
				return -1;
		}
	}

	if (!session_handle_append(live, SESSION_EVENT_TYPE_SESSION_RESUMED, state->task_id,
				   spv_dict_of("from_sequence", spv_int(stored->sequence), NULL)))
		return -1;

	restored = carry_forward(restored, session_id, live->sequence, current, state,
				 restored->conversation, restored->in_flight, binding,
				 restored->standard_retrieval_cache_fingerprint);

	if (!restored || session_handle_save(live, restored) < 0)
		return -1;

	*handle = live;
	*snapshot = restored;

	return 0;
}
