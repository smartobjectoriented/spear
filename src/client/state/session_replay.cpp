/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Record what the model said once, and hand it back for free ever after.
 *
 * The model's side of a session is recorded once and replayed afterwards;
 * the harness runs for real and only the provider is a recording. Replay is
 * a fast filter in front of the slow live test, never a replacement for it.
 */

#include <client/state/session_replay.h>

#include <errno.h>
#include <stdlib.h>

#include <client/agent/host.h>
#include <client/agent/integration/agent_core_turn.h>
#include <client/cli/model_io.h>
#include <client/models/model_backend.h>
#include <client/models/thinking.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>

SP_EXC_DEFINE(ReplayConditionsError, ValueError);

static const char *const condition_fields[] = {
	SESSION_REPLAY_CONTEXT_WINDOW_FIELD, SESSION_REPLAY_RESPONSE_CAP_FIELD,
	SESSION_REPLAY_THINKING_PROFILE_FIELD, SESSION_REPLAY_THINKING_BUDGET_FIELD,
};

/**
 * @brief The operator's verification key for this process.
 *
 * Read from SPEAR_REPLAY_RESULT_KEY; an empty or blank key counts as no key.
 *
 * @return The key, stripped, or NULL.
 */

static const char *load_result_key(void)
{
	char *key = sp_strip(sp_env_get(SESSION_REPLAY_RESULT_KEY_ENV, ""));

	return sp_empty(key) ? NULL : key;
}

/**
 * @brief One bounded fingerprint of a result.
 *
 * The fingerprint is a keyed digest (HMAC-SHA-256), so it cannot confirm a
 * guess about the content offline; without a key there is no reference at
 * all.
 *
 * @param text  The result text; NULL reads as "".
 * @param key   The operator's verification key; NULL or "" for none.
 * @return The fingerprint, or NULL without a key.
 */

char *session_replay_result_content(const char *text, const char *key)
{
	const char *raw = sp_or(text, "");

	if (sp_empty(key))
		return NULL;

	return sp_slice(sp_hmac_hex(SP_HASH_SHA256, key, strlen(key), raw, strlen(raw)), 0,
			SESSION_REPLAY_CONTENT_CHARS);
}

/**
 * @brief Appends one JSON line to a file.
 *
 * @param path  The file.
 * @param line  The value to write, non-ASCII characters kept as they are.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int append_jsonl(const char *path, const sp_val *line)
{
	char *text = sp_json_dumps_ex(line, SP_JSON_UNICODE, -1);

	if (!text)
		return -1;

	return sp_fs_append_text(path, sp_cat(text, "\n", NULL));
}

/**
 * @brief Appends one tool result as an expectation a replay can check against.
 *
 * No result text and no argument ever enters the line: what is kept is the
 * call id, the tool name, the structured verdict (ok, refused, exit code)
 * and, with a key, the content fingerprint.
 *
 * @param path  The recording.
 * @param item  What the call produced.
 * @param key   The operator's verification key; NULL for none.
 * @param lock  Held while the line is written; NULL to write without one.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the recording cannot be written.
 */

int session_replay_record_tool_result_line(const char *path, const struct tool_record *item,
					   const char *key, pthread_mutex_t *lock)
{
	sp_val *line = spv_dict_of("kind", spv_str("tool_result"),
				   "call_id", spv_str(sp_or(item->call_id, "")),
				   "name", spv_str(sp_or(item->name, "")),
				   "ok", spv_bool(item->ok),
				   "refused", spv_bool(item->refused),
				   "exit_code", spv_copy(item->exit_code), NULL);
	char *reference = session_replay_result_content(sp_or(item->result, ""), key);
	int rc;

	if (reference)
		spv_set_str(line, SESSION_REPLAY_CONTENT_FIELD, reference);

	if (!lock)
		return append_jsonl(path, line);

	pthread_mutex_lock(lock);
	rc = append_jsonl(path, line);
	pthread_mutex_unlock(lock);

	return rc;
}

/**
 * @brief Creates a comparison against a recording's expectations.
 *
 * @param expected_results  A list of expectation dicts, copied; NULL for none.
 * @param key               The verification key, or NULL.
 * @return The comparison.
 */

struct result_comparison *result_comparison_new(const sp_val *expected_results,
						const char *key)
{
	struct result_comparison *self = SP_NEW(struct result_comparison);
	const sp_val *row;

	self->expected = spv_list();

	if (spv_is_list(expected_results)) {
		SPV_LIST_FOREACH(expected_results, row)
			spv_append(self->expected, spv_copy(row));
	}

	self->key = key;
	self->divergences = spv_list();
	self->notices = spv_list();
	self->checked = 0;
	self->content_compared = 0;

	return self;
}

/**
 * @brief Tells whether the content pass could run: a key, and a fingerprint.
 *
 * @param self  The comparison.
 * @return true when there is a key and at least one expectation has a fingerprint.
 */

bool result_comparison_content_checkable(const struct result_comparison *self)
{
	const sp_val *row;

	if (!self->key)
		return false;

	SPV_LIST_FOREACH(self->expected, row) {
		if (spv_truthy(spv_get(row, SESSION_REPLAY_CONTENT_FIELD)))
			return true;
	}

	return false;
}

/**
 * @brief The structured verdict a call arrived with.
 *
 * @param item  What the call produced.
 * @return {"ok", "refused", "exit_code"}.
 */

static sp_val *observed_verdict(const struct tool_record *item)
{
	return spv_dict_of("ok", spv_bool(item->ok), "refused", spv_bool(item->refused),
			   "exit_code", spv_copy(item->exit_code), NULL);
}

/**
 * @brief A truthy dict field as text, else "".
 *
 * @param row  The dict, or NULL.
 * @param key  The field.
 * @return The text.
 */

static const char *field_text(const sp_val *row, const char *key)
{
	const sp_val *value = spv_get(row, key);

	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief What a reader is told about one call.
 *
 * Where it was, which it was, and what kind of fact diverged: never a
 * result, never an argument, never a fingerprint.
 *
 * @param category  The kind of finding.
 * @param position  The call's position in the series.
 * @param expected  The expectation at that position, or NULL.
 * @param item      What the call produced.
 * @param detail    The explanation; cut to the report's bound.
 * @return The evidence dict.
 */

static sp_val *evidence_of(const char *category, int64_t position, const sp_val *expected,
			   const struct tool_record *item, const char *detail)
{
	sp_val *observed = observed_verdict(item);
	sp_val *evidence;

	evidence = spv_dict_of(
		"category", spv_str(category), "position", spv_int(position),
		"call_id", spv_str(!sp_empty(item->call_id) ? item->call_id
				   : field_text(expected, "call_id")),
		"name", spv_str(!sp_empty(item->name) ? item->name : field_text(expected, "name")),
		"detail", spv_str(sp_cpslice(detail, 0, SESSION_REPLAY_DIVERGENCE_DETAIL_CHARS)),
		NULL);

	if (sp_streq(category, "verdict") && expected) {
		spv_set(evidence, "expected",
			spv_dict_of("ok", spv_copy(spv_get(expected, "ok")),
				    "refused", spv_copy(spv_get(expected, "refused")),
				    "exit_code", spv_copy(spv_get(expected, "exit_code")), NULL));
		spv_set(evidence, "observed", observed);
	}

	return evidence;
}

/**
 * @brief Records a divergence.
 *
 * @param self      The comparison.
 * @param category  The kind of finding.
 * @param position  The call's position.
 * @param expected  The expectation, or NULL.
 * @param item      What the call produced.
 * @param detail    The explanation.
 * @return The evidence.
 */

static sp_val *diverge(struct result_comparison *self, const char *category, int64_t position,
		       const sp_val *expected, const struct tool_record *item, const char *detail)
{
	sp_val *evidence = evidence_of(category, position, expected, item, detail);

	spv_append(self->divergences, evidence);

	return evidence;
}

/**
 * @brief Records an unavailability, once per category.
 *
 * It is not a match, and reporting it twice would look like two findings.
 *
 * @param self      The comparison.
 * @param category  The kind of finding.
 * @param position  The call's position.
 * @param expected  The expectation, or NULL.
 * @param item      What the call produced.
 * @param detail    The explanation.
 * @return The evidence, or NULL when the category was already reported.
 */

static sp_val *unavailable(struct result_comparison *self, const char *category,
			   int64_t position, const sp_val *expected,
			   const struct tool_record *item, const char *detail)
{
	const sp_val *notice;
	sp_val *evidence;

	SPV_LIST_FOREACH(self->notices, notice) {
		if (sp_streq(spv_get_str(notice, "category"), category))
			return NULL;
	}

	evidence = evidence_of(category, position, expected, item, detail);
	spv_append(self->notices, evidence);

	return evidence;
}

/**
 * @brief Compares one arrived result against the expectation at its position.
 *
 * @param self  The comparison.
 * @param item  What the call produced.
 * @return The first structured evidence produced, a divergence or an
 *         unavailability, as a dict with "category", "position", "call_id",
 *         "name" and "detail"; NULL when the result agrees or the
 *         unavailability was already reported.
 */

sp_val *result_comparison_check(struct result_comparison *self, const struct tool_record *item)
{
	static const char *const verdict_fields[] = { "ok", "refused", "exit_code" };
	int64_t position = self->checked;
	const char *recorded_id, *observed_id, *recorded_name, *reference, *observed_ref;
	sp_val *expected, *observed;
	size_t i;

	self->checked += 1;
	expected = position < (int64_t)spv_len(self->expected)
		   ? spv_at(self->expected, position) : NULL;

	if (!expected)
		return unavailable(self, "no_expectation", position, NULL, item,
				   "the recording holds no result expectation at this position, so "
				   "this call was compared against nothing; the absence of proof is "
				   "evidence of nothing checked, not of agreement");

	recorded_id = field_text(expected, "call_id");
	observed_id = sp_or(item->call_id, "");

	if (!sp_empty(recorded_id) && !sp_streq(recorded_id, observed_id))
		return diverge(self, "identity", position, expected, item,
			       sp_fmt("call id %s was recorded, %s arrived", sp_repr(recorded_id),
				      sp_repr(observed_id)));

	recorded_name = field_text(expected, "name");

	if (!sp_streq(recorded_name, sp_or(item->name, "")))
		return diverge(self, "identity", position, expected, item,
			       sp_fmt("tool %s was recorded, %s arrived", sp_repr(recorded_name),
				      sp_repr(sp_or(item->name, ""))));

	observed = observed_verdict(item);

	for (i = 0; i < SP_ARRAY_LEN(verdict_fields); i++) {
		const sp_val *want = spv_get(expected, verdict_fields[i]);
		const sp_val *value = spv_get(observed, verdict_fields[i]);

		if (!spv_eq(want, value))
			return diverge(self, "verdict", position, expected, item,
				       sp_fmt("%s differs: recorded %s, observed %s",
					      verdict_fields[i], spv_repr(want), spv_repr(value)));
	}

	/*
	 * The structure agrees. Content is the second question, and it has an
	 * answer only with a key and a reference.
	 */

	reference = field_text(expected, SESSION_REPLAY_CONTENT_FIELD);

	if (sp_empty(reference))
		return unavailable(self, "content_unavailable", position, expected, item,
				   "the recording states no content reference, so the result "
				   "content was not evaluated; the structural facts agree and that "
				   "is all that is claimed");

	if (!self->key)
		return unavailable(self, "content_unavailable", position, expected, item,
				   "no verification key is available (" SESSION_REPLAY_RESULT_KEY_ENV
				   " names it), so the result content was not evaluated; the "
				   "structural facts agree and that is all that is claimed");

	observed_ref = sp_or(session_replay_result_content(sp_or(item->result, ""), self->key),
			     "");

	if (!sp_compare_digest_str(observed_ref, reference))
		return diverge(self, "content", position, expected, item,
			       "the result content differs from the recorded reference");

	self->content_compared += 1;

	return NULL;
}

/**
 * @brief What the comparison has to say once the replay is over.
 *
 * "agreement" is true only when every expectation was met, content included,
 * and nothing diverged or remained unavailable.
 *
 * @param self  The comparison.
 * @return A dict with "checked", "expected", "divergences",
 *         "first_divergence", "content_checked", "content_unavailable" and
 *         "agreement".
 */

sp_val *result_comparison_report(const struct result_comparison *self)
{
	int64_t expected = (int64_t)spv_len(self->expected);
	bool agreement = expected && self->checked == expected &&
			 !spv_len(self->divergences) && !spv_len(self->notices) &&
			 self->content_compared == expected;

	return spv_dict_of("checked", spv_int(self->checked),
			   "expected", spv_int(expected),
			   "divergences", spv_copy(self->divergences),
			   "first_divergence", spv_len(self->divergences)
					       ? spv_at(self->divergences, 0) : NULL,
			   "content_checked", spv_int(self->content_compared),
			   "content_unavailable", spv_len(self->notices)
						  ? spv_at(self->notices, 0) : NULL,
			   "agreement", spv_bool(agreement), NULL);
}

/**
 * @brief A token count as a positive integer, and nothing else counts.
 *
 * Booleans are refused, and a fractional number is invalid rather than
 * truncated: a recording that says 2048.7 said it wrong.
 *
 * @param value  Any value.
 * @return The count, or 0 when the value is not a positive whole number.
 */

static int64_t token_count(const sp_val *value)
{
	double number;

	if (spv_is_int(value))
		return spv_as_int(value, 0) > 0 ? spv_as_int(value, 0) : 0;

	if (spv_is_float(value)) {
		number = spv_as_float(value, 0);

		if (number > 0 && number == (double)(int64_t)number)
			return (int64_t)number;
	}

	return 0;
}

/**
 * @brief The validated condition fields of a header line.
 *
 * A header that states none of the fields is a recording older than
 * conditions; one that states some and not all is broken, and says so.
 *
 * @param header  The header dict (an empty dict when there is none).
 * @return The four conditions as a dict, or an empty dict; NULL with a
 *         pending error.
 * @exception ReplayConditionsError for incomplete or invalid conditions.
 */

static sp_val *header_conditions(const sp_val *header)
{
	const struct sp_strv *profiles = thinking_profiles();
	struct sp_strv *missing = sp_strv_new();
	const sp_val *profile_value, *budget_value;
	int64_t window, cap, budget = 0;
	char *profile;
	size_t i, stated = 0;

	for (i = 0; i < SP_ARRAY_LEN(condition_fields); i++) {
		if (spv_has(header, condition_fields[i]))
			stated++;
		else
			sp_strv_push(missing, condition_fields[i]);
	}

	if (!stated)
		return spv_dict();

	if (missing->len)
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "the recording's conditions are incomplete:"
				" missing %s; restate them with %s", sp_join(", ", missing),
				SESSION_REPLAY_REPLAY_CONDITIONS_ENV));

	window = token_count(spv_get(header, SESSION_REPLAY_CONTEXT_WINDOW_FIELD));

	if (!window)
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s=%s: the context window must be a "
				"positive number of tokens", SESSION_REPLAY_CONTEXT_WINDOW_FIELD,
				spv_repr(spv_get(header, SESSION_REPLAY_CONTEXT_WINDOW_FIELD))));

	cap = token_count(spv_get(header, SESSION_REPLAY_RESPONSE_CAP_FIELD));

	if (!cap)
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s=%s: the per-response cap must be a "
				"positive number of tokens", SESSION_REPLAY_RESPONSE_CAP_FIELD,
				spv_repr(spv_get(header, SESSION_REPLAY_RESPONSE_CAP_FIELD))));

	profile_value = spv_get(header, SESSION_REPLAY_THINKING_PROFILE_FIELD);

	if (!spv_is_str(profile_value) ||
	    !sp_strv_contains(profiles, sp_lower(sp_strip(spv_as_str(profile_value)))))
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s=%s: expected one of %s",
				SESSION_REPLAY_THINKING_PROFILE_FIELD, spv_repr(profile_value),
				sp_join(", ", profiles)));

	profile = sp_lower(sp_strip(spv_as_str(profile_value)));
	budget_value = spv_get(header, SESSION_REPLAY_THINKING_BUDGET_FIELD);

	if (sp_streq(profile, "bounded")) {
		budget = token_count(budget_value);

		if (!budget)
			return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s=%s: the bounded profile needs a "
					"positive number of reasoning tokens",
					SESSION_REPLAY_THINKING_BUDGET_FIELD, spv_repr(budget_value)));
	} else if (budget_value) {
		/*
		 * A budget on any other profile is invalid, exactly as the live
		 * thinking policy refuses it: the header and the command line
		 * carry the same contract.
		 */

		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s is set but %s is %s: a budget applies "
				"only to the bounded profile", SESSION_REPLAY_THINKING_BUDGET_FIELD,
				SESSION_REPLAY_THINKING_PROFILE_FIELD, sp_repr(profile)));
	}

	return spv_dict_of(SESSION_REPLAY_CONTEXT_WINDOW_FIELD, spv_int(window),
			   SESSION_REPLAY_RESPONSE_CAP_FIELD, spv_int(cap),
			   SESSION_REPLAY_THINKING_PROFILE_FIELD, spv_str(profile),
			   SESSION_REPLAY_THINKING_BUDGET_FIELD, budget ? spv_int(budget) : NULL,
			   NULL);
}

/**
 * @brief The context window SPEAR_CTX states, read as the CLI reads it.
 *
 * Decimal digits with an optional sign and surrounding blanks; anything else,
 * and a count that is not positive, states no window.
 *
 * @return The window, or 0.
 */

static int64_t env_window(void)
{
	const char *text = sp_strip(sp_env_get("SPEAR_CTX", ""));
	const char *digits = text + (*text == '+' || *text == '-');
	char *end;
	long long value;

	if (!*digits || strspn(digits, "0123456789") != strlen(digits))
		return 0;

	errno = 0;
	value = strtoll(text, &end, 10);

	return errno || value <= 0 ? 0 : value;
}

/**
 * @brief The effective conditions of a live backend, as the header states them.
 *
 * All four fields or none: a header that knows the window but not the cap
 * would be a condition set no replay could validate.
 *
 * @param inner   The live backend.
 * @param window  The settled context window, or 0 to ask the backend and
 *                the environment.
 * @return The conditions dict, empty when they are not all known.
 */

static sp_val *recorded_conditions(struct model_backend *inner, int64_t window)
{
	struct thinking_policy *policy = NULL;
	sp_val *fields, *thinking;
	int64_t cap = token_count(model_backend_attr(inner, "response_cap"));

	if (!cap)
		cap = token_count(spv_int(AGENT_CORE_TURN_RESPONSE_MAX_TOKENS));

	if (!window)
		window = token_count(model_backend_attr(inner, "context_window"));

	if (!window)
		window = env_window();

	if (!window || !cap)
		return spv_dict();

	fields = spv_dict_of(SESSION_REPLAY_CONTEXT_WINDOW_FIELD, spv_int(window),
			     SESSION_REPLAY_RESPONSE_CAP_FIELD, spv_int(cap), NULL);
	thinking = model_backend_attr(inner, "thinking");

	if (thinking)
		policy = static_cast<struct thinking_policy*>(spv_as_ptr(thinking));

	if (!policy) {
		policy = thinking_policy_from_env(NULL);

		/*
		 * A backend whose thinking cannot be read records no
		 * conditions; the live session still runs, and only replay
		 * refuses.
		 */

		if (!policy)
			sp_err_clear();
	}

	if (!policy)
		return spv_dict();

	spv_set_str(fields, SESSION_REPLAY_THINKING_PROFILE_FIELD, policy->profile);
	spv_set(fields, SESSION_REPLAY_THINKING_BUDGET_FIELD, spv_copy(policy->budget));

	return fields;
}

/**
 * @brief Reads the conditions restated in SPEAR_REPLAY_CONDITIONS.
 *
 * This is the only way an older coding recording may run. Partial or invalid
 * values are refused: there is no implied value.
 *
 * @param environment  Variables to read (values are `const char *`); NULL for
 *                     the process environment.
 * @return The validated conditions as a dict, or NULL when the variable is
 *         unset or blank; test sp_err() to tell a failure from none.
 * @exception ReplayConditionsError when the value is not a JSON object, or
 *            states unknown, missing or invalid fields.
 */

sp_val *session_replay_conditions_from_env(const struct sp_map *environment)
{
	const char *raw = static_cast<const char*>(environment ? sp_map_get(environment,
						   SESSION_REPLAY_REPLAY_CONDITIONS_ENV)
				      : sp_env_get(SESSION_REPLAY_REPLAY_CONDITIONS_ENV, NULL));
	struct sp_strv *keys, *unknown = sp_strv_new(), *missing = sp_strv_new();
	sp_val *stated;
	size_t i, j;

	raw = sp_strip(sp_or(raw, ""));

	if (sp_empty(raw))
		return NULL;

	stated = sp_json_loads(raw);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s must be a JSON object stating %s",
				SESSION_REPLAY_REPLAY_CONDITIONS_ENV,
				sp_join(", ", sp_strv_from_argv(SP_ARRAY_LEN(condition_fields),
								(char **)condition_fields))));
	}

	if (!spv_is_dict(stated))
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s must be a JSON object",
				SESSION_REPLAY_REPLAY_CONDITIONS_ENV));

	keys = spv_keys(stated);

	for (i = 0; i < keys->len; i++) {
		bool known = false;

		for (j = 0; j < SP_ARRAY_LEN(condition_fields); j++)
			known = known || sp_streq(keys->items[i], condition_fields[j]);

		if (!known)
			sp_strv_push(unknown, keys->items[i]);
	}

	if (unknown->len) {
		struct sp_strv *quoted = sp_strv_new();

		sp_strv_sort(unknown);

		for (i = 0; i < unknown->len; i++)
			sp_strv_push(quoted, sp_repr(unknown->items[i]));

		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s states unknown field(s) %s",
				SESSION_REPLAY_REPLAY_CONDITIONS_ENV, sp_join(", ", quoted)));
	}

	for (i = 0; i < SP_ARRAY_LEN(condition_fields); i++) {
		if (!spv_get(stated, condition_fields[i]) &&
		    !sp_streq(condition_fields[i], SESSION_REPLAY_THINKING_BUDGET_FIELD))
			sp_strv_push(missing, condition_fields[i]);
	}

	if (missing->len)
		return static_cast<sp_val*>(sp_raise(&ReplayConditionsError, "%s is missing %s; no value is implied",
				SESSION_REPLAY_REPLAY_CONDITIONS_ENV, sp_join(", ", missing)));

	return header_conditions(stated);
}

/**
 * @brief A canonical turn as the line written in a recording.
 *
 * @param turn  The turn.
 * @return The dict.
 */

static sp_val *turn_to_val(const struct model_turn *turn)
{
	sp_val *calls = spv_list();
	size_t i;

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct model_tool_call *call = static_cast<const struct model_tool_call*>(turn->tool_calls->items[i]);

		spv_append(calls, spv_dict_of("id", spv_str(call->id), "name", spv_str(call->name),
					      "arguments", spv_is_dict(call->arguments)
					      ? spv_copy(call->arguments) : spv_dict(), NULL));
	}

	return spv_dict_of("text", spv_str(turn->text), "tool_calls", calls,
			   "stop_reason", spv_str(stop_reason_str(turn->stop_reason)),
			   "usage", spv_truthy(turn->usage) ? spv_copy(turn->usage) : NULL,
			   "error", spv_str(turn->error), NULL);
}

/**
 * @brief The text of an optional recorded value.
 *
 * @param value  Any value.
 * @return Its text, or NULL for None.
 */

static const char *opt_text(const sp_val *value)
{
	return value ? spv_to_str(value) : NULL;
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
 * @brief Reads a canonical turn back from its recorded line.
 *
 * An unknown stop reason reads as "other".
 *
 * @param raw  The line, a dict.
 * @return The turn; NULL with a pending error.
 * @exception KeyError for a tool call without id or name.
 * @exception TypeError for tool calls or arguments of the wrong type.
 */

static struct model_turn *turn_from_val(const sp_val *raw)
{
	struct sp_vec *calls = sp_vec_new();
	const sp_val *list = spv_get(raw, "tool_calls"), *item;
	enum stop_reason stop;
	const char *stop_text;

	if (spv_truthy(list)) {
		if (!spv_is_list(list))
			return static_cast<struct model_turn*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(list)));

		SPV_LIST_FOREACH(list, item) {
			const sp_val *arguments;

			if (!spv_is_dict(item))
				return static_cast<struct model_turn*>(sp_raise(&TypeError, "%s indices must be integers",
						type_name(item)));

			if (!spv_has(item, "id"))
				return static_cast<struct model_turn*>(sp_raise(&KeyError, "'id'"));

			if (!spv_has(item, "name"))
				return static_cast<struct model_turn*>(sp_raise(&KeyError, "'name'"));

			arguments = spv_get(item, "arguments");

			if (spv_truthy(arguments) && !spv_is_dict(arguments))
				return static_cast<struct model_turn*>(sp_raise(&TypeError, "cannot convert dictionary update sequence "
						"element #0 to a sequence"));

			sp_vec_push(calls, model_tool_call_new(
					    opt_text(spv_get(item, "id")),
					    opt_text(spv_get(item, "name")),
					    spv_truthy(arguments) ? spv_copy(arguments) : spv_dict()));
		}
	}

	stop_text = spv_truthy(spv_get(raw, "stop_reason"))
		    ? spv_to_str(spv_get(raw, "stop_reason")) : "end_turn";

	if (!stop_reason_parse(stop_text, &stop))
		stop = STOP_REASON_OTHER;

	return model_turn_new(spv_truthy(spv_get(raw, "text")) ? spv_to_str(spv_get(raw, "text"))
			      : "", calls, stop, spv_get(raw, "usage"),
			      opt_text(spv_get(raw, "error")));
}

/**
 * @brief Reads a raw turn back from its recorded line.
 *
 * Calls come back as recorded: arguments stay the original JSON text, so
 * replay gives back what the wire said.
 *
 * @param raw  The line, a dict.
 * @return The turn; NULL with a pending error.
 * @exception TypeError when the calls are not a list of dicts.
 */

static struct raw_turn *raw_turn_from_val(const sp_val *raw)
{
	const sp_val *list = spv_get(raw, "calls"), *item;
	sp_val *calls = spv_list();

	if (spv_truthy(list)) {
		if (!spv_is_list(list))
			return static_cast<struct raw_turn*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(list)));

		SPV_LIST_FOREACH(list, item) {
			if (!spv_is_dict(item))
				return static_cast<struct raw_turn*>(sp_raise(&TypeError, "cannot convert dictionary update "
						"sequence element #0 to a sequence"));

			spv_append(calls, spv_copy(item));
		}
	}

	return raw_turn_new(spv_truthy(spv_get(raw, "text")) ? spv_to_str(spv_get(raw, "text"))
			    : "", calls, opt_text(spv_get(raw, "finish_reason")),
			    spv_truthy(spv_get(raw, "reasoning"))
			    ? spv_to_str(spv_get(raw, "reasoning")) : "",
			    spv_get(raw, "usage"), opt_text(spv_get(raw, "error")),
			    spv_get(raw, "metrics"));
}

/**
 * @brief The complete entry of the backend interface for a recording backend.
 *
 * @param self          The recording backend.
 * @param system        The system text.
 * @param conversation  The conversation.
 * @param tools         The tools.
 * @param use_tools     Whether tools are offered.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Context of on_token.
 * @return As recording_backend_complete().
 */

static struct model_turn *recording_complete(void *self, const char *system,
					     const struct sp_vec *conversation,
					     const struct sp_vec *tools, bool use_tools,
					     model_backend_token_fn on_token, void *on_token_ctx)
{
	return recording_backend_complete(static_cast<struct recording_backend*>(self), system, conversation, tools, use_tools, on_token,
					  on_token_ctx);
}

/**
 * @brief The complete_messages entry of the backend interface for a recording backend.
 *
 * @param self          The recording backend.
 * @param messages      The message history.
 * @param tools         The tool declarations.
 * @param max_tokens    Reply cap.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Context of on_token.
 * @param stop          Stop poll.
 * @param stop_ctx      Context of stop.
 * @return As recording_backend_complete_messages().
 */

static struct raw_turn *recording_complete_messages(void *self, const sp_val *messages,
						    const sp_val *tools, int64_t max_tokens,
						    model_backend_token_fn on_token,
						    void *on_token_ctx, model_backend_stop_fn stop,
						    void *stop_ctx)
{
	return recording_backend_complete_messages(static_cast<struct recording_backend*>(self), messages, tools, max_tokens, on_token,
						   on_token_ctx, stop, stop_ctx);
}

/**
 * @brief The discover_model_name entry of the backend interface for a recording backend.
 *
 * @param self  The recording backend.
 * @return As recording_backend_discover_model_name().
 */

static const char *recording_discover(void *self)
{
	return recording_backend_discover_model_name(static_cast<struct recording_backend*>(self));
}

/**
 * @brief The attributes a recording backend answers.
 *
 * @param self  The recording backend.
 * @param name  "max_tokens", "streams_cancellably", "thinking_label" or "path".
 * @return The value, or NULL for any other name.
 */

static sp_val *recording_attr(void *self, const char *name)
{
	struct recording_backend *backend = static_cast<struct recording_backend*>(self);

	if (sp_streq(name, "max_tokens"))
		return recording_backend_max_tokens(backend);

	if (sp_streq(name, "streams_cancellably"))
		return spv_bool(recording_backend_streams_cancellably(backend));

	if (sp_streq(name, "thinking_label"))
		return spv_str(recording_backend_thinking_label(backend));

	if (sp_streq(name, "path"))
		return spv_str(backend->path);

	return NULL;
}

/**
 * @brief Opens a recording in front of a live backend and writes its header.
 *
 * The header states the model and, when they are all known, the conditions
 * the session runs under. The directory is created when missing and an
 * existing file is replaced.
 *
 * @param inner  The live backend.
 * @param path   The recording to write.
 * @return The recording backend; NULL with a pending error.
 * @exception OSError when the file cannot be created.
 */

struct recording_backend *recording_backend_new(struct model_backend *inner, const char *path)
{
	struct recording_backend *self = SP_NEW(struct recording_backend);
	struct model_backend *backend = SP_NEW(struct model_backend);
	const sp_val *model = model_backend_attr(inner, "model");
	char *directory, *text;
	sp_val *header;

	self->inner = inner;
	self->path = path;
	pthread_mutex_init(&self->lock, NULL);
	self->expected = spv_list();
	self->divergences = spv_list();
	self->result_index = 0;

	/*
	 * The operator's key, read once for this instance: the key itself
	 * never reaches the file.
	 */

	self->result_key = load_result_key();
	directory = sp_path_dirname(sp_path_abspath(path));

	if (!sp_empty(directory) && sp_fs_makedirs(directory, 0777, true) < 0)
		return NULL;

	/*
	 * Written now, not on the first turn: the header is the one line a
	 * reader must have even for a session that records no turn at all.
	 */

	header = spv_dict_of("kind", spv_str("header"),
			     "model", model ? spv_copy(model) : spv_str(""), NULL);
	spv_update(header, recorded_conditions(inner, 0));
	text = sp_json_dumps_ex(header, 0, -1);

	if (!text || sp_fs_write_text(path, sp_cat(text, "\n", NULL)) < 0)
		return NULL;

	backend->self = self;
	backend->kind = "recording_backend";
	backend->complete = recording_complete;
	backend->complete_messages = recording_complete_messages;
	backend->discover_model_name = recording_discover;
	backend->attr = recording_attr;
	self->backend = backend;

	return self;
}

/**
 * @brief The recording backend behind a model backend, if it is one.
 *
 * @param backend  Any model backend, NULL included.
 * @return The recording backend, or NULL when backend is something else.
 */

struct recording_backend *recording_backend_cast(struct model_backend *backend)
{
	if (!backend || !sp_streq(backend->kind, "recording_backend"))
		return NULL;

	return static_cast<struct recording_backend*>(backend->self);
}

/**
 * @brief Asks the live backend for the name of its model.
 *
 * @param self  The recording backend.
 * @return The name, possibly NULL; a failure of the live backend stays pending.
 */

const char *recording_backend_discover_model_name(struct recording_backend *self)
{
	return model_backend_discover_model_name(self->inner);
}

/**
 * @brief Runs one raw completion on the live backend and records it.
 *
 * @param self          The recording backend.
 * @param messages      The caller's own message history (a list of dicts).
 * @param tools         The tool definitions (a list of dicts).
 * @param max_tokens    Token cap of the call.
 * @param on_token      Called as tokens arrive; may be NULL.
 * @param on_token_ctx  Passed to on_token.
 * @param stop          Polled while streaming, true closes the stream; may be NULL.
 * @param stop_ctx      Passed to stop.
 * @return The turn as the wire returned it; NULL with a pending error.
 * @exception OSError when the recording cannot be written; the live
 *            backend's own errors are propagated.
 */

struct raw_turn *recording_backend_complete_messages(struct recording_backend *self,
						     const sp_val *messages,
						     const sp_val *tools, int64_t max_tokens,
						     void (*on_token)(void *ctx),
						     void *on_token_ctx,
						     bool (*stop)(void *ctx), void *stop_ctx)
{
	struct raw_turn *turn = model_backend_complete_messages(self->inner, messages, tools,
								 max_tokens, on_token,
								 on_token_ctx, stop, stop_ctx);
	sp_val *line;
	int rc;

	if (!turn)
		return NULL;

	line = spv_dict_of("kind", spv_str("raw_turn"), "text", spv_str(turn->text),
			   "calls", spv_copy(turn->calls ? turn->calls : spv_list()),
			   "finish_reason", spv_str(turn->finish_reason),
			   "usage", spv_truthy(turn->usage) ? spv_copy(turn->usage) : NULL,
			   "metrics", spv_truthy(turn->metrics) ? spv_copy(turn->metrics) : NULL,
			   NULL);
	pthread_mutex_lock(&self->lock);
	rc = append_jsonl(self->path, line);
	pthread_mutex_unlock(&self->lock);

	return rc < 0 ? NULL : turn;
}

/**
 * @brief Keeps what one core call produced, beside the turn that asked it.
 *
 * An unwritable file does not cost the session: the failure is dropped.
 *
 * @param self  The recording backend.
 * @param item  What the call produced.
 */

void recording_backend_record_tool_result(struct recording_backend *self,
					  const struct tool_record *item)
{
	if (session_replay_record_tool_result_line(self->path, item, self->result_key,
						   &self->lock) < 0 && sp_err_is(&OSError))
		sp_err_clear();
}

/**
 * @brief The live backend's reply budget.
 *
 * @param self  The recording backend.
 * @return An int, or NULL when the live backend states none.
 */

sp_val *recording_backend_max_tokens(const struct recording_backend *self)
{
	return model_backend_attr(self->inner, "max_tokens");
}

/**
 * @brief Tells whether the live backend's streams can be cancelled.
 *
 * @param self  The recording backend.
 * @return The live backend's answer; false when it states none.
 */

bool recording_backend_streams_cancellably(const struct recording_backend *self)
{
	return spv_truthy(model_backend_attr(self->inner, "streams_cancellably"));
}

/**
 * @brief The live backend's description of its thinking profile.
 *
 * @param self  The recording backend.
 * @return The label, or NULL when the live backend states none.
 */

const char *recording_backend_thinking_label(const struct recording_backend *self)
{
	return opt_text(model_backend_attr(self->inner, "thinking_label"));
}

/**
 * @brief Runs one completion on the live backend and records it.
 *
 * A recording that cannot be written does not cost the session: the failure
 * is dropped.
 *
 * @param self          The recording backend.
 * @param system        The system prompt.
 * @param conversation  The conversation (struct conversation_message *).
 * @param tools         The tools offered (struct tool_definition *).
 * @param use_tools     Whether the model may call tools.
 * @param on_token      Called as tokens arrive; may be NULL.
 * @param on_token_ctx  Passed to on_token.
 * @return The turn; NULL with the live backend's pending error.
 */

struct model_turn *recording_backend_complete(struct recording_backend *self,
					      const char *system,
					      const struct sp_vec *conversation,
					      const struct sp_vec *tools, bool use_tools,
					      void (*on_token)(void *ctx), void *on_token_ctx)
{
	struct model_turn *turn = model_backend_complete(self->inner, system, conversation, tools,
							 use_tools, on_token, on_token_ctx);

	if (!turn)
		return NULL;

	pthread_mutex_lock(&self->lock);

	/*
	 * A recording that cannot be written must not cost the user the
	 * session it was recording.
	 */

	if (append_jsonl(self->path, turn_to_val(turn)) < 0 && sp_err_is(&OSError))
		sp_err_clear();

	pthread_mutex_unlock(&self->lock);

	return sp_err() ? NULL : turn;
}

/**
 * @brief Completes the header with the window the process settled on.
 *
 * The backend exists before the window is resolved. While the file holds
 * nothing but the header, the header is rewritten with the full condition
 * set; once turns are recorded the file is append-only evidence and the
 * header is kept as it is. Failures are dropped.
 *
 * @param self    The recording backend.
 * @param window  The resolved context window; ignored unless positive.
 */

void recording_backend_note_context_window(struct recording_backend *self, int64_t window)
{
	struct sp_strv *lines, *keys;
	sp_val *fields, *header;
	const char *text;
	bool same = true;
	size_t i;

	if (window <= 0)
		return;

	fields = recorded_conditions(self->inner, window);

	if (!spv_len(fields))
		return;

	pthread_mutex_lock(&self->lock);
	text = sp_fs_read_text(self->path);

	if (!text)
		goto out;

	lines = sp_splitlines(text, true);

	/*
	 * An empty file has no header to complete; a file that already holds
	 * turns keeps its header untouched.
	 */

	if (lines->len != 1)
		goto out;

	header = sp_json_loads(lines->items[0]);

	if (sp_err() || !spv_is_dict(header) ||
	    !sp_streq(spv_as_str(spv_get(header, "kind")), "header"))
		goto out;

	keys = spv_keys(fields);

	for (i = 0; i < keys->len; i++)
		same = same && spv_eq(spv_get(header, keys->items[i]),
				      spv_get(fields, keys->items[i]));

	if (same)
		goto out;

	spv_update(header, fields);
	text = sp_json_dumps_ex(header, SP_JSON_UNICODE, -1);

	if (text)
		sp_fs_write_text(self->path, sp_cat(text, "\n", NULL));

out:
	sp_err_clear();
	pthread_mutex_unlock(&self->lock);
}

/**
 * @brief The complete entry of the backend interface for a replay backend.
 *
 * @param self          The replay backend.
 * @param system        Ignored.
 * @param conversation  Counted.
 * @param tools         Ignored.
 * @param use_tools     Noted.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Context of on_token.
 * @return As replay_backend_complete().
 */

static struct model_turn *replay_complete(void *self, const char *system,
					  const struct sp_vec *conversation,
					  const struct sp_vec *tools, bool use_tools,
					  model_backend_token_fn on_token, void *on_token_ctx)
{
	return replay_backend_complete(static_cast<struct replay_backend*>(self), system, conversation, tools, use_tools, on_token,
				       on_token_ctx);
}

/**
 * @brief The complete_messages entry of the backend interface for a replay backend.
 *
 * @param self          The replay backend.
 * @param messages      Ignored.
 * @param tools         Ignored.
 * @param max_tokens    Ignored.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Context of on_token.
 * @param stop          Ignored.
 * @param stop_ctx      Ignored.
 * @return As replay_backend_complete_messages().
 */

static struct raw_turn *replay_complete_messages(void *self, const sp_val *messages,
						 const sp_val *tools, int64_t max_tokens,
						 model_backend_token_fn on_token,
						 void *on_token_ctx, model_backend_stop_fn stop,
						 void *stop_ctx)
{
	return replay_backend_complete_messages(static_cast<struct replay_backend*>(self), messages, tools, max_tokens, on_token,
						on_token_ctx, stop, stop_ctx);
}

/**
 * @brief The discover_model_name entry of the backend interface for a replay backend.
 *
 * @param self  The replay backend.
 * @return As replay_backend_discover_model_name().
 */

static const char *replay_discover(void *self)
{
	return replay_backend_discover_model_name(static_cast<const struct replay_backend*>(self));
}

/**
 * @brief The attributes a replay backend answers.
 *
 * @param self  The replay backend.
 * @param name  The attribute name.
 * @return The value, or NULL for a name the replay backend does not have.
 */

static sp_val *replay_attr(void *self, const char *name)
{
	struct replay_backend *backend = static_cast<struct replay_backend*>(self);
	struct thinking_policy *policy;

	if (sp_streq(name, "model"))
		return spv_str(backend->model);

	if (sp_streq(name, "path"))
		return spv_str(backend->path);

	if (sp_streq(name, "conditions"))
		return backend->conditions;

	if (sp_streq(name, "context_window"))
		return replay_backend_context_window(backend);

	if (sp_streq(name, "response_cap"))
		return replay_backend_response_cap(backend);

	if (sp_streq(name, "thinking")) {
		policy = replay_backend_thinking(backend);

		return policy ? spv_ptr(policy, "thinking_policy") : NULL;
	}

	if (sp_streq(name, "thinking_label"))
		return spv_str(replay_backend_thinking_label(backend));

	if (sp_streq(name, "index"))
		return spv_int(backend->index);

	if (sp_streq(name, "raw_index"))
		return spv_int(backend->raw_index);

	if (sp_streq(name, "calls"))
		return backend->calls;

	if (sp_streq(name, "exhausted"))
		return spv_bool(replay_backend_exhausted(backend));

	if (sp_streq(name, "raw_exhausted"))
		return spv_bool(replay_backend_raw_exhausted(backend));

	if (sp_streq(name, "divergences"))
		return replay_backend_divergences(backend);

	if (sp_streq(name, "result_report"))
		return replay_backend_result_report(backend);

	return NULL;
}

/**
 * @brief Splits a recording into lines as a text file reads them.
 *
 * Lines end at \n, \r or \r\n, each read as a \n.
 *
 * @param text  The whole file.
 * @return The lines, without their terminators.
 */

static struct sp_strv *text_lines(const char *text)
{
	struct sp_strv *lines = sp_strv_new();
	const char *start = text, *p = text;

	while (*p) {
		if (*p == '\n' || *p == '\r') {
			sp_strv_push(lines, sp_strndup(start, (size_t)(p - start)));

			if (*p == '\r' && p[1] == '\n')
				p++;

			start = p + 1;
		}

		p++;
	}

	if (p > start)
		sp_strv_push(lines, sp_strndup(start, (size_t)(p - start)));

	return lines;
}

/**
 * @brief Applies restated conditions to a recording's own.
 *
 * Restated conditions fill in a recording that states none; for one that
 * states them they may repeat them, never replace them.
 *
 * @param self        The replay backend.
 * @param conditions  The restated conditions.
 * @return 0, or -1 with a pending error.
 * @exception ReplayConditionsError for unknown fields, invalid values or a
 *            contradiction with the recording.
 */

static int apply_restated(struct replay_backend *self, const sp_val *conditions)
{
	struct sp_strv *keys = spv_keys(conditions), *unknown = sp_strv_new();
	struct sp_strv *conflicting = sp_strv_new();
	sp_val *restated;
	size_t i, j;

	for (i = 0; i < keys->len; i++) {
		bool known = false;

		for (j = 0; j < SP_ARRAY_LEN(condition_fields); j++)
			known = known || sp_streq(keys->items[i], condition_fields[j]);

		if (!known)
			sp_strv_push(unknown, sp_repr(keys->items[i]));
	}

	if (unknown->len) {
		sp_strv_sort(unknown);

		return SP_RAISE_INT(&ReplayConditionsError, "restated conditions state unknown "
				    "field(s) %s", sp_join(", ", unknown));
	}

	restated = header_conditions(conditions);

	if (!restated)
		return -1;

	if (!spv_len(self->conditions)) {
		if (spv_len(restated))
			self->conditions = restated;

		return 0;
	}

	if (!spv_len(restated))
		return 0;

	keys = spv_keys(restated);

	for (i = 0; i < keys->len; i++) {
		if (!spv_eq(spv_get(self->conditions, keys->items[i]),
			    spv_get(restated, keys->items[i])))
			sp_strv_push(conflicting, keys->items[i]);
	}

	if (conflicting->len) {
		sp_strv_sort(conflicting);

		return SP_RAISE_INT(&ReplayConditionsError, "restated conditions contradict the "
				    "recording's own: %s differ; the recording's conditions stand",
				    sp_join(", ", conflicting));
	}

	return 0;
}

/**
 * @brief Opens a recording and validates its conditions.
 *
 * Restated conditions fill in a recording that states none; they may repeat
 * the recording's own, never replace them.
 *
 * @param path        The recording.
 * @param conditions  Restated conditions as a dict, or NULL.
 * @return The replay backend; NULL with a pending error.
 * @exception OSError when the recording cannot be read.
 * @exception JSONDecodeError for a line that is not JSON.
 * @exception KeyError for a recorded tool call without id or name.
 * @exception ReplayConditionsError when the conditions are incomplete,
 *            invalid, unknown, or contradict the recording's own.
 */

struct replay_backend *replay_backend_new(const char *path, const sp_val *conditions)
{
	struct replay_backend *self = SP_NEW(struct replay_backend);
	struct model_backend *backend = SP_NEW(struct model_backend);
	const sp_val *header = spv_dict();
	struct sp_strv *lines;
	const char *text;
	size_t i;

	self->path = path;
	self->model = "";
	self->conditions = spv_dict();
	self->turns = sp_vec_new();
	self->index = 0;
	self->calls = spv_list();

	/*
	 * Raw turns keep their own sequence and cursor: side calls interleaved
	 * into a session must not consume core entries, and core turns must not
	 * consume side entries.
	 */

	self->raw_turns = sp_vec_new();
	self->raw_index = 0;
	self->expected_results = spv_list();

	/*
	 * The operator's key, read once for this instance. Without one the
	 * content pass says it could not run rather than agreeing with itself.
	 */

	self->result_key = load_result_key();
	self->comparison = result_comparison_new(NULL, self->result_key);
	pthread_mutex_init(&self->lock, NULL);
	text = sp_fs_read_text(path);

	if (!text)
		return NULL;

	lines = text_lines(text);

	for (i = 0; i < lines->len; i++) {
		const char *kind;
		sp_val *raw;

		if (sp_empty(sp_strip(lines->items[i])))
			continue;

		raw = sp_json_loads(lines->items[i]);

		if (sp_err())
			return NULL;

		if (!spv_is_dict(raw))
			return static_cast<struct replay_backend*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
					type_name(raw)));

		kind = spv_as_str(spv_get(raw, "kind"));

		if (sp_streq(kind, "header")) {
			self->model = spv_truthy(spv_get(raw, "model"))
				      ? spv_to_str(spv_get(raw, "model")) : "";
			header = raw;
			continue;
		}

		if (sp_streq(kind, "tool_result")) {
			spv_append(self->expected_results, spv_copy(raw));
			continue;
		}

		if (sp_streq(kind, "raw_turn")) {
			struct raw_turn *turn = raw_turn_from_val(raw);

			if (!turn)
				return NULL;

			sp_vec_push(self->raw_turns, turn);
			continue;
		}

		/*
		 * The chat front end records each turn's terminal reason beside
		 * the turns. It is a marker for a reader, not a turn: skipped
		 * here it leaves the replayed sequence exactly what the model
		 * said.
		 */

		if (sp_streq(kind, "turn_end"))
			continue;

		{
			struct model_turn *turn = turn_from_val(raw);

			if (!turn)
				return NULL;

			sp_vec_push(self->turns, turn);
		}
	}

	/*
	 * Validated at open, before any provider is touched: the replay must
	 * run under the window, the reply cap and the thinking profile the
	 * recording was made with.
	 */

	self->conditions = header_conditions(header);

	if (!self->conditions)
		return NULL;

	self->comparison = result_comparison_new(self->expected_results, self->result_key);

	if (spv_truthy(conditions) && apply_restated(self, conditions) < 0)
		return NULL;

	backend->self = self;
	backend->kind = "replay_backend";
	backend->complete = replay_complete;
	backend->complete_messages = replay_complete_messages;
	backend->discover_model_name = replay_discover;
	backend->attr = replay_attr;
	self->backend = backend;

	return self;
}

/**
 * @brief The replay backend behind a model backend, if it is one.
 *
 * @param backend  Any model backend, NULL included.
 * @return The replay backend, or NULL when backend is something else.
 */

struct replay_backend *replay_backend_cast(struct model_backend *backend)
{
	if (!backend || !sp_streq(backend->kind, "replay_backend"))
		return NULL;

	return static_cast<struct replay_backend*>(backend->self);
}

/**
 * @brief The context window the recording was made with.
 *
 * @param self  The replay backend.
 * @return An int, or NULL when the recording states no conditions.
 */

sp_val *replay_backend_context_window(const struct replay_backend *self)
{
	return spv_get(self->conditions, SESSION_REPLAY_CONTEXT_WINDOW_FIELD);
}

/**
 * @brief The per-response cap the recording was made with.
 *
 * @param self  The replay backend.
 * @return An int, or NULL when the recording states no conditions.
 */

sp_val *replay_backend_response_cap(const struct replay_backend *self)
{
	return spv_get(self->conditions, SESSION_REPLAY_RESPONSE_CAP_FIELD);
}

/**
 * @brief The recording's thinking profile and budget as a thinking policy.
 *
 * @param self  The replay backend.
 * @return The policy, or NULL when the recording states no conditions.
 */

struct thinking_policy *replay_backend_thinking(const struct replay_backend *self)
{
	const sp_val *profile = spv_get(self->conditions, SESSION_REPLAY_THINKING_PROFILE_FIELD);

	if (!profile)
		return NULL;

	return thinking_policy_new(spv_as_str(profile),
				   spv_get(self->conditions, SESSION_REPLAY_THINKING_BUDGET_FIELD));
}

/**
 * @brief The description of the recording's thinking policy.
 *
 * @param self  The replay backend.
 * @return The label, or NULL when the recording states no conditions.
 */

const char *replay_backend_thinking_label(const struct replay_backend *self)
{
	struct thinking_policy *policy = replay_backend_thinking(self);

	return policy ? thinking_policy_describe(policy) : NULL;
}

/**
 * @brief Sets the runtime's planning window from the recording.
 *
 * The planning window, its stated source and SPEAR_CTX are set from the
 * recorded context window. The per-call cap is not applied here: the core
 * reads it off this backend, so the process-wide default is left alone.
 *
 * @param self  The replay backend.
 * @return false when the recording states no conditions, and nothing is changed.
 */

bool replay_backend_apply_runtime_conditions(struct replay_backend *self)
{
	int64_t window;

	if (!spv_len(self->conditions))
		return false;

	window = spv_get_int(self->conditions, SESSION_REPLAY_CONTEXT_WINDOW_FIELD, 0);
	model_io_set_ctx_limit(window);
	model_io_set_ctx_source(sp_cat("replay ", sp_path_basename(self->path), NULL));
	sp_env_set("SPEAR_CTX", sp_int_str(window));

	return true;
}

/**
 * @brief The model the recording was made with.
 *
 * @param self  The replay backend.
 * @return The recorded name, or "replay" when the header states none.
 */

const char *replay_backend_discover_model_name(const struct replay_backend *self)
{
	return sp_empty(self->model) ? "replay" : self->model;
}

/**
 * @brief The result divergences seen so far, first one first.
 *
 * @param self  The replay backend.
 * @return The comparison's list of evidence dicts.
 */

sp_val *replay_backend_divergences(const struct replay_backend *self)
{
	return self->comparison->divergences;
}

/**
 * @brief What the result comparison has to say, once the replay is over.
 *
 * @param self  The replay backend.
 * @return The report of result_comparison_report().
 */

sp_val *replay_backend_result_report(const struct replay_backend *self)
{
	return result_comparison_report(self->comparison);
}

/**
 * @brief Tells whether every recorded turn was handed back.
 *
 * @param self  The replay backend.
 * @return true once the turns are spent.
 */

bool replay_backend_exhausted(const struct replay_backend *self)
{
	return self->index >= (int64_t)self->turns->len;
}

/**
 * @brief Tells whether every recorded raw turn was handed back.
 *
 * @param self  The replay backend.
 * @return true once the raw turns are spent.
 */

bool replay_backend_raw_exhausted(const struct replay_backend *self)
{
	return self->raw_index >= (int64_t)self->raw_turns->len;
}

/**
 * @brief Hands back the next recorded turn.
 *
 * Once the recording is spent the turn is SESSION_REPLAY_EXHAUSTED_TEXT with
 * no tool call, ending the turn.
 *
 * @param self          The replay backend.
 * @param system        Ignored.
 * @param conversation  The conversation (struct conversation_message *); only counted.
 * @param tools         Ignored.
 * @param use_tools     Noted, not consulted.
 * @param on_token      Called once when the turn has text; may be NULL.
 * @param on_token_ctx  Passed to on_token.
 * @return The turn.
 */

struct model_turn *replay_backend_complete(struct replay_backend *self, const char *system,
					   const struct sp_vec *conversation,
					   const struct sp_vec *tools, bool use_tools,
					   void (*on_token)(void *ctx), void *on_token_ctx)
{
	struct model_turn *turn;

	spv_append(self->calls, spv_dict_of("use_tools", spv_bool(use_tools),
					    "messages",
					    spv_int(conversation ? (int64_t)conversation->len : 0),
					    NULL));

	if (replay_backend_exhausted(self))
		return model_turn_new(SESSION_REPLAY_EXHAUSTED_TEXT, NULL, STOP_REASON_END_TURN,
				      NULL, NULL);

	turn = static_cast<struct model_turn*>(self->turns->items[self->index]);
	self->index += 1;

	/*
	 * The spinner is fed so a replayed run looks like a run; it keeps the
	 * front end's own code on one path.
	 */

	if (on_token && !sp_empty(turn->text))
		on_token(on_token_ctx);

	return turn;
}

/**
 * @brief Hands back the next recorded raw turn.
 *
 * Once the raw turns are spent the turn is SESSION_REPLAY_EXHAUSTED_TEXT
 * with the finish reason "end_turn".
 *
 * @param self          The replay backend.
 * @param messages      Ignored.
 * @param tools         Ignored.
 * @param max_tokens    Ignored.
 * @param on_token      Called once when the turn has text; may be NULL.
 * @param on_token_ctx  Passed to on_token.
 * @param stop          Ignored.
 * @param stop_ctx      Ignored.
 * @return The turn.
 */

struct raw_turn *replay_backend_complete_messages(struct replay_backend *self,
						  const sp_val *messages, const sp_val *tools,
						  int64_t max_tokens,
						  void (*on_token)(void *ctx),
						  void *on_token_ctx, bool (*stop)(void *ctx),
						  void *stop_ctx)
{
	struct raw_turn *turn;

	if (replay_backend_raw_exhausted(self))
		return raw_turn_new(SESSION_REPLAY_EXHAUSTED_TEXT, NULL, "end_turn", NULL, NULL,
				    NULL, NULL);

	turn = static_cast<struct raw_turn*>(self->raw_turns->items[self->raw_index]);
	self->raw_index += 1;

	if (on_token && !sp_empty(turn->text))
		on_token(on_token_ctx);

	return turn;
}

/**
 * @brief Refuses a coding replay whose recording states no conditions.
 *
 * The error names the fix: restating the conditions, or replaying the
 * recording as a non-coding session. There is no implied fallback window.
 *
 * @param backend  The replay backend that was opened.
 * @return Always -1, with the error pending.
 * @exception ReplayConditionsError always.
 */

int session_replay_refuse_without_conditions(const struct replay_backend *backend)
{
	return SP_RAISE_INT(&ReplayConditionsError, "%s states no conditions, so a coding session "
			    "cannot replay it: its context window, per-response cap and thinking "
			    "profile are not known. Re-state them with %s, or replay it as a "
			    "non-coding session", backend->path,
			    SESSION_REPLAY_REPLAY_CONDITIONS_ENV);
}

/**
 * @brief The backend this process should actually use, per the environment.
 *
 * Replay wins over record: asked for both, the intent is to replay. A coding
 * replay whose recording states no conditions is refused here, before any
 * provider is touched; the conditions may be restated in the environment,
 * which never rewrites the recording.
 *
 * @param backend  The live backend; may be NULL when a replay is expected.
 * @param coding   The session runs the agent core.
 * @return A replay backend's or a recording backend's model backend, else
 *         backend itself; test sp_err() when it is NULL.
 * @exception ReplayConditionsError when the replay's conditions are refused.
 * @exception OSError, JSONDecodeError when a recording cannot be opened.
 */

struct model_backend *session_replay_wrap(struct model_backend *backend, bool coding)
{
	const char *replay = sp_strip(sp_env_get(SESSION_REPLAY_REPLAY_ENV, ""));
	const char *record;

	if (!sp_empty(replay)) {
		sp_val *conditions = session_replay_conditions_from_env(NULL);
		struct replay_backend *replayed;

		if (sp_err())
			return NULL;

		replayed = replay_backend_new(replay, conditions);

		if (!replayed)
			return NULL;

		if (coding && !spv_len(replayed->conditions)) {
			session_replay_refuse_without_conditions(replayed);

			return NULL;
		}

		return replayed->backend;
	}

	record = sp_strip(sp_env_get(SESSION_REPLAY_RECORD_ENV, ""));

	if (!sp_empty(record)) {
		struct recording_backend *recording = recording_backend_new(backend, record);

		return recording ? recording->backend : NULL;
	}

	return backend;
}
