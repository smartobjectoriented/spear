/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Canonical, provider-neutral training trajectory capture.
 *
 * The records built here are evidence for later dataset construction. They
 * are deliberately not trainer-specific examples and never contain private
 * provider reasoning or wire payloads.
 */

#include <client/training/training_data.h>

#include <string.h>

#include <client/evidence/verification.h>
#include <client/harness/tool_router.h>
#include <client/models/model_backend.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/task/working_state.h>
#include <client/training/training_store.h>

SP_EXC_DEFINE(TrainingDataError, ValueError);

static const char *const KEY_PATTERN =
	"(?:^|[_-])(?:authorization|api[_-]?key|password|passwd|secret|token|credential)"
	"(?:$|[_-])";

/**
 * @brief One secret-shaped pattern and the category its matches are counted under.
 */

struct redaction_pattern {
	const char *kind;
	const char *pattern;
	int flags;
};

static const struct redaction_pattern PATTERNS[] = {
	{ "private_key",
	  "-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----.*?"
	  "-----END (?:RSA |EC |OPENSSH )?PRIVATE KEY-----", SP_RE_S },
	{ "authorization", "(?i)\\bAuthorization\\s*:\\s*\\S+(?:\\s+\\S+)?", 0 },
	{ "api_key", "\\b(?:sk|rk|pk)-[A-Za-z0-9_-]{16,}\\b", 0 },
	{ "credential",
	  "(?i)\\b(password|passwd|api[_-]?key|secret|token)\\s*[:=]\\s*"
	  "([^\\s,;]+)", 0 },
	{ "environment_credential",
	  "(?im)\\b[A-Z][A-Z0-9_]*(?:TOKEN|SECRET|PASSWORD|PASSWD|API_KEY)"
	  "\\s*=\\s*[^\\s,;]+", 0 },
};

static const char *const TURN_FIELDS[] = {
	"turn_id", "episode_id", "task_id", "session_id", "turn_index", "role", "purpose",
	"primary_candidate", "system", "messages", "tool_view_hash", "tool_names",
	"tools_enabled", "assistant_output", "stop_reason", "tool_calls", "labels",
	"recovers_turn_ids", "mutation_generation_before", "mutation_generation_after",
	"verification_generation", "model_action_id", "usage", "error", "provenance",
	"memory_provenance_ids",
};

/* The first 13 fields of a turn have no default. */

#define TURN_REQUIRED 13

static const char *const CALL_FIELDS[] = {
	"tool_call_id", "name", "arguments", "action_id", "status", "model_content",
	"result_reference", "provenance",
};

/* The first 3 fields of a tool call have no default. */

#define CALL_REQUIRED 3

/**
 * @brief Gives the stored text of an eligibility.
 *
 * @param value  The eligibility.
 * @return Its text, as written in episodes and manifests.
 */

const char *training_eligibility_str(enum training_eligibility value)
{
	switch (value) {
	case TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE:
		return "positive_candidate";
	case TRAINING_ELIGIBILITY_FAILURE_TRAJECTORY:
		return "failure_trajectory";
	case TRAINING_ELIGIBILITY_INCOMPLETE:
		return "incomplete";
	case TRAINING_ELIGIBILITY_EXCLUDED:
		return "excluded";
	}

	return "excluded";
}

/**
 * @brief Gives the stored text of a provenance class.
 *
 * @param value  The provenance class.
 * @return Its text, as written in a turn's provenance list.
 */

const char *training_provenance_str(enum training_provenance value)
{
	switch (value) {
	case TRAINING_PROVENANCE_LOCAL_USER:
		return "local_user";
	case TRAINING_PROVENANCE_LOCAL_WORKSPACE:
		return "local_workspace";
	case TRAINING_PROVENANCE_DURABLE_MEMORY:
		return "durable_memory";
	case TRAINING_PROVENANCE_GENERATED:
		return "generated";
	case TRAINING_PROVENANCE_EXTERNAL_WEB:
		return "external_web";
	case TRAINING_PROVENANCE_TOOL_OUTPUT:
		return "tool_output";
	case TRAINING_PROVENANCE_LICENSED_STANDARD:
		return "licensed_standard";
	}

	return "generated";
}

/**
 * @brief Names the type of a value as error messages do.
 *
 * @param v  The value.
 * @return "NoneType", "bool", "int", "float", "str", "list", "dict" or "object".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	case SPV_PTR:
		break;
	}

	return "object";
}

/**
 * @brief Reads an optional text field: None stays NULL, any other value its text.
 *
 * @param v  The value.
 * @return The text, or NULL for None.
 */

static const char *opt_str(const sp_val *v)
{
	if (!v)
		return NULL;

	if (spv_is_str(v))
		return spv_as_str(v);

	return spv_to_str(v);
}

/**
 * @brief Reads a required text field: any value gives its text.
 *
 * @param v  The value.
 * @return The text; "None" for None.
 */

static const char *req_str(const sp_val *v)
{
	if (spv_is_str(v))
		return spv_as_str(v);

	return spv_to_str(v);
}

/**
 * @brief Reads a list of texts.
 *
 * @param v  The value: a list, or None for an empty list.
 * @return The texts, every item as its text.
 */

static struct sp_strv *str_list(const sp_val *v)
{
	struct sp_strv *out = sp_strv_new();
	sp_val *item;

	SPV_LIST_FOREACH(v, item) {
		sp_strv_push(out, req_str(item));
	}

	return out;
}

/**
 * @brief Gives an optional text as a value.
 *
 * @param s  The text; NULL for None.
 * @return The value.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Builds the message of a call that lacks required arguments.
 *
 * @param cls      Class whose constructor was called.
 * @param missing  Names of the missing arguments, in declaration order.
 * @return "<cls>.__init__() missing N required positional argument(s): 'a', 'b', and 'c'".
 */

static char *missing_message(const char *cls, const struct sp_strv *missing)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_addf(buf, "%s.__init__() missing %zu required positional argument%s: ", cls,
		    missing->len, missing->len == 1 ? "" : "s");

	for (i = 0; i < missing->len; i++) {
		if (i > 0)
			sp_buf_add(buf, missing->len == 2 ? " and " :
				   (i == missing->len - 1 ? ", and " : ", "));

		sp_buf_addf(buf, "'%s'", missing->items[i]);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Tells whether a name is one of a list of field names.
 *
 * @param fields  The field names.
 * @param count   How many there are.
 * @param name    The name.
 * @return True when it is.
 */

static bool is_field(const char *const *fields, size_t count, const char *name)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (strcmp(fields[i], name) == 0)
			return true;
	}

	return false;
}

/**
 * @brief Copies a mapping field, failing as the dict constructor does.
 *
 * @param v  The value.
 * @return A shallow copy of the dict; NULL with a pending TypeError or
 *         ValueError when v is not a dict.
 */

static sp_val *as_dict(const sp_val *v)
{
	if (spv_is_dict(v))
		return spv_copy(v);

	if (spv_is_list(v) || spv_is_str(v)) {
		if (spv_len(v) == 0)
			return spv_dict();

		return static_cast<sp_val*>(sp_raise(&TypeError,
				"cannot convert dictionary update sequence element #0 to a sequence"));
	}

	return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(v)));
}

/**
 * @brief Allocates a tool call with the default field values.
 *
 * @return The call: every text NULL but provenance, arguments an empty dict.
 */

struct training_tool_call *training_tool_call_new(void)
{
	struct training_tool_call *self = SP_NEW(struct training_tool_call);

	self->arguments = spv_dict();
	self->provenance = training_provenance_str(TRAINING_PROVENANCE_TOOL_OUTPUT);

	return self;
}

/**
 * @brief Gives a tool call as a dict, field by field.
 *
 * @param self  The call.
 * @return A fresh dict with one key per field.
 */

sp_val *training_tool_call_to_val(const struct training_tool_call *self)
{
	return spv_dict_of("tool_call_id", spv_str(self->tool_call_id),
			   "name", spv_str(self->name),
			   "arguments", spv_deepcopy(self->arguments),
			   "action_id", str_or_none(self->action_id),
			   "status", str_or_none(self->status),
			   "model_content", str_or_none(self->model_content),
			   "result_reference", str_or_none(self->result_reference),
			   "provenance", str_or_none(self->provenance),
			   NULL);
}

/**
 * @brief Builds a tool call from its dict form.
 *
 * @param raw  Dict with the fields of a call; the optional ones may be absent.
 * @return The call; NULL with a pending error.
 * @exception TypeError when raw is not a dict, omits tool_call_id, name or
 *            arguments, or holds a key that is not a field.
 */

struct training_tool_call *training_tool_call_from_val(const sp_val *raw)
{
	struct training_tool_call *self;
	struct sp_strv *missing = sp_strv_new();
	const char *key;
	sp_val *value;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct training_tool_call*>(sp_raise(&TypeError, "training.training_data.TrainingToolCall() argument "
				"after ** must be a mapping, not %s", type_name(raw)));

	SPV_DICT_FOREACH(raw, key, value) {
		(void)value;

		if (!is_field(CALL_FIELDS, SP_ARRAY_LEN(CALL_FIELDS), key))
			return static_cast<struct training_tool_call*>(sp_raise(&TypeError, "TrainingToolCall.__init__() got an unexpected "
					"keyword argument '%s'", key));
	}

	for (i = 0; i < CALL_REQUIRED; i++) {
		if (!spv_has(raw, CALL_FIELDS[i]))
			sp_strv_push(missing, CALL_FIELDS[i]);
	}

	if (missing->len)
		return static_cast<struct training_tool_call*>(sp_raise(&TypeError, "%s", missing_message("TrainingToolCall", missing)));

	self = training_tool_call_new();
	self->tool_call_id = req_str(spv_get(raw, "tool_call_id"));
	self->name = req_str(spv_get(raw, "name"));
	self->arguments = spv_deepcopy(spv_get(raw, "arguments"));
	self->action_id = opt_str(spv_get(raw, "action_id"));
	self->status = opt_str(spv_get(raw, "status"));
	self->model_content = opt_str(spv_get(raw, "model_content"));
	self->result_reference = opt_str(spv_get(raw, "result_reference"));

	if (spv_has(raw, "provenance"))
		self->provenance = opt_str(spv_get(raw, "provenance"));

	return self;
}

/**
 * @brief Allocates a turn with the default field values.
 *
 * @return The turn: empty lists, zero generations, "" output, NULL optionals.
 */

struct training_turn *training_turn_new(void)
{
	struct training_turn *self = SP_NEW(struct training_turn);

	self->messages = spv_list();
	self->tool_names = sp_strv_new();
	self->assistant_output = "";
	self->tool_calls = sp_vec_new();
	self->labels = sp_strv_new();
	self->recovers_turn_ids = sp_strv_new();
	self->provenance = sp_strv_new();
	self->memory_provenance_ids = sp_strv_new();

	return self;
}

/**
 * @brief Gives a turn as a dict, field by field, tool calls included.
 *
 * @param self  The turn.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *training_turn_to_val(const struct training_turn *self)
{
	sp_val *calls = spv_list();
	size_t i;

	for (i = 0; i < self->tool_calls->len; i++)
		spv_append(calls, training_tool_call_to_val(static_cast<const struct training_tool_call*>(self->tool_calls->items[i])));

	return spv_dict_of("turn_id", spv_str(self->turn_id),
			   "episode_id", spv_str(self->episode_id),
			   "task_id", spv_str(self->task_id),
			   "session_id", str_or_none(self->session_id),
			   "turn_index", spv_int(self->turn_index),
			   "role", spv_str(self->role),
			   "purpose", spv_str(self->purpose),
			   "primary_candidate", spv_bool(self->primary_candidate),
			   "system", spv_str(self->system),
			   "messages", spv_deepcopy(self->messages),
			   "tool_view_hash", spv_str(self->tool_view_hash),
			   "tool_names", spv_from_strv(self->tool_names),
			   "tools_enabled", spv_bool(self->tools_enabled),
			   "assistant_output", spv_str(self->assistant_output),
			   "stop_reason", str_or_none(self->stop_reason),
			   "tool_calls", calls,
			   "labels", spv_from_strv(self->labels),
			   "recovers_turn_ids", spv_from_strv(self->recovers_turn_ids),
			   "mutation_generation_before", spv_int(self->mutation_generation_before),
			   "mutation_generation_after", spv_int(self->mutation_generation_after),
			   "verification_generation", spv_copy(self->verification_generation),
			   "model_action_id", str_or_none(self->model_action_id),
			   "usage", spv_deepcopy(self->usage),
			   "error", str_or_none(self->error),
			   "provenance", spv_from_strv(self->provenance),
			   "memory_provenance_ids", spv_from_strv(self->memory_provenance_ids),
			   NULL);
}

/**
 * @brief Builds a turn from its dict form, failing as the dataclass constructor does.
 *
 * Shared by episodes and drafts, which wrap the TypeError in their own
 * TrainingDataError message.
 *
 * @param raw  Dict with the fields of a turn.
 * @return The turn; NULL with a pending error.
 * @exception AttributeError when raw is not a dict.
 * @exception TypeError when a required field is absent or a tool call is malformed.
 */

static struct training_turn *turn_from_raw(const sp_val *raw)
{
	struct training_turn *self;
	struct sp_strv *missing = sp_strv_new();
	struct sp_vec *calls = sp_vec_new();
	sp_val *raw_calls;
	sp_val *item;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct training_turn*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
				type_name(raw)));

	raw_calls = spv_get(raw, "tool_calls");

	if (raw_calls && !spv_is_list(raw_calls))
		return static_cast<struct training_turn*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(raw_calls)));

	SPV_LIST_FOREACH(raw_calls, item) {
		struct training_tool_call *call = training_tool_call_from_val(item);

		if (!call)
			return NULL;

		sp_vec_push(calls, call);
	}

	for (i = 0; i < TURN_REQUIRED; i++) {
		if (!spv_has(raw, TURN_FIELDS[i]))
			sp_strv_push(missing, TURN_FIELDS[i]);
	}

	if (missing->len)
		return static_cast<struct training_turn*>(sp_raise(&TypeError, "%s", missing_message("TrainingTurn", missing)));

	self = training_turn_new();
	self->turn_id = req_str(spv_get(raw, "turn_id"));
	self->episode_id = req_str(spv_get(raw, "episode_id"));
	self->task_id = req_str(spv_get(raw, "task_id"));
	self->session_id = opt_str(spv_get(raw, "session_id"));
	self->turn_index = spv_as_int(spv_get(raw, "turn_index"), 0);
	self->role = req_str(spv_get(raw, "role"));
	self->purpose = req_str(spv_get(raw, "purpose"));
	self->primary_candidate = spv_truthy(spv_get(raw, "primary_candidate"));
	self->system = req_str(spv_get(raw, "system"));
	self->messages = spv_deepcopy(spv_get(raw, "messages"));

	if (!self->messages)
		self->messages = spv_list();

	self->tool_view_hash = req_str(spv_get(raw, "tool_view_hash"));
	self->tool_names = str_list(spv_get(raw, "tool_names"));
	self->tools_enabled = spv_truthy(spv_get(raw, "tools_enabled"));

	if (spv_has(raw, "assistant_output"))
		self->assistant_output = req_str(spv_get(raw, "assistant_output"));

	self->stop_reason = opt_str(spv_get(raw, "stop_reason"));
	self->tool_calls = calls;
	self->labels = str_list(spv_get(raw, "labels"));
	self->recovers_turn_ids = str_list(spv_get(raw, "recovers_turn_ids"));
	self->mutation_generation_before =
		spv_as_int(spv_get(raw, "mutation_generation_before"), 0);
	self->mutation_generation_after =
		spv_as_int(spv_get(raw, "mutation_generation_after"), 0);
	self->verification_generation = spv_copy(spv_get(raw, "verification_generation"));
	self->model_action_id = opt_str(spv_get(raw, "model_action_id"));
	self->usage = spv_deepcopy(spv_get(raw, "usage"));
	self->error = opt_str(spv_get(raw, "error"));
	self->provenance = str_list(spv_get(raw, "provenance"));
	self->memory_provenance_ids = str_list(spv_get(raw, "memory_provenance_ids"));

	return self;
}

/**
 * @brief Builds a turn from its dict form.
 *
 * Keys that are not fields are dropped, so a turn written by a newer harness
 * stays readable.
 *
 * @param raw  Dict with the fields of a turn; defaulted ones may be absent.
 * @return The turn; NULL with a pending error.
 * @exception AttributeError when raw is not a dict.
 * @exception TypeError when a required field is absent or a tool call is malformed.
 */

struct training_turn *training_turn_from_val(const sp_val *raw)
{
	return turn_from_raw(raw);
}

/**
 * @brief Allocates an empty episode.
 *
 * @return The episode: no turns, empty dicts, NULL texts.
 */

struct training_episode *training_episode_new(void)
{
	struct training_episode *self = SP_NEW(struct training_episode);

	self->schema_version = TRAINING_DATA_TRAINING_SCHEMA_VERSION;
	self->provenance = spv_dict();
	self->task = spv_dict();
	self->turns = sp_vec_new();
	self->tool_views = spv_dict();
	self->execution = spv_dict();
	self->outcome = spv_dict();
	self->training_metadata = spv_dict();

	return self;
}

/**
 * @brief Gives an episode as a dict, the form that is stored.
 *
 * @param self  The episode.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *training_episode_to_val(const struct training_episode *self)
{
	sp_val *turns = spv_list();
	size_t i;

	for (i = 0; i < self->turns->len; i++)
		spv_append(turns, training_turn_to_val(static_cast<const struct training_turn*>(self->turns->items[i])));

	return spv_dict_of("schema_version", spv_int(self->schema_version),
			   "episode_id", spv_str(self->episode_id),
			   "task_id", spv_str(self->task_id),
			   "session_id", str_or_none(self->session_id),
			   "timestamp", spv_str(self->timestamp),
			   "provenance", spv_deepcopy(self->provenance),
			   "task", spv_deepcopy(self->task),
			   "turns", turns,
			   "tool_views", spv_deepcopy(self->tool_views),
			   "execution", spv_deepcopy(self->execution),
			   "outcome", spv_deepcopy(self->outcome),
			   "training_metadata", spv_deepcopy(self->training_metadata),
			   NULL);
}

/**
 * @brief Fills the dict fields of an episode from its stored form.
 *
 * @param self  The episode being built.
 * @param raw   The stored dict.
 * @return 0; -1 with a pending TypeError when a field is not a dict.
 */

static int episode_dicts(struct training_episode *self, const sp_val *raw)
{
	sp_val **targets[] = {
		&self->provenance, &self->task, &self->tool_views, &self->execution,
		&self->outcome, &self->training_metadata,
	};
	static const char *const names[] = {
		"provenance", "task", "tool_views", "execution", "outcome", "training_metadata",
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		sp_val *value = as_dict(spv_get(raw, names[i]));

		if (!value)
			return -1;

		*targets[i] = spv_deepcopy(value);
	}

	return 0;
}

/**
 * @brief Builds an episode from its stored dict form.
 *
 * Unknown turn keys are dropped rather than refused: an episode written by a
 * newer harness stays readable as long as its schema version matches.
 *
 * @param raw  The stored dict.
 * @return The episode; NULL with a pending error.
 * @exception TrainingDataError when raw is not a dict, its schema version is
 *            not supported, a required key is absent or a value is malformed.
 * @exception AttributeError when an item of "turns" is not a dict.
 */

struct training_episode *training_episode_from_val(const sp_val *raw)
{
	static const char *const required[] = {
		"episode_id", "task_id", "timestamp", "provenance", "task", "turns",
		"tool_views", "execution", "outcome", "training_metadata",
	};
	struct training_episode *self;
	sp_val *version;
	sp_val *turns;
	sp_val *item;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "training episode must be an object"));

	version = spv_get(raw, "schema_version");

	if (!spv_is_number(version) && !spv_is_bool(version))
		return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "unsupported training schema: %s",
				spv_repr(version)));

	if (!spv_eq(version, spv_int(TRAINING_DATA_TRAINING_SCHEMA_VERSION)))
		return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "unsupported training schema: %s",
				spv_repr(version)));

	for (i = 0; i < SP_ARRAY_LEN(required); i++) {
		if (!spv_has(raw, required[i]))
			return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "malformed training episode"));
	}

	turns = spv_get(raw, "turns");

	if (!spv_is_list(turns))
		return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "training turns must be an array"));

	self = training_episode_new();

	/*
	 * Unknown keys are dropped rather than refused: an episode written by a
	 * newer harness stays readable as long as its schema version matches.
	 */

	SPV_LIST_FOREACH(turns, item) {
		struct training_turn *turn = turn_from_raw(item);

		if (!turn) {
			if (sp_err_is(&TypeError) || sp_err_is(&ValueError) ||
			    sp_err_is(&KeyError))
				return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "malformed training episode: %s",
						sp_err_msg()));

			return NULL;
		}

		sp_vec_push(self->turns, turn);
	}

	self->schema_version = TRAINING_DATA_TRAINING_SCHEMA_VERSION;
	self->episode_id = req_str(spv_get(raw, "episode_id"));
	self->task_id = req_str(spv_get(raw, "task_id"));
	self->session_id = opt_str(spv_get(raw, "session_id"));
	self->timestamp = req_str(spv_get(raw, "timestamp"));

	if (episode_dicts(self, raw) < 0)
		return static_cast<struct training_episode*>(sp_raise(&TrainingDataError, "malformed training episode: %s", sp_err_msg()));

	return self;
}

/**
 * @brief Orders texts longest first, for sp_strv-backed vectors.
 *
 * @param a    First text.
 * @param b    Second text.
 * @param ctx  Unused.
 * @return Negative when a is longer than b.
 */

static int longer_first(const void *a, const void *b, void *ctx)
{
	size_t la = sp_cplen(static_cast<const char*>(a));
	size_t lb = sp_cplen(static_cast<const char*>(b));

	return la > lb ? -1 : (la < lb ? 1 : 0);
}

/**
 * @brief Creates a redaction policy over literal secrets.
 *
 * Values under eight characters are ignored: they match ordinary text far
 * too often. The others are kept longest first, so a secret that contains
 * another is replaced whole.
 *
 * @param sensitive_values  The literals to redact; NULL for none.
 * @return The policy.
 */

struct training_redaction_policy *training_redaction_policy_new(
	const struct sp_strv *sensitive_values)
{
	struct training_redaction_policy *self = SP_NEW(struct training_redaction_policy);
	struct sp_strv *kept = sp_strv_new();
	struct sp_vec *order = sp_vec_new();
	size_t i;

	/*
	 * Longest first, so a secret that contains another is replaced whole
	 * rather than being left half-redacted. Values under eight characters
	 * are ignored: they match ordinary text far too often.
	 */

	for (i = 0; sensitive_values && i < sensitive_values->len; i++) {
		const char *value = sensitive_values->items[i];

		if (value && sp_cplen(value) >= 8 && !sp_strv_contains(kept, value))
			sp_strv_push(kept, value);
	}

	for (i = 0; i < kept->len; i++)
		sp_vec_push(order, (void *)kept->items[i]);

	sp_vec_sort(order, longer_first, NULL);
	self->sensitive_values = sp_strv_new();

	for (i = 0; i < order->len; i++)
		sp_strv_push(self->sensitive_values, static_cast<const char*>(order->items[i]));

	return self;
}

/**
 * @brief Creates a policy from the values of credential-looking variables.
 *
 * @param environment  Dict of name -> value; NULL for the process environment.
 * @return The policy.
 */

struct training_redaction_policy *training_redaction_policy_from_environment(
	const sp_val *environment)
{
	const sp_val *env = environment ? environment : sp_environ();
	struct sp_strv *values = sp_strv_new();
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(env, key, value) {
		if (sp_re_search_p(KEY_PATTERN, SP_RE_I, key) && spv_is_str(value))
			sp_strv_push(values, spv_as_str(value));
	}

	return training_redaction_policy_new(values);
}

/**
 * @brief Adds to the count of one redaction category.
 *
 * @param counts    Category -> sp_val int.
 * @param category  The category.
 * @param n         How much to add.
 */

static void count_add(struct sp_map *counts, const char *category, int64_t n)
{
	sp_val *current = static_cast<sp_val*>(sp_map_get(counts, category));

	sp_map_set(counts, category, spv_int(spv_as_int(current, 0) + n));
}

/**
 * @brief Replaces the known secrets and the secret-shaped patterns of a text.
 *
 * @param self    The policy.
 * @param text    The text.
 * @param counts  Category -> sp_val int, updated.
 * @return The redacted text.
 */

static char *replace_text(const struct training_redaction_policy *self, const char *text,
			  struct sp_map *counts)
{
	char *result = sp_strdup(text);
	size_t i;

	for (i = 0; i < self->sensitive_values->len; i++) {
		const char *secret = self->sensitive_values->items[i];
		size_t count = sp_count(result, secret);

		if (count) {
			result = sp_replace(result, secret, "[REDACTED:environment_secret]");
			count_add(counts, "environment_secret", (int64_t)count);
		}
	}

	for (i = 0; i < SP_ARRAY_LEN(PATTERNS); i++) {
		struct sp_re *re = sp_re_compile(PATTERNS[i].pattern, PATTERNS[i].flags);
		char *replacement = sp_fmt("[REDACTED:%s]", PATTERNS[i].kind);
		size_t count = 0;
		char *next = sp_re_subn(re, replacement, result, 0, &count);

		if (!next) {
			sp_err_clear();
			continue;
		}

		result = next;

		if (count)
			count_add(counts, PATTERNS[i].kind, (int64_t)count);
	}

	return result;
}

/**
 * @brief Redacts one value of a structure, in depth.
 *
 * A field whose name looks like a credential is dropped whole: its value
 * need not look like a secret to be one.
 *
 * @param self    The policy.
 * @param item    The value.
 * @param key     Name of the dict field holding it; NULL inside a list or at the top.
 * @param counts  Category -> sp_val int, updated.
 * @return The redacted copy.
 */

static sp_val *walk(const struct training_redaction_policy *self, const sp_val *item,
		    const char *key, struct sp_map *counts)
{
	if (key && sp_re_search_p(KEY_PATTERN, SP_RE_I, key)) {
		count_add(counts, "sensitive_field", 1);

		return spv_str("[REDACTED:sensitive_field]");
	}

	if (spv_is_str(item))
		return spv_str(replace_text(self, spv_as_str(item), counts));

	if (spv_is_dict(item)) {
		sp_val *out = spv_dict();
		const char *k;
		sp_val *v;

		SPV_DICT_FOREACH(item, k, v) {
			spv_set(out, k, walk(self, v, k, counts));
		}

		return out;
	}

	if (spv_is_list(item)) {
		sp_val *out = spv_list();
		sp_val *part;

		SPV_LIST_FOREACH(item, part) {
			spv_append(out, walk(self, part, NULL, counts));
		}

		return out;
	}

	return (sp_val *)item;
}

/**
 * @brief Walks a structure, redacting text and whole fields.
 *
 * A dict entry whose key looks like a credential is replaced whole; every
 * other string has the known secrets and the secret-shaped patterns replaced
 * by "[REDACTED:<kind>]". Numbers, booleans and None pass through.
 *
 * @param self      The policy.
 * @param value     Any value; it is not modified.
 * @param metadata  Receives {"policy_version", "redaction_count",
 *                  "categories"}; may be NULL.
 * @return The redacted copy; NULL when value is None, never an error.
 */

sp_val *training_redaction_policy_redact(const struct training_redaction_policy *self,
					 const sp_val *value, sp_val **metadata)
{
	struct sp_map *counts = sp_map_new();
	sp_val *redacted = walk(self, value, NULL, counts);
	struct sp_strv *categories;
	int64_t total = 0;
	const char *key;
	sp_val *count;

	SP_MAP_FOREACH(counts, key, count) {
		(void)key;
		total += spv_as_int(count, 0);
	}

	categories = sp_strv_sorted(sp_map_keys(counts));

	if (metadata)
		*metadata = spv_dict_of("policy_version", spv_int(1),
					"redaction_count", spv_int(total),
					"categories", spv_from_strv(categories),
					NULL);

	return redacted;
}

/**
 * @brief Creates the eligibility policy.
 *
 * @return The policy.
 */

struct training_eligibility_policy *training_eligibility_policy_new(void)
{
	struct training_eligibility_policy *self = SP_NEW(struct training_eligibility_policy);

	self->version = TRAINING_ELIGIBILITY_POLICY_VERSION;

	return self;
}

/**
 * @brief Classifies an episode and says every reason it is not a positive example.
 *
 * Nothing here throws data away: an episode that fails a check becomes a
 * failure trajectory, which is kept but not imitated.
 *
 * @param self                 The policy.
 * @param state                Authoritative working state of the task.
 * @param task_status          Terminal status of the task.
 * @param terminal_reason      Why the task ended.
 * @param verification_status  Completion verification status text.
 * @param checkpoint_status    Checkpoint status text; NULL when there is none.
 * @param complete             False for an episode that was never finalized.
 * @param excluded             True when policy excludes the episode outright.
 * @param reasons              Receives the reasons, empty for a positive candidate.
 * @return The eligibility.
 */

enum training_eligibility training_eligibility_policy_classify(
	struct training_eligibility_policy *self, const struct working_state *state,
	const char *task_status, const char *terminal_reason, const char *verification_status,
	const char *checkpoint_status, bool complete, bool excluded, struct sp_strv **reasons)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_vec *unresolved;
	size_t i;

	if (excluded) {
		*reasons = sp_strv_of("policy_excluded", NULL);

		return TRAINING_ELIGIBILITY_EXCLUDED;
	}

	if (!complete) {
		*reasons = sp_strv_of("not_finalized", NULL);

		return TRAINING_ELIGIBILITY_INCOMPLETE;
	}

	if (state->terminal_status == TERMINAL_STATUS_INTERRUPTED ||
	    sp_streq(task_status, "interrupted"))
		sp_strv_push(found, "cancelled");

	if (sp_streq(terminal_reason, "stalled"))
		sp_strv_push(found, "stalled");

	if (sp_streq(task_status, "budget_exhausted") ||
	    sp_streq(terminal_reason, "budget_exhausted"))
		sp_strv_push(found, "budget_exhausted");

	if (!sp_streq(task_status, "completed") ||
	    state->terminal_status != TERMINAL_STATUS_COMPLETED)
		sp_strv_push(found, "task_not_completed");

	/*
	 * A task that changed nothing has nothing to verify or roll back, so
	 * these two requirements only apply once something was actually written.
	 */

	if (state->mutation_generation > 0) {
		if (!sp_streq(verification_status, completion_verification_status_str(
				      COMPLETION_VERIFICATION_STATUS_VERIFIED)))
			sp_strv_push(found, "current_generation_not_verified");

		if (!sp_streq(checkpoint_status, "finalized"))
			sp_strv_push(found, "checkpoint_not_finalized");
	}

	/*
	 * Failures of the harness itself, as opposed to failures of the work:
	 * an unresolved one means the episode does not describe a clean run.
	 */

	unresolved = working_state_unresolved_failures(state);

	for (i = 0; unresolved && i < unresolved->len; i++) {
		const struct failure_record *item = static_cast<const struct failure_record*>(unresolved->items[i]);

		if (sp_streq(item->category, "runtime_error") ||
		    sp_streq(item->category, "model_error") ||
		    sp_streq(item->category, "interrupted") ||
		    sp_streq(item->category, "checkpoint_conflict")) {
			sp_strv_push(found, "unresolved_blocking_runtime_failure");
			break;
		}
	}

	*reasons = sp_strv_unique(found);

	if ((*reasons)->len)
		return TRAINING_ELIGIBILITY_FAILURE_TRAJECTORY;

	return TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE;
}

/**
 * @brief Gives a conversation message in its canonical, provider-neutral form.
 *
 * @param message  The message.
 * @return {"role", "content": [blocks]}.
 */

static sp_val *canonical_message(const struct conversation_message *message)
{
	sp_val *blocks = spv_list();
	size_t i;

	for (i = 0; message->content && i < message->content->len; i++) {
		const struct content_block *block = static_cast<const struct content_block*>(message->content->items[i]);

		if (block->kind == CONTENT_BLOCK_TEXT) {
			const struct text_block *text = static_cast<const struct text_block*>((const void *)block);

			spv_append(blocks, spv_dict_of("type", spv_str("text"),
						       "text", spv_str(text->text), NULL));
		} else if (block->kind == CONTENT_BLOCK_TOOL_USE) {
			const struct tool_use_block *use = static_cast<const struct tool_use_block*>((const void *)block);
			sp_val *arguments = spv_is_dict(use->arguments) ? spv_copy(use->arguments)
								       : spv_dict();

			spv_append(blocks, spv_dict_of("type", spv_str("tool_use"),
						       "id", spv_str(use->id),
						       "name", spv_str(use->name),
						       "arguments", arguments, NULL));
		} else if (block->kind == CONTENT_BLOCK_TOOL_RESULT) {
			const struct tool_result_block *result = static_cast<const struct tool_result_block*>((const void *)block);

			spv_append(blocks, spv_dict_of("type", spv_str("tool_result"),
						       "tool_call_id", spv_str(result->tool_call_id),
						       "content", spv_str(result->content),
						       "is_error", spv_bool(result->is_error),
						       NULL));
		}
	}

	return spv_dict_of("role", spv_str(message->role), "content", blocks, NULL);
}

/**
 * @brief Snapshots the tools offered to a turn and hashes the snapshot.
 *
 * @param tools     struct tool_definition *, as offered.
 * @param snapshot  Receives {"schema_version": 1, "tools": [...]}.
 * @return The SHA-256 of the snapshot's canonical form.
 */

static char *tool_view(const struct sp_vec *tools, sp_val **snapshot)
{
	sp_val *items = spv_list();
	size_t i;

	for (i = 0; tools && i < tools->len; i++) {
		const struct tool_definition *item = static_cast<const struct tool_definition*>(tools->items[i]);
		sp_val *schema = spv_is_dict(item->input_schema) ? spv_copy(item->input_schema)
								 : spv_dict();

		spv_append(items, spv_dict_of("name", spv_str(item->name),
					      "description", spv_str(item->description),
					      "input_schema", schema, NULL));
	}

	*snapshot = spv_dict_of("schema_version", spv_int(1), "tools", items, NULL);

	return sp_sha256_hex(sp_json_dumps_ex(*snapshot, SP_JSON_UNICODE | SP_JSON_SORT_KEYS |
					      SP_JSON_COMPACT, -1));
}

/**
 * @brief Finds the turn that answered: the last primary turn that called no tool.
 *
 * Not simply the last turn: a normative repair comes after it, from a prompt
 * the conversation never held.
 *
 * @param episode  The episode.
 * @return The turn, one of episode->turns; NULL when no turn answered.
 */

struct training_turn *training_data_answer_turn(const struct training_episode *episode)
{
	size_t i;

	for (i = episode->turns->len; i > 0; i--) {
		struct training_turn *turn = static_cast<struct training_turn*>(episode->turns->items[i - 1]);

		if (turn->primary_candidate && turn->tool_calls->len == 0)
			return turn;
	}

	return NULL;
}

/**
 * @brief Collapses every run of whitespace to one space and trims the ends.
 *
 * @param text  The text; NULL reads as "".
 * @return The normalised text.
 */

static char *squash(const char *text)
{
	return sp_join(" ", sp_split(text ? text : "", NULL));
}

/**
 * @brief Tells whether the user-visible answer is this primary turn's own output.
 *
 * A guard may withhold or replace the model's answer, and a tool-less repair
 * may rewrite it from a prompt the conversation never held. Neither is the
 * turn's output, so neither may make it a positive example. The response may
 * carry a verdict header, hence containment rather than equality.
 *
 * @param turn            The turn.
 * @param final_response  The answer the user saw.
 * @return True when the turn's output is in the response.
 */

static bool answered_by(const struct training_turn *turn, const char *final_response)
{
	char *output;

	if (!turn->primary_candidate)
		return false;

	output = squash(turn->assistant_output);

	return output[0] && sp_contains(squash(final_response), output);
}

/**
 * @brief Derives an opaque identifier from a task and its session.
 *
 * @param prefix      Prefix of the identifier.
 * @param task_id     Task identifier.
 * @param session_id  Session identifier; NULL when none.
 * @return "<prefix>_" followed by 32 hex digits.
 */

static char *opaque_id(const char *prefix, const char *task_id, const char *session_id)
{
	size_t tlen = strlen(task_id);
	size_t slen = session_id ? strlen(session_id) : 0;
	char *value = static_cast<char*>(sp_alloc_atomic(tlen + slen + 2));

	memcpy(value, task_id, tlen);
	value[tlen] = '\0';

	if (slen)
		memcpy(value + tlen + 1, session_id, slen);

	return sp_fmt("%s_%s", prefix,
		      sp_slice(sp_sha256_hex_bytes(value, tlen + 1 + slen), 0, 32));
}

/**
 * @brief Reads the HEAD commit of a workspace, so an episode records its code.
 *
 * Best-effort and quick: a workspace need not be a Git checkout, and capture
 * never waits more than a second on one.
 *
 * @param workspace  Directory inside the checkout.
 * @return The 40 to 64 hex digit commit; NULL when there is none. Never an error.
 */

const char *training_data_discover_git_commit(const char *workspace)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *result;
	char *value;

	/*
	 * Best-effort and quick: a workspace need not be a Git checkout, and
	 * capture must never wait on one.
	 */

	opts.capture_output = true;
	opts.text = true;
	opts.timeout = 1;
	result = sp_proc_run(sp_strv_of("git", "-C", workspace, "rev-parse", "HEAD", NULL), &opts);

	if (!result) {
		sp_err_clear();

		return NULL;
	}

	if (result->timed_out)
		return NULL;

	value = sp_strip(result->out ? result->out : "");

	if (result->returncode == 0 && sp_re_fullmatch_p("[0-9a-f]{40,64}", 0, value))
		return value;

	return NULL;
}

/**
 * @brief Redacts a value and counts each category it touched once.
 *
 * @param self   The recorder.
 * @param value  Any value.
 * @return The redacted copy.
 */

static sp_val *clean(struct training_recorder *self, const sp_val *value)
{
	sp_val *metadata = NULL;
	sp_val *cleaned = training_redaction_policy_redact(self->redaction_policy, value,
							   &metadata);
	sp_val *category;

	SPV_LIST_FOREACH(spv_get(metadata, "categories"), category) {
		count_add(self->redaction_counts, spv_as_str(category), 1);
	}

	return cleaned;
}

/**
 * @brief Redacts a text and counts each category it touched once.
 *
 * @param self  The recorder.
 * @param text  The text; NULL reads as "".
 * @return The redacted text.
 */

static const char *clean_str(struct training_recorder *self, const char *text)
{
	return spv_as_str(clean(self, spv_str(text ? text : "")));
}

/**
 * @brief Gives the draft the recorder saves after every change.
 *
 * @param self  The recorder.
 * @return The draft dict, marked incomplete.
 */

static sp_val *draft_payload(struct training_recorder *self)
{
	sp_val *turns = spv_list();
	size_t i;

	for (i = 0; i < self->turns->len; i++)
		spv_append(turns, training_turn_to_val(static_cast<const struct training_turn*>(self->turns->items[i])));

	return spv_dict_of("schema_version", spv_int(TRAINING_DATA_TRAINING_SCHEMA_VERSION),
			   "episode_id", spv_str(self->episode_id),
			   "task_id", spv_str(self->task_id),
			   "session_id", str_or_none(self->session_id),
			   "status", spv_str("incomplete"),
			   "turns", turns,
			   "tool_views", self->tool_views,
			   NULL);
}

/**
 * @brief Saves the recorder's draft.
 *
 * @param self  The recorder.
 * @return 0; -1 with a pending error.
 */

static int save_draft(struct training_recorder *self)
{
	return training_store_save_draft(self->store, self->episode_id,
					 draft_payload(self)) ? 0 : -1;
}

/**
 * @brief Reloads the turns of a draft left by an interrupted run.
 *
 * @param self   The recorder.
 * @param draft  The stored draft.
 * @return 0; -1 with a pending error.
 * @exception TrainingDataError when a turn of the draft is malformed.
 * @exception AttributeError when a turn of the draft is not a dict.
 */

static int load_draft_turns(struct training_recorder *self, const sp_val *draft)
{
	sp_val *raw_turns = spv_get(draft, "turns");
	sp_val *views;
	sp_val *value;
	size_t i;

	self->turns = sp_vec_new();

	if (raw_turns && !spv_is_list(raw_turns)) {
		sp_raise(&TrainingDataError, "malformed training draft: '%s' object is not iterable",
			 type_name(raw_turns));

		return -1;
	}

	SPV_LIST_FOREACH(raw_turns, value) {
		struct training_turn *turn = turn_from_raw(value);

		if (!turn) {
			if (sp_err_is(&TypeError) || sp_err_is(&ValueError) ||
			    sp_err_is(&KeyError))
				sp_raise(&TrainingDataError, "malformed training draft: %s",
					 sp_err_msg());

			return -1;
		}

		sp_vec_push(self->turns, turn);
	}

	views = spv_has(draft, "tool_views") ? as_dict(spv_get(draft, "tool_views")) : spv_dict();

	if (!views) {
		sp_raise(&TrainingDataError, "malformed training draft: %s", sp_err_msg());

		return -1;
	}

	self->tool_views = views;

	for (i = 0; i < self->turns->len; i++) {
		struct training_turn *turn = static_cast<struct training_turn*>(self->turns->items[i]);

		if (sp_strv_contains(turn->labels, "failed_tool_action"))
			sp_strv_push(self->failed_turn_ids, turn->turn_id);
	}

	return 0;
}

/**
 * @brief Starts recording a task, resuming its draft when one exists.
 *
 * A draft from an interrupted run is reloaded so a resumed task keeps its
 * earlier turns; the draft is then saved again.
 *
 * @param store       Store the draft and the episode go to.
 * @param task_id     Task identifier.
 * @param session_id  Session identifier; NULL when none.
 * @param objective   What the user asked for.
 * @param workspace   Workspace directory.
 * @param opts        Optional arguments; NULL for the defaults.
 * @return The recorder; NULL with a pending error.
 * @exception TrainingDataError when the stored draft is malformed.
 * @exception TrainingStoreError when the draft cannot be read or written.
 */

struct training_recorder *training_recorder_new(struct training_store *store,
						const char *task_id, const char *session_id,
						const char *objective, const char *workspace,
						const struct training_recorder_opts *opts)
{
	struct training_recorder_opts defaults = { 0 };
	struct training_recorder *self = SP_NEW(struct training_recorder);
	sp_val *draft;

	if (!opts)
		opts = &defaults;

	self->store = store;
	self->task_id = task_id;
	self->session_id = session_id;
	self->episode_id = opaque_id("episode", task_id, session_id);
	self->objective = objective;
	self->workspace = sp_path_realpath(workspace);

	if (!self->workspace)
		return NULL;

	self->project = opts->project;
	self->data_origin = opts->data_origin ? opts->data_origin : "NORMAL_USAGE";
	self->provider = opts->provider;
	self->model = opts->model;
	self->generation_config = spv_is_dict(opts->generation_config)
					  ? spv_copy(opts->generation_config) : spv_dict();
	self->harness_commit = opts->harness_commit;
	self->conversation = opts->conversation;
	self->redaction_policy = opts->redaction_policy
					 ? opts->redaction_policy
					 : training_redaction_policy_from_environment(NULL);
	self->standard_binding = spv_truthy(opts->standard_binding)
					 ? spv_copy(opts->standard_binding) : NULL;
	self->turns = sp_vec_new();
	self->tool_views = spv_dict();
	self->auxiliary_calls = spv_list();
	self->redaction_counts = sp_map_new();
	self->open_turn = NULL;
	self->failed_turn_ids = sp_strv_new();
	self->final_episode = NULL;

	/*
	 * A draft from an interrupted run is reloaded so a resumed task keeps
	 * its earlier turns instead of recording a truncated episode.
	 */

	draft = training_store_load_draft(store, self->episode_id);

	if (!draft && sp_err())
		return NULL;

	if (draft && load_draft_turns(self, draft) < 0)
		return NULL;

	if (save_draft(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief Opens a turn with what the model is about to be shown.
 *
 * @param self                   The recorder.
 * @param system                 System prompt.
 * @param conversation           struct conversation_message *, as sent.
 * @param tools                  struct tool_definition *, as offered.
 * @param role                   Agent role.
 * @param purpose                Purpose of the call.
 * @param mutation_generation    Mutation generation before the call.
 * @param memory_provenance_ids  Durable memory items in the context; NULL for none.
 * @param external_context       True when the context holds external web content.
 * @param tools_enabled          False when the call was made without tools.
 * @return 0; -1 with a pending error.
 */

int training_recorder_begin_model_turn(struct training_recorder *self, const char *system,
				       const struct sp_vec *conversation,
				       const struct sp_vec *tools, const char *role,
				       const char *purpose, int64_t mutation_generation,
				       const struct sp_strv *memory_provenance_ids,
				       bool external_context, bool tools_enabled)
{
	struct training_turn *turn;
	struct sp_set *provenance = sp_set_new();
	sp_val *view = NULL;
	sp_val *cleaned_view;
	sp_val *messages = spv_list();
	sp_val *cleaned_messages;
	char *view_hash;
	size_t i;

	/*
	 * Tool schemas are stored once per distinct set and referenced by hash:
	 * they are large and rarely change between turns.
	 */

	view_hash = tool_view(tools, &view);
	cleaned_view = clean(self, view);

	if (!spv_has(self->tool_views, view_hash))
		spv_set(self->tool_views, view_hash, cleaned_view);

	/*
	 * Where this turn's content came from, which decides what the episode
	 * may later be used for.
	 */

	sp_set_add(provenance, training_provenance_str(TRAINING_PROVENANCE_GENERATED));

	for (i = 0; conversation && i < conversation->len; i++) {
		const struct conversation_message *item = static_cast<const struct conversation_message*>(conversation->items[i]);

		if (sp_streq(item->role, "user")) {
			sp_set_add(provenance,
				   training_provenance_str(TRAINING_PROVENANCE_LOCAL_USER));
			break;
		}
	}

	if (external_context)
		sp_set_add(provenance, training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB));

	if (memory_provenance_ids && memory_provenance_ids->len)
		sp_set_add(provenance,
			   training_provenance_str(TRAINING_PROVENANCE_DURABLE_MEMORY));

	turn = training_turn_new();
	turn->turn_id = sp_fmt("turn_%06zu", self->turns->len);
	turn->episode_id = self->episode_id;
	turn->task_id = self->task_id;
	turn->session_id = self->session_id;
	turn->turn_index = (int64_t)self->turns->len;
	turn->role = role;
	turn->purpose = purpose;
	turn->primary_candidate = sp_streq(role, "main") && sp_streq(purpose, "primary_agent");
	turn->system = clean_str(self, system);

	for (i = 0; conversation && i < conversation->len; i++)
		spv_append(messages, canonical_message(static_cast<const struct conversation_message*>(conversation->items[i])));

	cleaned_messages = clean(self, messages);
	turn->messages = cleaned_messages;
	turn->tool_view_hash = view_hash;

	for (i = 0; tools && i < tools->len; i++)
		sp_strv_push(turn->tool_names,
			     ((const struct tool_definition *)tools->items[i])->name);

	turn->tools_enabled = tools_enabled;
	turn->mutation_generation_before = mutation_generation;
	turn->mutation_generation_after = mutation_generation;
	turn->provenance = sp_set_sorted(provenance);
	turn->memory_provenance_ids = memory_provenance_ids ? sp_strv_copy(memory_provenance_ids)
							    : sp_strv_new();
	sp_vec_push(self->turns, turn);
	self->open_turn = turn;

	return 0;
}

/**
 * @brief Closes the open turn with the model's answer and saves the draft.
 *
 * Does nothing when no turn is open.
 *
 * @param self                 The recorder.
 * @param turn                 What the model returned.
 * @param model_action_id      Action identifier of the model call.
 * @param mutation_generation  Mutation generation after the call.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_complete_model_turn(struct training_recorder *self,
					  const struct model_turn *turn,
					  const char *model_action_id,
					  int64_t mutation_generation)
{
	struct training_turn *target = self->open_turn;
	size_t i;

	if (!target)
		return 0;

	target->assistant_output = clean_str(self, turn->text);
	target->stop_reason = stop_reason_str(turn->stop_reason);
	target->tool_calls = sp_vec_new();

	for (i = 0; turn->tool_calls && i < turn->tool_calls->len; i++) {
		const struct model_tool_call *item = static_cast<const struct model_tool_call*>(turn->tool_calls->items[i]);
		struct training_tool_call *call = training_tool_call_new();

		call->tool_call_id = item->id;
		call->name = item->name;
		call->arguments = clean(self, spv_is_dict(item->arguments)
					? spv_copy(item->arguments) : spv_dict());
		sp_vec_push(target->tool_calls, call);
	}

	target->model_action_id = model_action_id;
	target->mutation_generation_after = mutation_generation;
	target->usage = spv_truthy(turn->usage) ? spv_copy(turn->usage) : NULL;
	self->open_turn = NULL;

	return save_draft(self);
}

/**
 * @brief Closes the open turn as a failed model call and saves the draft.
 *
 * Does nothing when no turn is open.
 *
 * @param self                 The recorder.
 * @param error                Message of the failure; its first 240 characters are kept.
 * @param model_action_id      Action identifier of the model call.
 * @param mutation_generation  Mutation generation after the call.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_fail_model_turn(struct training_recorder *self, const char *error,
				      const char *model_action_id, int64_t mutation_generation)
{
	struct training_turn *open = self->open_turn;

	if (!open)
		return 0;

	open->error = clean_str(self, sp_cpslice(error ? error : "None", 0, 240));
	open->model_action_id = model_action_id;
	open->mutation_generation_after = mutation_generation;
	open->labels = sp_strv_of("failed_model_call", NULL);
	sp_strv_push(self->failed_turn_ids, open->turn_id);
	self->open_turn = NULL;

	return save_draft(self);
}

/**
 * @brief Finds the latest turn that made a given tool call.
 *
 * Searched from the end: the call being answered is almost always the most
 * recent, and tool call ids are unique across the episode anyway.
 *
 * @param self          The recorder.
 * @param tool_call_id  The call.
 * @return The turn; NULL when no recorded turn made it.
 */

static struct training_turn *turn_of_call(struct training_recorder *self,
					  const char *tool_call_id)
{
	size_t i;
	size_t j;

	for (i = self->turns->len; i > 0; i--) {
		struct training_turn *turn = static_cast<struct training_turn*>(self->turns->items[i - 1]);

		for (j = 0; j < turn->tool_calls->len; j++) {
			const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[j]);

			if (sp_streq(call->tool_call_id, tool_call_id))
				return turn;
		}
	}

	return NULL;
}

/**
 * @brief Adds a label to a list unless it is already there.
 *
 * @param labels  The labels.
 * @param label   The label.
 */

static void add_label(struct sp_strv *labels, const char *label)
{
	if (!sp_strv_contains(labels, label))
		sp_strv_push(labels, label);
}

/**
 * @brief Attaches an observed tool result to the turn that asked for it.
 *
 * Does nothing when no recorded turn made that call.
 *
 * @param self                        The recorder.
 * @param envelope                    The tool result.
 * @param mutation_generation_before  Mutation generation before the tool ran.
 * @param mutation_generation_after   Mutation generation after it ran.
 * @param verification_generation     Int generation the result verified; NULL when
 *                                    it verified nothing.
 * @return 0; -1 with a pending error.
 * @exception TrainingStoreError when the draft cannot be written.
 */

int training_recorder_record_tool_result(struct training_recorder *self,
					 const struct tool_result_envelope *envelope,
					 int64_t mutation_generation_before,
					 int64_t mutation_generation_after,
					 const sp_val *verification_generation)
{
	struct training_turn *target = turn_of_call(self, envelope->tool_call_id);
	const char *model_content = envelope->model_content ? envelope->model_content : "";
	struct sp_vec *updated;
	struct sp_strv *labels;
	bool failed;
	size_t i;

	if (!target)
		return 0;

	failed = !envelope->success;
	updated = sp_vec_new();

	for (i = 0; i < target->tool_calls->len; i++) {
		struct training_tool_call *call = static_cast<struct training_tool_call*>(target->tool_calls->items[i]);

		if (sp_streq(call->tool_call_id, envelope->tool_call_id)) {
			struct training_tool_call *next = training_tool_call_new();

			next->tool_call_id = call->tool_call_id;
			next->name = call->name;
			next->arguments = call->arguments;
			next->action_id = envelope->action_id;
			next->status = tool_result_status_str(envelope->status);
			next->model_content = clean_str(self, model_content);
			next->result_reference = envelope->result_reference;
			sp_vec_push(updated, next);
		} else {
			sp_vec_push(updated, call);
		}
	}

	target->tool_calls = updated;
	labels = sp_strv_copy(target->labels);
	add_label(labels, failed ? "failed_tool_action" : "successful_tool_action");

	if (envelope->status == TOOL_RESULT_STATUS_CACHED)
		add_label(labels, "repeated_action");

	if (envelope->mutation)
		add_label(labels, "grounded_mutation");

	if (!failed && envelope->read_paths && envelope->read_paths->len)
		add_label(labels, "useful_read");

	if (!failed && sp_streq(envelope->tool_name, "search_corpus") &&
	    sp_strip(model_content)[0])
		add_label(labels, "useful_search");

	if (verification_generation)
		add_label(labels, "verification_action");

	if (sp_streq(envelope->tool_name, "search_internet") ||
	    sp_streq(envelope->tool_name, "web")) {
		struct sp_set *provenance = sp_set_from_strv(target->provenance);

		sp_set_add(provenance, training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB));
		sp_set_add(provenance, training_provenance_str(TRAINING_PROVENANCE_TOOL_OUTPUT));
		target->provenance = sp_set_sorted(provenance);
	}

	/*
	 * A success following recorded failures is what a recovery looks like,
	 * and the turns it recovered from are named so the pair can be learned.
	 */

	if (!failed && self->failed_turn_ids->len) {
		sp_strv_push(labels, "recovery_after_failure");
		target->recovers_turn_ids = sp_strv_copy(self->failed_turn_ids);
		sp_strv_clear(self->failed_turn_ids);
	}

	if (failed && !sp_strv_contains(self->failed_turn_ids, target->turn_id))
		sp_strv_push(self->failed_turn_ids, target->turn_id);

	target->labels = sp_strv_unique(labels);

	if (mutation_generation_before < target->mutation_generation_before)
		target->mutation_generation_before = mutation_generation_before;

	target->mutation_generation_after = mutation_generation_after;
	target->verification_generation = spv_copy(verification_generation);

	/*
	 * This mutation invalidates every verification recorded before it, so
	 * those turns are marked rather than left looking like passing evidence.
	 */

	if (envelope->mutation) {
		for (i = 0; i < self->turns->len; i++) {
			struct training_turn *prior = static_cast<struct training_turn*>(self->turns->items[i]);

			if (prior->verification_generation &&
			    spv_cmp(prior->verification_generation,
				    spv_int(mutation_generation_after)) < 0) {
				struct sp_strv *marked = sp_strv_copy(prior->labels);

				sp_strv_push(marked, "stale_verification");
				prior->labels = sp_strv_unique(marked);
			}
		}
	}

	return save_draft(self);
}

/**
 * @brief Gives a plan step as a dict, field by field.
 *
 * @param item  The step.
 * @return The dict.
 */

static sp_val *plan_step_val(const struct plan_step *item)
{
	return spv_dict_of("step_id", spv_str(item->step_id),
			   "description", spv_str(item->description),
			   "status", spv_str(plan_step_status_str(item->status)),
			   "evidence_action_ids", spv_from_strv(item->evidence_action_ids),
			   "dependencies", spv_from_strv(item->dependencies),
			   "completion_criteria", spv_from_strv(item->completion_criteria),
			   "requires_evidence", spv_bool(item->requires_evidence),
			   NULL);
}

/**
 * @brief Gives an action record as a dict, field by field.
 *
 * @param item  The record.
 * @return The dict.
 */

static sp_val *action_val(const struct action_record *item)
{
	return spv_dict_of("action_id", spv_str(item->action_id),
			   "kind", spv_str(action_kind_str(item->kind)),
			   "name", spv_str(item->name),
			   "status", spv_str(action_status_str(item->status)),
			   "summary", str_or_none(item->summary),
			   "round_number", spv_copy(item->round_number),
			   "output_chars", spv_copy(item->output_chars),
			   "exit_code", spv_copy(item->exit_code),
			   "event_id", spv_str(item->event_id),
			   "timestamp", spv_str(item->timestamp),
			   NULL);
}

/**
 * @brief Gives a failure record as a dict, field by field.
 *
 * @param item  The record.
 * @return The dict.
 */

static sp_val *failure_val(const struct failure_record *item)
{
	return spv_dict_of("failure_id", spv_str(item->failure_id),
			   "action_id", str_or_none(item->action_id),
			   "category", spv_str(item->category),
			   "summary", spv_str(item->summary),
			   "resolved", spv_bool(item->resolved),
			   "event_id", spv_str(item->event_id),
			   "timestamp", spv_str(item->timestamp),
			   "resolved_by_event_id", str_or_none(item->resolved_by_event_id),
			   NULL);
}

/**
 * @brief Gives a verification record as a dict, field by field.
 *
 * @param item  The record.
 * @return The dict.
 */

static sp_val *verification_val(const struct verification_record *item)
{
	return spv_dict_of("verification_id", spv_str(item->verification_id),
			   "kind", spv_str(item->kind),
			   "executed", spv_bool(item->executed),
			   "outcome", spv_str(verification_outcome_str(item->outcome)),
			   "action_id", str_or_none(item->action_id),
			   "summary", str_or_none(item->summary),
			   "event_id", spv_str(item->event_id),
			   "timestamp", spv_str(item->timestamp),
			   "category", spv_str(item->category),
			   "coverage", spv_str(item->coverage),
			   "mutation_generation", spv_int(item->mutation_generation),
			   "result_reference", str_or_none(item->result_reference),
			   "command", str_or_none(item->command),
			   "project_bench", spv_bool(item->project_bench),
			   NULL);
}

/**
 * @brief Snapshots the working state as evidence for the episode.
 *
 * The working state stays authoritative; this is a copy for the record, not
 * a second source.
 *
 * @param self   The recorder.
 * @param state  The working state.
 * @return The "execution" dict of the episode.
 */

static sp_val *state_projection(struct training_recorder *self,
				const struct working_state *state)
{
	sp_val *actions = spv_list();
	sp_val *failures = spv_list();
	sp_val *verifications = spv_list();
	sp_val *steps = spv_list();
	struct sp_set *references = sp_set_new();
	const char *key;
	void *value;
	size_t i;
	size_t j;

	for (i = 0; state->actions && i < state->actions->len; i++)
		spv_append(actions, action_val(static_cast<const struct action_record*>(state->actions->items[i])));

	SP_MAP_FOREACH(state->failures, key, value) {
		(void)key;
		spv_append(failures, failure_val(static_cast<const struct failure_record*>(value)));
	}

	for (i = 0; state->verifications && i < state->verifications->len; i++)
		spv_append(verifications, verification_val(static_cast<const struct verification_record*>(state->verifications->items[i])));

	SP_MAP_FOREACH(state->plan_steps, key, value) {
		(void)key;
		spv_append(steps, plan_step_val(static_cast<const struct plan_step*>(value)));
	}

	for (i = 0; i < self->turns->len; i++) {
		const struct training_turn *turn = static_cast<const struct training_turn*>(self->turns->items[i]);

		for (j = 0; j < turn->tool_calls->len; j++) {
			const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[j]);

			if (call->result_reference && call->result_reference[0])
				sp_set_add(references, call->result_reference);
		}
	}

	return spv_dict_of("files_read", spv_from_strv(sp_set_sorted(state->files_read)),
			   "files_modified", spv_from_strv(sp_set_sorted(state->modified_files)),
			   "files_created", spv_from_strv(sp_set_sorted(state->created_files)),
			   "files_deleted", spv_from_strv(sp_set_sorted(state->deleted_files)),
			   "mutation_generation", spv_int(state->mutation_generation),
			   "actions", actions,
			   "failures", failures,
			   "verifications", verifications,
			   "retries", spv_int(state->retry_count),
			   "repeated_actions", spv_int(state->repeated_action_count),
			   "plan_steps", steps,
			   "result_references", spv_from_strv(sp_set_sorted(references)),
			   "auxiliary_calls", self->auxiliary_calls,
			   NULL);
}

/**
 * @brief Closes the episode: classifies it, projects the state and stores it once.
 *
 * Finalizing twice returns the first episode instead of writing a second one.
 *
 * @param self                 The recorder.
 * @param state                Authoritative working state of the task.
 * @param task_status          Terminal status of the task.
 * @param terminal_reason      Why the task ended.
 * @param verification_status  Completion verification status text.
 * @param checkpoint_status    Checkpoint status text; NULL when there is none.
 * @param final_response       The answer the user saw.
 * @param review_status        Review status text; NULL when not reviewed.
 * @param budget               Dict of the budget status; NULL for an empty one.
 * @param standard_source_ids  Standard sources the task used; NULL for none.
 * @return The stored episode; NULL with a pending error.
 * @exception TrainingDataError when the projected episode is malformed.
 * @exception TrainingStoreError when the episode cannot be stored.
 */

struct training_episode *training_recorder_finalize(struct training_recorder *self,
						    const struct working_state *state,
						    const char *task_status,
						    const char *terminal_reason,
						    const char *verification_status,
						    const char *checkpoint_status,
						    const char *final_response,
						    const char *review_status, const sp_val *budget,
						    const struct sp_strv *standard_source_ids)
{
	struct training_eligibility_policy *policy;
	enum training_eligibility eligibility;
	struct sp_strv *reasons = NULL;
	struct sp_set *labels = sp_set_new();
	struct sp_set *sources = sp_set_new();
	struct sp_strv *default_turns = sp_strv_new();
	struct sp_vec *unresolved;
	sp_val *unresolved_val = spv_list();
	sp_val *provenance;
	sp_val *task;
	sp_val *turns = spv_list();
	sp_val *outcome;
	sp_val *metadata;
	sp_val *raw;
	sp_val *cleaned;
	struct training_episode *episode;
	const char *key;
	void *count;
	int64_t fields_redacted = 0;
	bool external = false;
	size_t i;
	size_t j;

	/*
	 * Finalizing twice would write a second episode for one task, so the
	 * first result is remembered and returned.
	 */

	if (self->final_episode)
		return self->final_episode;

	policy = training_eligibility_policy_new();
	eligibility = training_eligibility_policy_classify(policy, state, task_status,
							   terminal_reason, verification_status,
							   checkpoint_status, true, false, &reasons);

	if (eligibility == TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE && self->turns->len) {
		struct training_turn *last = static_cast<struct training_turn*>(self->turns->items[self->turns->len - 1]);

		if (answered_by(last, final_response)) {
			struct sp_strv *marked = sp_strv_copy(last->labels);

			sp_strv_push(marked, "final_success");
			last->labels = sp_strv_unique(marked);
		}
	}

	for (i = 0; standard_source_ids && i < standard_source_ids->len; i++)
		sp_set_add(sources, standard_source_ids->items[i]);

	provenance = spv_dict_of(
		"harness_git_commit", str_or_none(self->harness_commit),
		"project", str_or_none(self->project),
		"data_origin", str_or_none(self->data_origin),
		"conversation", str_or_none(self->conversation),

		/*
		 * The workspace is identified by hash rather than by path: the
		 * episode says which workspace it came from without recording
		 * where it lives.
		 */

		"workspace_fingerprint", spv_str(sp_sha256_hex(self->workspace)),
		"model_backend", str_or_none(self->provider),
		"model", str_or_none(self->model),
		"generation_configuration", self->generation_config,
		"system_prompt_hash", spv_str(sp_sha256_hex(
			self->turns->len ? ((struct training_turn *)self->turns->items[0])->system
					 : "")),
		"policy_versions", spv_dict_of("eligibility", spv_int(1),
					       "redaction", spv_int(1), NULL),
		"standard_binding", self->standard_binding,
		"standard_source_ids_used", spv_from_strv(sp_set_sorted(sources)),
		NULL);
	task = spv_dict_of("objective", spv_str(self->objective),
			   "explicit_constraints", spv_from_strv(state->user_constraints),
			   "acceptance_criteria", spv_from_strv(state->acceptance_criteria),
			   NULL);

	for (i = 0; i < self->turns->len; i++) {
		const struct training_turn *turn = static_cast<const struct training_turn*>(self->turns->items[i]);

		spv_append(turns, training_turn_to_val(turn));

		for (j = 0; j < turn->labels->len; j++)
			sp_set_add(labels, turn->labels->items[j]);

		if (sp_strv_contains(turn->provenance,
				     training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB)))
			external = true;

		if (turn->primary_candidate && !sp_strv_contains(turn->labels, "failed_tool_action") &&
		    !(turn->error && turn->error[0]))
			sp_strv_push(default_turns, turn->turn_id);
	}

	unresolved = working_state_unresolved_failures(state);

	for (i = 0; unresolved && i < unresolved->len; i++)
		spv_append(unresolved_val, failure_val(static_cast<const struct failure_record*>(unresolved->items[i])));

	outcome = spv_dict_of(
		"terminal_task_status", spv_str(task_status),
		"working_state_terminal_status", spv_str(terminal_status_str(state->terminal_status)),
		"verification_status", spv_str(verification_status),
		"checkpoint_status", str_or_none(checkpoint_status),
		"unresolved_failures", unresolved_val,
		"review_status", str_or_none(review_status),
		"cancelled", spv_bool(state->terminal_status == TERMINAL_STATUS_INTERRUPTED),
		"budget_status", spv_is_dict(budget) ? spv_copy(budget) : spv_dict(),
		"terminal_reason", spv_str(terminal_reason),
		"final_response", spv_str(final_response),
		NULL);

	SP_MAP_FOREACH(self->redaction_counts, key, count) {
		(void)key;
		fields_redacted += spv_as_int(static_cast<const sp_val*>(count), 0);
	}

	metadata = spv_dict_of(
		"eligibility", spv_str(training_eligibility_str(eligibility)),
		"quality_labels", spv_from_strv(sp_set_sorted(labels)),
		"exclusion_reasons", spv_from_strv(reasons),
		"redaction", spv_dict_of("policy_version", spv_int(1),
					 "categories", spv_from_strv(sp_strv_sorted(
						 sp_map_keys(self->redaction_counts))),
					 "fields_redacted", spv_int(fields_redacted), NULL),
		"contains_external_web", spv_bool(external),
		"contains_licensed_standard", spv_bool(
			self->standard_binding &&
			sp_streq(spv_as_str(spv_get(self->standard_binding, "data_origin")),
				 "LICENSED_STANDARD")),
		"standard_export_prohibited", spv_bool(self->standard_binding != NULL),
		"requires_governance_review", spv_bool(self->standard_binding != NULL),
		"default_sft_turns", spv_from_strv(default_turns),
		NULL);
	raw = spv_dict_of("schema_version", spv_int(TRAINING_DATA_TRAINING_SCHEMA_VERSION),
			  "episode_id", spv_str(self->episode_id),
			  "task_id", spv_str(self->task_id),
			  "session_id", str_or_none(self->session_id),
			  "timestamp", spv_str(sp_datetime_now_iso(true, NULL)),
			  "provenance", provenance,
			  "task", task,
			  "turns", turns,
			  "tool_views", self->tool_views,
			  "execution", state_projection(self, state),
			  "outcome", outcome,
			  "training_metadata", metadata,
			  NULL);

	/*
	 * Redacted as a whole once more before it is stored: the individual
	 * fields were cleaned as they arrived, this catches what they compose into.
	 */

	cleaned = clean(self, raw);
	episode = training_episode_from_val(cleaned);

	if (!episode)
		return NULL;

	if (!training_store_save_episode(self->store, episode))
		return NULL;

	if (training_store_discard_draft(self->store, self->episode_id) < 0)
		return NULL;

	self->final_episode = episode;

	return episode;
}
