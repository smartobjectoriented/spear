/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Transactional, provider-neutral semantic context compaction.
 *
 * The working state remains authoritative. This module derives a validated
 * compact projection from it and lets a summarizer add only non-authoritative
 * conversation continuity. Raw context is replaceable only after validation.
 */

#include <time.h>

#include <client/runtime/compaction.h>
#include <client/context/context_engine.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <common/sp_re.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>

SP_EXC_DEFINE(CompactionError, ValueError);

/** Heading the summary is rendered under in the model's context. */

static const char CONTINUITY_HEADING[] = "\n\n## Conversation continuity\n\n";

/**
 * @brief Reads the monotonic clock.
 *
 * @return Nanoseconds since an arbitrary fixed point.
 */

static int64_t monotonic_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/**
 * @brief Gives the serialized name of a compaction mode.
 *
 * @param mode  Compaction mode.
 * @return "manual" or "automatic".
 */

const char *compaction_mode_str(enum compaction_mode mode)
{
	switch (mode) {
	case COMPACTION_MODE_MANUAL:
		return "manual";
	case COMPACTION_MODE_AUTOMATIC:
		return "automatic";
	default:
		return NULL;
	}
}

/**
 * @brief Reads a compaction mode from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the mode when the name is known.
 * @return true for "manual" and "automatic".
 */

bool compaction_mode_parse(const char *text, enum compaction_mode *out)
{
	if (sp_streq(text, "manual")) {
		*out = COMPACTION_MODE_MANUAL;

		return true;
	}

	if (sp_streq(text, "automatic")) {
		*out = COMPACTION_MODE_AUTOMATIC;

		return true;
	}

	return false;
}

/**
 * @brief Builds an evidence reference.
 *
 * @param reference_id  What is cited.
 * @param kind          "working_state_action" or "compacted_context".
 * @param available     Whether the cited action is still in the state.
 * @return The reference.
 */

static struct evidence_reference *evidence_reference_new(const char *reference_id,
							 const char *kind, bool available)
{
	struct evidence_reference *self = SP_NEW(struct evidence_reference);

	self->reference_id = reference_id;
	self->kind = kind;
	self->available = available;

	return self;
}

/**
 * @brief Gives a reference a key under which equal references collide.
 *
 * @param ref  Reference.
 * @return A string made of its three fields.
 */

static const char *evidence_key(const struct evidence_reference *ref)
{
	return sp_fmt("%s\x1f%s\x1f%d", ref->reference_id, ref->kind, ref->available);
}

/**
 * @brief Collects the keys of a list of references.
 *
 * @param evidence  struct evidence_reference * items.
 * @return The set of their keys.
 */

static struct sp_set *evidence_keys(const struct sp_vec *evidence)
{
	struct sp_set *keys = sp_set_new();
	size_t i;

	for (i = 0; i < evidence->len; i++)
		sp_set_add(keys, evidence_key(SP_VEC_AT(struct evidence_reference, evidence, i)));

	return keys;
}

/**
 * @brief Projects a working state.
 *
 * Every action that did not succeed is kept whatever its age, plus the twelve
 * most recent ones. Every action identifier something still points at
 * survives as an evidence reference.
 *
 * @param state  Working state of the task.
 * @return The projection; NULL with a pending error on failure.
 * @exception CompactionError when there is no working state.
 */

struct structured_compaction_state *structured_compaction_state_from_working_state(
	const struct working_state *state)
{
	struct structured_compaction_state *self;
	struct sp_set *important_ids, *action_refs, *evidence_ids;
	struct sp_vec *important, *unresolved;
	struct sp_strv *open_work, *sorted_ids;
	const struct plan_step *step;
	struct sp_vec *steps;
	size_t i, j, start;

	if (!state)
		return static_cast<struct structured_compaction_state*>(sp_raise(&CompactionError, "structured compaction requires WorkingState"));

	unresolved = working_state_unresolved_failures(state);
	steps = sp_map_values(state->plan_steps);

	/*
	 * Everything that did not succeed is kept whatever its age, plus a
	 * recent tail: an old failure still shapes the task, an old success
	 * rarely does.
	 */

	important = sp_vec_new();
	important_ids = sp_set_new();

	for (i = 0; i < state->actions->len; i++) {
		const struct action_record *action =
			SP_VEC_AT(struct action_record, state->actions, i);

		if (action->status != ACTION_STATUS_SUCCEEDED) {
			sp_vec_push(important, (void *)action);
			sp_set_add(important_ids, action->action_id);
		}
	}

	start = state->actions->len > 12 ? state->actions->len - 12 : 0;

	for (i = start; i < state->actions->len; i++) {
		const struct action_record *action =
			SP_VEC_AT(struct action_record, state->actions, i);

		if (!sp_set_has(important_ids, action->action_id)) {
			sp_vec_push(important, (void *)action);
			sp_set_add(important_ids, action->action_id);
		}
	}

	/*
	 * Every action id something still points at. These survive compaction
	 * even when the action itself is dropped, so no citation is left dangling.
	 */

	action_refs = sp_set_new();
	for (i = 0; i < state->actions->len; i++)
		sp_set_add(action_refs, SP_VEC_AT(struct action_record, state->actions, i)->action_id);

	evidence_ids = sp_set_new();

	for (i = 0; i < steps->len; i++) {
		step = SP_VEC_AT(struct plan_step, steps, i);

		for (j = 0; j < step->evidence_action_ids->len; j++)
			sp_set_add(evidence_ids, step->evidence_action_ids->items[j]);
	}

	for (i = 0; i < state->discoveries->len; i++) {
		const char *id = SP_VEC_AT(struct discovery, state->discoveries, i)->action_id;

		if (!sp_empty(id))
			sp_set_add(evidence_ids, id);
	}

	for (i = 0; i < state->decisions->len; i++) {
		const char *id =
			SP_VEC_AT(struct working_state_decision, state->decisions, i)->action_id;

		if (!sp_empty(id))
			sp_set_add(evidence_ids, id);
	}

	for (i = 0; i < state->verifications->len; i++) {
		const char *id =
			SP_VEC_AT(struct verification_record, state->verifications, i)->action_id;

		if (!sp_empty(id))
			sp_set_add(evidence_ids, id);
	}

	for (i = 0; i < unresolved->len; i++) {
		const char *id = SP_VEC_AT(struct failure_record, unresolved, i)->action_id;

		if (!sp_empty(id))
			sp_set_add(evidence_ids, id);
	}

	/*
	 * What the task still owes, which is what a compacted context most
	 * needs to carry forward.
	 */

	open_work = sp_strv_new();

	for (i = 0; i < steps->len; i++) {
		step = SP_VEC_AT(struct plan_step, steps, i);

		if (step->status == PLAN_STEP_STATUS_PENDING ||
		    step->status == PLAN_STEP_STATUS_ACTIVE ||
		    step->status == PLAN_STEP_STATUS_BLOCKED)
			sp_strv_push(open_work, sp_fmt("plan:%s:%s", step->step_id,
						       plan_step_status_str(step->status)));
	}

	for (i = 0; i < unresolved->len; i++)
		sp_strv_push(open_work, sp_fmt("failure:%s",
					       SP_VEC_AT(struct failure_record, unresolved, i)
						       ->failure_id));

	self = SP_NEW(struct structured_compaction_state);
	self->schema_version = COMPACTION_COMPACTION_SCHEMA_VERSION;
	self->task_id = state->task_id;
	self->objective = state->objective;
	self->user_constraints = sp_strv_copy(state->user_constraints);
	self->acceptance_criteria = sp_strv_copy(state->acceptance_criteria);

	self->plan = sp_vec_new();
	for (i = 0; i < steps->len; i++) {
		struct compact_plan_step *item = SP_NEW(struct compact_plan_step);

		step = SP_VEC_AT(struct plan_step, steps, i);

		item->step_id = step->step_id;
		item->description = step->description;
		item->status = plan_step_status_str(step->status);
		item->evidence_action_ids = sp_strv_copy(step->evidence_action_ids);
		item->dependencies = sp_strv_copy(step->dependencies);
		item->completion_criteria = sp_strv_copy(step->completion_criteria);
		item->requires_evidence = step->requires_evidence;
		sp_vec_push(self->plan, item);
	}

	self->discoveries = spv_list();
	for (i = 0; i < state->discoveries->len; i++) {
		const struct discovery *item = SP_VEC_AT(struct discovery, state->discoveries, i);

		spv_append(self->discoveries,
			   spv_list_of(4, spv_str(item->summary), spv_str(item->file_path),
				       spv_str(item->symbol), spv_str(item->action_id)));
	}

	self->decisions = spv_list();
	for (i = 0; i < state->decisions->len; i++) {
		const struct working_state_decision *item =
			SP_VEC_AT(struct working_state_decision, state->decisions, i);

		spv_append(self->decisions,
			   spv_list_of(3, spv_str(item->summary), spv_str(item->rationale),
				       spv_str(item->action_id)));
	}

	self->important_actions = sp_vec_new();
	for (i = 0; i < important->len; i++) {
		const struct action_record *item = SP_VEC_AT(struct action_record, important, i);
		struct compact_action *action = SP_NEW(struct compact_action);

		action->action_id = item->action_id;
		action->kind = action_kind_str(item->kind);
		action->name = item->name;
		action->status = action_status_str(item->status);
		action->summary = item->summary;
		action->exit_code = item->exit_code;
		sp_vec_push(self->important_actions, action);
	}

	self->unresolved_failures = sp_vec_new();
	for (i = 0; i < unresolved->len; i++) {
		const struct failure_record *item = SP_VEC_AT(struct failure_record, unresolved, i);
		struct compact_failure *failure = SP_NEW(struct compact_failure);

		failure->failure_id = item->failure_id;
		failure->action_id = item->action_id;
		failure->category = item->category;
		failure->summary = item->summary;
		sp_vec_push(self->unresolved_failures, failure);
	}

	self->verifications = sp_vec_new();
	for (i = 0; i < state->verifications->len; i++) {
		const struct verification_record *item =
			SP_VEC_AT(struct verification_record, state->verifications, i);
		struct compact_verification *verification = SP_NEW(struct compact_verification);

		verification->verification_id = item->verification_id;
		verification->kind = item->kind;
		verification->executed = item->executed;
		verification->outcome = verification_outcome_str(item->outcome);
		verification->action_id = item->action_id;
		verification->summary = item->summary;
		verification->category = item->category;
		verification->coverage = item->coverage;
		verification->mutation_generation = item->mutation_generation;
		verification->project_bench = item->project_bench;
		sp_vec_push(self->verifications, verification);
	}

	self->files_read = sp_set_sorted(state->files_read);
	self->files_modified = sp_set_sorted(state->modified_files);
	self->files_created = sp_set_sorted(state->created_files);
	self->files_deleted = sp_set_sorted(state->deleted_files);
	self->open_work = open_work;

	self->evidence = sp_vec_new();
	sorted_ids = sp_set_sorted(evidence_ids);
	for (i = 0; i < sorted_ids->len; i++)
		sp_vec_push(self->evidence,
			    evidence_reference_new(sorted_ids->items[i], "working_state_action",
						   sp_set_has(action_refs, sorted_ids->items[i])));

	self->terminal_status = terminal_status_str(state->terminal_status);

	return self;
}

/**
 * @brief Renders the projection as the dict shown to the model and persisted.
 *
 * Discoveries and decisions are written with named fields.
 *
 * @param self  Projection.
 * @return A dict with one entry per field, in field order.
 */

sp_val *structured_compaction_state_to_val(const struct structured_compaction_state *self)
{
	sp_val *plan = spv_list(), *actions = spv_list(), *failures = spv_list();
	sp_val *verifications = spv_list(), *evidence = spv_list();
	sp_val *discoveries = spv_list(), *decisions = spv_list(), *item;
	size_t i;

	for (i = 0; i < self->plan->len; i++) {
		const struct compact_plan_step *step =
			SP_VEC_AT(struct compact_plan_step, self->plan, i);

		spv_append(plan, spv_dict_of(
			"step_id", spv_str(step->step_id),
			"description", spv_str(step->description),
			"status", spv_str(step->status),
			"evidence_action_ids", spv_from_strv(step->evidence_action_ids),
			"dependencies", spv_from_strv(step->dependencies),
			"completion_criteria", spv_from_strv(step->completion_criteria),
			"requires_evidence", spv_bool(step->requires_evidence), NULL));
	}

	/*
	 * These two are stored as positional tuples but shown to the model as
	 * named fields, so it can read them without knowing the order.
	 */

	SPV_LIST_FOREACH(self->discoveries, item)
		spv_append(discoveries, spv_dict_of(
			"summary", spv_at(item, 0), "file_path", spv_at(item, 1),
			"symbol", spv_at(item, 2), "action_id", spv_at(item, 3), NULL));

	SPV_LIST_FOREACH(self->decisions, item)
		spv_append(decisions, spv_dict_of(
			"summary", spv_at(item, 0), "rationale", spv_at(item, 1),
			"action_id", spv_at(item, 2), NULL));

	for (i = 0; i < self->important_actions->len; i++) {
		const struct compact_action *action =
			SP_VEC_AT(struct compact_action, self->important_actions, i);

		spv_append(actions, spv_dict_of(
			"action_id", spv_str(action->action_id), "kind", spv_str(action->kind),
			"name", spv_str(action->name), "status", spv_str(action->status),
			"summary", spv_str(action->summary), "exit_code", action->exit_code, NULL));
	}

	for (i = 0; i < self->unresolved_failures->len; i++) {
		const struct compact_failure *failure =
			SP_VEC_AT(struct compact_failure, self->unresolved_failures, i);

		spv_append(failures, spv_dict_of(
			"failure_id", spv_str(failure->failure_id),
			"action_id", spv_str(failure->action_id),
			"category", spv_str(failure->category),
			"summary", spv_str(failure->summary), NULL));
	}

	for (i = 0; i < self->verifications->len; i++) {
		const struct compact_verification *v =
			SP_VEC_AT(struct compact_verification, self->verifications, i);

		spv_append(verifications, spv_dict_of(
			"verification_id", spv_str(v->verification_id), "kind", spv_str(v->kind),
			"executed", spv_bool(v->executed), "outcome", spv_str(v->outcome),
			"action_id", spv_str(v->action_id), "summary", spv_str(v->summary),
			"category", spv_str(v->category), "coverage", spv_str(v->coverage),
			"mutation_generation", spv_int(v->mutation_generation),
			"project_bench", spv_bool(v->project_bench), NULL));
	}

	for (i = 0; i < self->evidence->len; i++) {
		const struct evidence_reference *ref =
			SP_VEC_AT(struct evidence_reference, self->evidence, i);

		spv_append(evidence, spv_dict_of(
			"reference_id", spv_str(ref->reference_id), "kind", spv_str(ref->kind),
			"available", spv_bool(ref->available), NULL));
	}

	return spv_dict_of(
		"schema_version", spv_int(self->schema_version),
		"task_id", spv_str(self->task_id),
		"objective", spv_str(self->objective),
		"user_constraints", spv_from_strv(self->user_constraints),
		"acceptance_criteria", spv_from_strv(self->acceptance_criteria),
		"plan", plan,
		"discoveries", discoveries,
		"decisions", decisions,
		"important_actions", actions,
		"unresolved_failures", failures,
		"verifications", verifications,
		"files_read", spv_from_strv(self->files_read),
		"files_modified", spv_from_strv(self->files_modified),
		"files_created", spv_from_strv(self->files_created),
		"files_deleted", spv_from_strv(self->files_deleted),
		"open_work", spv_from_strv(self->open_work),
		"evidence", evidence,
		"terminal_status", spv_str(self->terminal_status), NULL);
}

/**
 * @brief Reads a required text field of a claimed projection.
 *
 * @param raw          Dict read.
 * @param key          Field name.
 * @param allow_empty  Whether "" is accepted.
 * @return The text; NULL with a pending error.
 * @exception CompactionError when the field is not (non-empty) text.
 */

static const char *field_text(const sp_val *raw, const char *key, bool allow_empty)
{
	const sp_val *value = spv_get(raw, key);

	if (!spv_is_str(value) || (!allow_empty && sp_empty(spv_as_str(value))))
		return static_cast<const char*>(sp_raise(&CompactionError, "%s must be text", key));

	return spv_as_str(value);
}

/**
 * @brief Reads an optional text field of a claimed projection.
 *
 * @param raw  Dict read.
 * @param key  Field name.
 * @param out  Receives the text, NULL for null or absent.
 * @return 0, or -1 with a pending error.
 * @exception CompactionError when the field is neither text nor null.
 */

static int field_optional_text(const sp_val *raw, const char *key, const char **out)
{
	const sp_val *value = spv_get(raw, key);

	if (value && !spv_is_str(value))
		return SP_RAISE_INT(&CompactionError, "%s must be text or null", key);

	*out = value ? spv_as_str(value) : NULL;

	return 0;
}

/**
 * @brief Reads an optional integer field of a claimed projection.
 *
 * A boolean is refused although it compares as a number.
 *
 * @param raw  Dict read.
 * @param key  Field name.
 * @param out  Receives the int value, NULL for null or absent.
 * @return 0, or -1 with a pending error.
 * @exception CompactionError when the field is neither an integer nor null.
 */

static int field_optional_int(const sp_val *raw, const char *key, sp_val **out)
{
	sp_val *value = spv_get(raw, key);

	if (value && !spv_is_int(value))
		return SP_RAISE_INT(&CompactionError, "%s must be an integer or null", key);

	*out = value;

	return 0;
}

/**
 * @brief Reads a boolean field of a claimed projection.
 *
 * @param raw  Dict read.
 * @param key  Field name.
 * @param out  Receives the boolean.
 * @return 0, or -1 with a pending error.
 * @exception CompactionError when the field is not a boolean.
 */

static int field_bool(const sp_val *raw, const char *key, bool *out)
{
	const sp_val *value = spv_get(raw, key);

	if (!spv_is_bool(value))
		return SP_RAISE_INT(&CompactionError, "%s must be boolean", key);

	*out = spv_truthy(value);

	return 0;
}

/**
 * @brief Reads a field that must be a list of dicts.
 *
 * @param raw  Dict read.
 * @param key  Field name.
 * @return The list; NULL with a pending error.
 * @exception CompactionError when the field is not a list of objects.
 */

static sp_val *field_objects(const sp_val *raw, const char *key)
{
	sp_val *value = spv_get(raw, key), *item;

	if (!spv_is_list(value))
		return static_cast<sp_val*>(sp_raise(&CompactionError, "%s must be an array of objects", key));

	SPV_LIST_FOREACH(value, item)
		if (!spv_is_dict(item))
			return static_cast<sp_val*>(sp_raise(&CompactionError, "%s must be an array of objects", key));

	return value;
}

/**
 * @brief Reads a field that must be a list of texts.
 *
 * @param raw  Dict read.
 * @param key  Field name.
 * @return The texts; NULL with a pending error.
 * @exception CompactionError when the field is not a list of text.
 */

static struct sp_strv *field_text_tuple(const sp_val *raw, const char *key)
{
	sp_val *value = spv_get(raw, key), *item;

	if (!spv_is_list(value))
		return static_cast<struct sp_strv*>(sp_raise(&CompactionError, "%s must be an array of text", key));

	SPV_LIST_FOREACH(value, item)
		if (!spv_is_str(item))
			return static_cast<struct sp_strv*>(sp_raise(&CompactionError, "%s must be an array of text", key));

	return spv_to_strv(value);
}

/**
 * @brief Names the type of a decoded JSON value in the wording of type errors.
 *
 * @param v  Any decoded value.
 * @return The type name, e.g. "NoneType" or "dict".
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
	default:
		return "object";
	}
}

/**
 * @brief Converts a claimed value to an integer as an int() conversion does.
 *
 * A number is truncated, a string is parsed as a decimal integer.
 *
 * @param v    Value to convert.
 * @param out  Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a string does not hold an integer.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int to_int(const sp_val *v, int64_t *out)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_int(v, 0);

		return 0;
	case SPV_STR:
		if (sp_parse_int(spv_as_str(v), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(v)));
	default:
		return SP_RAISE_INT(&TypeError,
				    "int() argument must be a string, a bytes-like object or a "
				    "real number, not '%s'", type_name(v));
	}
}

/**
 * @brief Reads a text field with a default, writing any other value as text.
 *
 * @param raw   Dict read.
 * @param key   Field name.
 * @param dflt  Text when the field is absent.
 * @return The text.
 */

static const char *field_str_or(const sp_val *raw, const char *key, const char *dflt)
{
	return spv_has(raw, key) ? spv_to_str(spv_get(raw, key)) : dflt;
}

/**
 * @brief Reads every field of a claimed projection whose version was checked.
 *
 * @param raw  Dict claimed.
 * @return The projection; NULL with a pending error.
 * @exception CompactionError when a field is missing or of the wrong type.
 * @exception TypeError, ValueError when a mutation generation is not a number.
 */

static struct structured_compaction_state *read_projection(const sp_val *raw)
{
	struct structured_compaction_state *self = SP_NEW(struct structured_compaction_state);
	sp_val *items, *item;

	self->schema_version = COMPACTION_COMPACTION_SCHEMA_VERSION;

	if (!(self->task_id = field_text(raw, "task_id", false)) ||
	    !(self->objective = field_text(raw, "objective", true)) ||
	    !(self->user_constraints = field_text_tuple(raw, "user_constraints")) ||
	    !(self->acceptance_criteria = field_text_tuple(raw, "acceptance_criteria")))
		return NULL;

	if (!(items = field_objects(raw, "plan")))
		return NULL;

	self->plan = sp_vec_new();
	SPV_LIST_FOREACH(items, item) {
		struct compact_plan_step *step = SP_NEW(struct compact_plan_step);

		if (!(step->step_id = field_text(item, "step_id", false)) ||
		    !(step->description = field_text(item, "description", false)) ||
		    !(step->status = field_text(item, "status", false)) ||
		    !(step->evidence_action_ids = field_text_tuple(item, "evidence_action_ids")) ||
		    !(step->dependencies = field_text_tuple(item, "dependencies")) ||
		    !(step->completion_criteria = field_text_tuple(item, "completion_criteria")))
			return NULL;

		step->requires_evidence = spv_truthy(spv_get(item, "requires_evidence"));
		sp_vec_push(self->plan, step);
	}

	if (!(items = field_objects(raw, "discoveries")))
		return NULL;

	self->discoveries = spv_list();
	SPV_LIST_FOREACH(items, item) {
		const char *summary, *file_path, *symbol, *action_id;

		if (!(summary = field_text(item, "summary", false)) ||
		    field_optional_text(item, "file_path", &file_path) < 0 ||
		    field_optional_text(item, "symbol", &symbol) < 0 ||
		    field_optional_text(item, "action_id", &action_id) < 0)
			return NULL;

		spv_append(self->discoveries, spv_list_of(4, spv_str(summary), spv_str(file_path),
							  spv_str(symbol), spv_str(action_id)));
	}

	if (!(items = field_objects(raw, "decisions")))
		return NULL;

	self->decisions = spv_list();
	SPV_LIST_FOREACH(items, item) {
		const char *summary, *rationale, *action_id;

		if (!(summary = field_text(item, "summary", false)) ||
		    field_optional_text(item, "rationale", &rationale) < 0 ||
		    field_optional_text(item, "action_id", &action_id) < 0)
			return NULL;

		spv_append(self->decisions, spv_list_of(3, spv_str(summary), spv_str(rationale),
							spv_str(action_id)));
	}

	if (!(items = field_objects(raw, "important_actions")))
		return NULL;

	self->important_actions = sp_vec_new();
	SPV_LIST_FOREACH(items, item) {
		struct compact_action *action = SP_NEW(struct compact_action);

		if (!(action->action_id = field_text(item, "action_id", false)) ||
		    !(action->kind = field_text(item, "kind", false)) ||
		    !(action->name = field_text(item, "name", false)) ||
		    !(action->status = field_text(item, "status", false)) ||
		    field_optional_text(item, "summary", &action->summary) < 0 ||
		    field_optional_int(item, "exit_code", &action->exit_code) < 0)
			return NULL;

		sp_vec_push(self->important_actions, action);
	}

	if (!(items = field_objects(raw, "unresolved_failures")))
		return NULL;

	self->unresolved_failures = sp_vec_new();
	SPV_LIST_FOREACH(items, item) {
		struct compact_failure *failure = SP_NEW(struct compact_failure);

		if (!(failure->failure_id = field_text(item, "failure_id", false)) ||
		    field_optional_text(item, "action_id", &failure->action_id) < 0 ||
		    !(failure->category = field_text(item, "category", false)) ||
		    !(failure->summary = field_text(item, "summary", false)))
			return NULL;

		sp_vec_push(self->unresolved_failures, failure);
	}

	if (!(items = field_objects(raw, "verifications")))
		return NULL;

	self->verifications = sp_vec_new();
	SPV_LIST_FOREACH(items, item) {
		struct compact_verification *v = SP_NEW(struct compact_verification);

		if (!(v->verification_id = field_text(item, "verification_id", false)) ||
		    !(v->kind = field_text(item, "kind", false)) ||
		    field_bool(item, "executed", &v->executed) < 0 ||
		    !(v->outcome = field_text(item, "outcome", false)) ||
		    field_optional_text(item, "action_id", &v->action_id) < 0 ||
		    field_optional_text(item, "summary", &v->summary) < 0)
			return NULL;

		v->category = field_str_or(item, "category", "unknown");
		v->coverage = field_str_or(item, "coverage", "unknown");

		if (!spv_has(item, "mutation_generation"))
			v->mutation_generation = 0;
		else if (to_int(spv_get(item, "mutation_generation"), &v->mutation_generation) < 0)
			return NULL;

		v->project_bench = spv_truthy(spv_get(item, "project_bench"));
		sp_vec_push(self->verifications, v);
	}

	if (!(self->files_read = field_text_tuple(raw, "files_read")) ||
	    !(self->files_modified = field_text_tuple(raw, "files_modified")) ||
	    !(self->files_created = field_text_tuple(raw, "files_created")) ||
	    !(self->files_deleted = field_text_tuple(raw, "files_deleted")) ||
	    !(self->open_work = field_text_tuple(raw, "open_work")))
		return NULL;

	if (!(items = field_objects(raw, "evidence")))
		return NULL;

	self->evidence = sp_vec_new();
	SPV_LIST_FOREACH(items, item) {
		const char *reference_id, *kind;
		bool available;

		if (!(reference_id = field_text(item, "reference_id", false)) ||
		    !(kind = field_text(item, "kind", false)) ||
		    field_bool(item, "available", &available) < 0)
			return NULL;

		sp_vec_push(self->evidence, evidence_reference_new(reference_id, kind, available));
	}

	if (!(self->terminal_status = field_text(raw, "terminal_status", false)))
		return NULL;

	return self;
}

/**
 * @brief Reads back a projection a model claimed or a session stored.
 *
 * Every field is re-typed, not trusted.
 *
 * @param raw  Dict written by structured_compaction_state_to_val().
 * @return The projection; NULL with a pending error on failure.
 * @exception CompactionError when raw is not a dict, the schema version is
 *            another one, or a field is missing or of the wrong type.
 * @exception ValueError when a verification's mutation generation is not a number.
 */

struct structured_compaction_state *structured_compaction_state_from_val(const sp_val *raw)
{
	struct structured_compaction_state *self;

	if (!spv_is_dict(raw))
		return static_cast<struct structured_compaction_state*>(sp_raise(&CompactionError, "structured_state must be an object"));

	if (!spv_eq(spv_get(raw, "schema_version"), spv_int(COMPACTION_COMPACTION_SCHEMA_VERSION)))
		return static_cast<struct structured_compaction_state*>(sp_raise(&CompactionError, "unsupported structured compaction schema"));

	self = read_projection(raw);

	if (!self && (sp_err_is(&KeyError) || sp_err_is(&TypeError)))
		return static_cast<struct structured_compaction_state*>(sp_raise(&CompactionError, "malformed structured_state: %s", sp_err_msg()));

	return self;
}

/**
 * @brief Creates a conversation summary.
 *
 * @param generation       Number of compactions it stands for.
 * @param content          Narrative text.
 * @param token_estimate   Estimated cost of the text in the context.
 * @param summary_derived  Callers without a preference pass true.
 * @return The summary.
 */

struct conversation_summary *conversation_summary_new(int64_t generation, const char *content,
						       int64_t token_estimate,
						       bool summary_derived)
{
	struct conversation_summary *self = SP_NEW(struct conversation_summary);

	self->generation = generation;
	self->content = content;
	self->token_estimate = token_estimate;
	self->summary_derived = summary_derived;

	return self;
}

/**
 * @brief Creates a compaction artifact.
 *
 * @param structured_state         Validated projection.
 * @param conversation_summary     Narrative continuity.
 * @param compacted_item_ids       Identifiers of the context items replaced.
 * @param messages_compacted       Conversation items replaced by this pass.
 * @param tool_evidence_compacted  Tool evidence items replaced by this pass.
 * @param tokens_before            Estimated context size before.
 * @param tokens_after             Estimated context size after.
 * @param trigger_reason           Why the pass ran.
 * @param retries                  Attempts that failed before this one.
 * @return The artifact.
 */

struct compaction_artifact *compaction_artifact_new(
	struct structured_compaction_state *structured_state,
	struct conversation_summary *conversation_summary, struct sp_set *compacted_item_ids,
	int64_t messages_compacted, int64_t tool_evidence_compacted, int64_t tokens_before,
	int64_t tokens_after, const char *trigger_reason, int64_t retries)
{
	struct compaction_artifact *self = SP_NEW(struct compaction_artifact);

	self->structured_state = structured_state;
	self->conversation_summary = conversation_summary;
	self->compacted_item_ids = compacted_item_ids;
	self->messages_compacted = messages_compacted;
	self->tool_evidence_compacted = tool_evidence_compacted;
	self->tokens_before = tokens_before;
	self->tokens_after = tokens_after;
	self->trigger_reason = trigger_reason;
	self->retries = retries;

	return self;
}

/**
 * @brief Builds the context item that carries the summary.
 *
 * @param self  Artifact.
 * @return A protected conversation-summary item named after the task.
 */

struct context_item *compaction_artifact_summary_context_item(
	const struct compaction_artifact *self)
{
	struct context_item *item = context_item_new();

	item->item_id = sp_fmt("compaction-summary:%s", self->structured_state->task_id);
	item->layer = CONTEXT_LAYER_CONVERSATION_SUMMARY;
	item->source = "semantic_compaction";
	item->content = sp_cat(CONTINUITY_HEADING, self->conversation_summary->content, NULL);
	item->priority = 80;
	item->freshness = FRESHNESS_RECENT;
	item->protected_ = true;
	item->token_estimate = spv_int(self->conversation_summary->token_estimate);
	item->inclusion_reason = "validated compacted conversational continuity";

	return item;
}

/**
 * @brief Builds the outcome of a compaction request.
 *
 * @param attempted       Whether the policy triggered.
 * @param succeeded       Whether an artifact validated.
 * @param artifact        The artifact; NULL unless succeeded.
 * @param error_category  Error type name; NULL unless failed.
 * @param error_summary   Error text; NULL unless failed.
 * @param retries         Attempts that failed.
 * @return The result.
 */

static struct compaction_result *compaction_result_new(bool attempted, bool succeeded,
						       struct compaction_artifact *artifact,
						       const char *error_category,
						       const char *error_summary, int64_t retries)
{
	struct compaction_result *self = SP_NEW(struct compaction_result);

	self->attempted = attempted;
	self->succeeded = succeeded;
	self->artifact = artifact;
	self->error_category = error_category;
	self->error_summary = error_summary;
	self->retries = retries;

	return self;
}

/**
 * @brief Creates a validated policy.
 *
 * @param init  Values to copy, every field as given; NULL means
 *              COMPACTION_POLICY_DEFAULT.
 * @return The policy; NULL with a pending error on failure.
 * @exception CompactionError when the threshold is outside (0, 1], a count is
 *            negative, or max_summary_chars is not positive.
 */

struct compaction_policy *compaction_policy_new(const struct compaction_policy *init)
{
	static const struct compaction_policy defaults = COMPACTION_POLICY_DEFAULT;
	struct compaction_policy *self = SP_NEW(struct compaction_policy);

	*self = init ? *init : defaults;

	if (!(0 < self->pressure_threshold && self->pressure_threshold <= 1))
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError, "pressure threshold must be in (0, 1]"));

	if (self->recent_tail_groups < 0)
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError, "recent_tail_groups must be non-negative"));

	if (self->minimum_compactable_tokens < 0)
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError,
				"minimum_compactable_tokens must be non-negative"));

	if (self->max_summary_chars < 0)
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError, "max_summary_chars must be non-negative"));

	if (self->max_retries < 0)
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError, "max_retries must be non-negative"));

	if (self->max_summary_chars < 1)
		return static_cast<struct compaction_policy*>(sp_raise(&CompactionError, "max_summary_chars must be positive"));

	return self;
}

/**
 * @brief Tells whether to compact now.
 *
 * In manual mode anything eligible triggers. Otherwise the pressure ratio and
 * the size floor both have to be met; without any input budget the floor
 * alone decides.
 *
 * @param self              Policy.
 * @param raw_tokens        Estimated size of the request.
 * @param available_tokens  Input budget of the request.
 * @param eligible_tokens   Estimated size of what could be compacted.
 * @return true when a compaction should run.
 */

bool compaction_policy_triggered(const struct compaction_policy *self, int64_t raw_tokens,
				 int64_t available_tokens, int64_t eligible_tokens)
{
	if (self->mode == COMPACTION_MODE_MANUAL)
		return eligible_tokens > 0;

	/*
	 * No budget at all means the pressure ratio is undefined, so the size
	 * floor alone decides.
	 */

	if (available_tokens <= 0)
		return eligible_tokens >= self->minimum_compactable_tokens;

	return (double)raw_tokens / (double)available_tokens >= self->pressure_threshold &&
	       eligible_tokens >= self->minimum_compactable_tokens;
}

/**
 * @brief Creates a compaction request.
 *
 * @param working_state      Authoritative state of the task.
 * @param context_request    Context to relieve.
 * @param existing_artifact  Artifact of the previous pass; may be NULL.
 * @param trigger_reason     Why; NULL means "context_pressure".
 * @return The request.
 */

struct compaction_request *compaction_request_new(struct working_state *working_state,
						  struct context_request *context_request,
						  struct compaction_artifact *existing_artifact,
						  const char *trigger_reason)
{
	struct compaction_request *self = SP_NEW(struct compaction_request);

	self->working_state = working_state;
	self->context_request = context_request;
	self->existing_artifact = existing_artifact;
	self->trigger_reason = trigger_reason ? trigger_reason : "context_pressure";

	return self;
}

/**
 * @brief The extractive summarizer holds no state; the member gives it a size.
 */

struct extractive_summarizer {
	char unused;
};

/**
 * @brief Creates the extractive summarizer.
 *
 * @return The summarizer; it holds no state.
 */

struct extractive_summarizer *extractive_summarizer_new(void)
{
	return SP_NEW(struct extractive_summarizer);
}

/**
 * @brief Keeps the tail of the previous summary followed by the older context.
 *
 * @param self               Summarizer.
 * @param structured_state   Projection; not used.
 * @param existing_summary   Previous summary; may be NULL.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Characters to keep, counted from the end.
 * @return A JSON object with the "narrative_summary".
 */

char *extractive_summarizer_summarize(struct extractive_summarizer *self,
				      const struct structured_compaction_state *structured_state,
				      const char *existing_summary, const char *source_text,
				      int64_t max_summary_chars)
{
	struct sp_strv *parts = sp_strv_new();
	int64_t length;
	char *text;

	/*
	 * The tail is kept rather than the head: the most recent exchanges are
	 * the ones continuity depends on. A bound of zero slices nothing off.
	 */

	if (!sp_empty(existing_summary))
		sp_strv_push(parts, existing_summary);

	if (!sp_empty(source_text))
		sp_strv_push(parts, source_text);

	text = sp_join("\n", parts);
	length = (int64_t)sp_cplen(text);

	if (length > max_summary_chars && max_summary_chars > 0)
		text = sp_cpslice(text, length - max_summary_chars, length);

	return sp_json_dumps_ex(spv_dict_of("narrative_summary", spv_str(text), NULL),
				SP_JSON_UNICODE, -1);
}

/**
 * @brief Summarizer entry of the contract for the extractive summarizer.
 *
 * @param self               struct extractive_summarizer *.
 * @param structured_state   Projection.
 * @param existing_summary   Previous summary.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Characters to keep.
 * @return As extractive_summarizer_summarize().
 */

static char *extractive_entry(void *self, const struct structured_compaction_state *structured_state,
			      const char *existing_summary, const char *source_text,
			      int64_t max_summary_chars)
{
	return extractive_summarizer_summarize(static_cast<struct extractive_summarizer*>(self), structured_state, existing_summary,
					       source_text, max_summary_chars);
}

/**
 * @brief Presents the extractive summarizer through the summarizer contract.
 *
 * @param self  Summarizer.
 * @return The contract bound to it.
 */

struct conversation_summarizer *extractive_summarizer_as_conversation_summarizer(
	struct extractive_summarizer *self)
{
	struct conversation_summarizer *contract = SP_NEW(struct conversation_summarizer);

	contract->self = self;
	contract->summarize = extractive_entry;

	return contract;
}

/**
 * @brief Creates a model-backed summarizer.
 *
 * @param backend         Backend to call.
 * @param trace           Where the model call is traced; may be NULL.
 * @param provider        Provider name; NULL takes the backend's type name.
 * @param model           Model name; NULL takes the backend's own, if any.
 * @param budget_manager  Budget the call is charged to; may be NULL.
 * @return The summarizer.
 */

struct model_backend_summarizer *model_backend_summarizer_new(
	struct model_backend *backend, struct trace_emitter *trace, const char *provider,
	const char *model, struct budget_manager *budget_manager)
{
	struct model_backend_summarizer *self = SP_NEW(struct model_backend_summarizer);
	const sp_val *own_model = model_backend_attr(backend, "model");

	self->backend = backend;
	self->trace = trace;
	self->provider = sp_or(provider, backend ? backend->kind : NULL);
	self->model = sp_or(model, own_model ? spv_to_str(own_model) : NULL);
	self->budget_manager = budget_manager;

	return self;
}

/**
 * @brief The first of the given usage counters the provider reported.
 *
 * Each provider spells its counters its own way.
 *
 * @param usage  Dict of counters, or NULL.
 * @param first  Preferred name.
 * @param other  Alternative name.
 * @return The count, an int that is not a bool; NULL when neither is there.
 */

static sp_val *usage_token(const sp_val *usage, const char *first, const char *other)
{
	sp_val *value = spv_get(usage, first);

	if (spv_is_int(value))
		return value;

	value = spv_get(usage, other);

	return spv_is_int(value) ? value : NULL;
}

/**
 * @brief Charges the summarizer call and runs it.
 *
 * Compaction is auxiliary work, budgeted apart from the agent's own model
 * calls so it cannot consume the task's turns.
 *
 * @param self    Summarizer.
 * @param prompt  Request text.
 * @return The turn; NULL with a pending error.
 */

static struct model_turn *summarizer_call(struct model_backend_summarizer *self,
					  const char *prompt)
{
	struct conversation_message *message;
	struct sp_vec *conversation;

	if (self->budget_manager &&
	    budget_manager_consume(self->budget_manager, BUDGET_KIND_AUXILIARY_MODEL_CALLS, 1,
				   false) < 0)
		return NULL;

	message = conversation_message_of("user", NULL, text_block_new(prompt), NULL);
	if (!message)
		return NULL;

	conversation = sp_vec_new();
	sp_vec_push(conversation, message);

	return model_backend_complete(self->backend,
				      "You compact agent context. Never emit hidden reasoning "
				      "or chain-of-thought.",
				      conversation, sp_vec_new(), false, NULL, NULL);
}

/**
 * @brief Asks the model to narrate the older context against the facts.
 *
 * The call is auxiliary work: it is charged as an auxiliary model call, then
 * for its tokens, and traced as a model call without tools.
 *
 * @param self               Summarizer.
 * @param structured_state   Authoritative facts put in the prompt.
 * @param existing_summary   Previous summary; may be NULL.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Length the model is asked to stay under.
 * @return The model's raw answer; NULL with a pending error on failure.
 * @exception CompactionError when the model turn ends in an error.
 * @exception BudgetExceeded when the budget cannot cover the call.
 * @exception Exception whatever the backend raises, passed on unchanged.
 */

char *model_backend_summarizer_summarize(
	struct model_backend_summarizer *self,
	const struct structured_compaction_state *structured_state, const char *existing_summary,
	const char *source_text, int64_t max_summary_chars)
{
	struct trace_span *span = NULL;
	sp_val *input_tokens, *output_tokens;
	struct trace_fields fields;
	struct model_turn *turn;
	const char *facts;
	char *prompt;

	/*
	 * The authoritative facts go in the prompt so the summary can be
	 * checked against them afterwards; the model may narrate, not amend.
	 */

	facts = sp_json_dumps_ex(tracing_safe_value(structured_compaction_state_to_val(
					 structured_state)),
				 SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	prompt = sp_fmt("Return JSON only: {\"narrative_summary\": \"...\"}. Summarize "
			"conversation continuity without changing authoritative facts. Do not "
			"claim files changed or verification passed unless the supplied facts "
			"say so. Keep it under %lld characters.\n"
			"AUTHORITATIVE_FACTS:\n%s\n"
			"PREVIOUS_SUMMARY:\n%s\n"
			"OLDER_CONTEXT:\n%s",
			(long long)max_summary_chars, facts, sp_or(existing_summary, ""),
			sp_or(source_text, ""));

	if (self->trace) {
		fields = (struct trace_fields){
			.provider = self->provider,
			.model = self->model,
			.metadata = spv_dict_of("purpose", spv_str("context_compaction"),
						"use_tools", spv_bool(false), NULL),
		};
		span = trace_emitter_start_span(self->trace, EVENT_TYPE_MODEL_CALL_STARTED,
						EVENT_TYPE_MODEL_CALL_FINISHED,
						EVENT_TYPE_MODEL_CALL_FAILED,
						structured_state->task_id, &fields);
	}

	turn = summarizer_call(self, prompt);
	if (!turn) {
		if (span && sp_err_is(&Exception)) {
			struct sp_err_state *pending;
			const struct sp_exc_type *type = sp_err_type();
			const char *message = sp_err_msg();

			pending = sp_err_fetch();
			fields = (struct trace_fields){ .provider = self->provider,
							.model = self->model };
			trace_span_fail(span, type, message, &fields);
			sp_err_restore(pending);
		}

		return NULL;
	}

	input_tokens = usage_token(turn->usage, "input_tokens", "prompt_tokens");
	output_tokens = usage_token(turn->usage, "output_tokens", "completion_tokens");

	if (self->budget_manager) {
		if (budget_manager_consume(self->budget_manager, BUDGET_KIND_INPUT_TOKENS,
					   input_tokens ? spv_as_int(input_tokens, 0)
							: (int64_t)sp_cplen(prompt) / 4 + 1,
					   !input_tokens) < 0)
			return NULL;

		if (budget_manager_consume(self->budget_manager, BUDGET_KIND_OUTPUT_TOKENS,
					   output_tokens ? spv_as_int(output_tokens, 0)
							 : (int64_t)sp_cplen(turn->text) / 4 + 1,
					   !output_tokens) < 0)
			return NULL;
	}

	fields = (struct trace_fields){
		.provider = self->provider,
		.model = self->model,
		.input_tokens = input_tokens,
		.output_tokens = output_tokens,
		.metadata = spv_dict_of("purpose", spv_str("context_compaction"),
					"stop_reason", spv_str(stop_reason_str(turn->stop_reason)),
					"response_chars", spv_int((int64_t)sp_cplen(turn->text)),
					NULL),
	};

	if (turn->stop_reason == STOP_REASON_ERROR) {
		if (span) {
			fields.error_category = "model_error";
			trace_span_fail(span, NULL, sp_or(turn->error, "compaction model failed"),
					&fields);
		}

		return static_cast<char*>(sp_raise(&CompactionError, "%s", sp_or(turn->error, "compaction model failed")));
	}

	if (span)
		trace_span_finish(span, &fields);

	return (char *)turn->text;
}

/**
 * @brief Summarizer entry of the contract for the model-backed summarizer.
 *
 * @param self               struct model_backend_summarizer *.
 * @param structured_state   Projection.
 * @param existing_summary   Previous summary.
 * @param source_text        Context being compacted.
 * @param max_summary_chars  Length asked for.
 * @return As model_backend_summarizer_summarize().
 */

static char *model_entry(void *self, const struct structured_compaction_state *structured_state,
			 const char *existing_summary, const char *source_text,
			 int64_t max_summary_chars)
{
	return model_backend_summarizer_summarize(static_cast<struct model_backend_summarizer*>(self), structured_state, existing_summary,
						  source_text, max_summary_chars);
}

/**
 * @brief Presents the model-backed summarizer through the summarizer contract.
 *
 * @param self  Summarizer.
 * @return The contract bound to it.
 */

struct conversation_summarizer *model_backend_summarizer_as_conversation_summarizer(
	struct model_backend_summarizer *self)
{
	struct conversation_summarizer *contract = SP_NEW(struct conversation_summarizer);

	contract->self = self;
	contract->summarize = model_entry;

	return contract;
}

/**
 * @brief Builds a validation verdict.
 *
 * @param errors  What failed; empty when valid.
 * @return The verdict.
 */

static struct compaction_validation_result *validation_result_new(struct sp_strv *errors)
{
	struct compaction_validation_result *self = SP_NEW(struct compaction_validation_result);

	self->valid = errors->len == 0;
	self->errors = errors;

	return self;
}

/**
 * @brief Checks a candidate projection and narrative against the working state.
 *
 * Every authoritative field must come back identical. Evidence may only gain
 * unavailable references to compacted context, and the narrative may not
 * claim a verification passed when the state does not say so.
 *
 * @param state                Working state of the task.
 * @param candidate            Projection to check.
 * @param narrative            Summary text to check.
 * @param expected_projection  Projection to compare with; NULL derives it
 *                             from the state.
 * @return The verdict; NULL with a pending error when the projection cannot
 *         be derived.
 */

struct compaction_validation_result *compaction_validate_compaction(
	const struct working_state *state, const struct structured_compaction_state *candidate,
	const char *narrative, const struct structured_compaction_state *expected_projection)
{
	const struct structured_compaction_state *expected = expected_projection;
	struct sp_set *expected_evidence, *candidate_evidence, *action_ids;
	struct sp_strv *errors = sp_strv_new();
	sp_val *expected_val, *candidate_val, *value;
	bool passed_claim, any_passed = false;
	const char *field;
	char *lowered;
	size_t i;

	if (!expected) {
		expected = structured_compaction_state_from_working_state(state);
		if (!expected)
			return NULL;
	}

	/*
	 * Every authoritative field must come back byte-identical. Evidence is the
	 * sole exception: compaction legitimately adds references of its own.
	 */

	expected_val = structured_compaction_state_to_val(expected);
	candidate_val = structured_compaction_state_to_val(candidate);

	SPV_DICT_FOREACH(expected_val, field, value)
		if (!sp_streq(field, "evidence") && !spv_eq(spv_get(candidate_val, field), value))
			sp_strv_push(errors, sp_fmt("authoritative field changed: %s", field));

	expected_evidence = evidence_keys(expected->evidence);
	candidate_evidence = evidence_keys(candidate->evidence);

	if (!sp_set_issubset(expected_evidence, candidate_evidence))
		sp_strv_push(errors, "evidence references disappeared");

	/*
	 * An added reference is only legitimate if it points at compacted context
	 * and does not claim to be available; anything else was invented.
	 */

	action_ids = sp_set_new();
	for (i = 0; i < state->actions->len; i++)
		sp_set_add(action_ids, SP_VEC_AT(struct action_record, state->actions, i)->action_id);

	for (i = 0; i < candidate->evidence->len; i++) {
		const struct evidence_reference *ref =
			SP_VEC_AT(struct evidence_reference, candidate->evidence, i);

		if (ref->available && !sp_set_has(action_ids, ref->reference_id))
			sp_strv_push(errors,
				     sp_fmt("invalid evidence reference: %s", ref->reference_id));

		if (!sp_set_has(expected_evidence, evidence_key(ref)) &&
		    (!sp_streq(ref->kind, "compacted_context") || ref->available))
			sp_strv_push(errors,
				     sp_fmt("invented evidence reference: %s", ref->reference_id));
	}

	/*
	 * The narrative is prose the model wrote, so the two claims that matter
	 * most -- that something passed -- are checked against the working state.
	 */

	lowered = sp_casefold(narrative);
	passed_claim = sp_re_search_p("\\b(?:tests?|verification|bench)\\b.{0,32}\\bpassed\\b", 0,
				      lowered) != NULL;

	for (i = 0; i < state->verifications->len && !any_passed; i++) {
		const struct verification_record *item =
			SP_VEC_AT(struct verification_record, state->verifications, i);

		any_passed = item->executed && item->outcome == VERIFICATION_OUTCOME_PASSED &&
			     item->mutation_generation == state->mutation_generation &&
			     !sp_streq(item->coverage, "none");
	}

	if (passed_claim && !any_passed)
		sp_strv_push(errors, "narrative invents passed verification");

	if (state->verifications->len &&
	    SP_VEC_AT(struct verification_record, state->verifications,
		      state->verifications->len - 1)->outcome == VERIFICATION_OUTCOME_FAILED &&
	    sp_re_search_p("\\b(?:all tests|verification|bench)\\b.{0,24}\\bpassed\\b", 0, lowered))
		sp_strv_push(errors, "narrative contradicts failed verification");

	return validation_result_new(errors);
}

/**
 * @brief Creates a compaction service.
 *
 * @param engine      Context engine; NULL creates a default one.
 * @param summarizer  Summarizer; NULL uses the extractive one.
 * @param policy      Policy; NULL uses the default one.
 * @param trace       Where passes are traced; may be NULL.
 * @return The service.
 */

struct compaction_service *compaction_service_new(struct context_engine *engine,
						  struct conversation_summarizer *summarizer,
						  struct compaction_policy *policy,
						  struct trace_emitter *trace)
{
	struct compaction_service *self = SP_NEW(struct compaction_service);

	self->engine = engine ? engine : context_engine_new(NULL);
	self->summarizer = summarizer ? summarizer
				      : extractive_summarizer_as_conversation_summarizer(
					      extractive_summarizer_new());
	self->policy = policy ? policy : compaction_policy_new(NULL);
	self->trace = trace;

	return self;
}

/**
 * @brief Estimates the tokens of a text with the engine's estimator.
 *
 * @param self  Service.
 * @param text  Text to measure.
 * @return The estimate; -1 with a pending error.
 */

static int64_t estimate(struct compaction_service *self, const char *text)
{
	struct token_estimator *estimator = self->engine->estimator;

	return estimator->estimate(estimator->self, text);
}

/**
 * @brief Gives the tokens an item costs, its own estimate when it has one.
 *
 * @param self  Service.
 * @param item  Context item.
 * @return The tokens; -1 with a pending error.
 */

static int64_t item_tokens(struct compaction_service *self, const struct context_item *item)
{
	int64_t tokens;

	if (item->token_estimate)
		return spv_as_int(item->token_estimate, 0);

	tokens = estimate(self, item->content);
	if (tokens < 0)
		return -1;

	return tokens + item->token_overhead;
}

/**
 * @brief Picks the context items a pass may compact.
 *
 * Items are grouped in encounter order: a tool call and its results form one
 * group, and compacting half of one would break the exchange. The most recent
 * groups are left verbatim, and a group holding anything protected is kept
 * whole.
 *
 * @param self       Service.
 * @param items      struct context_item * items of the request.
 * @param prior_ids  Items already compacted, never reconsidered.
 * @return struct context_item * items to compact, in order.
 */

static struct sp_vec *eligible_items(struct compaction_service *self, const struct sp_vec *items,
				     const struct sp_set *prior_ids)
{
	struct sp_map *by_group = sp_map_new();
	struct sp_vec *groups = sp_vec_new();
	struct sp_vec *result = sp_vec_new();
	int64_t cutoff;
	size_t i, j;

	for (i = 0; i < items->len; i++) {
		struct context_item *item = SP_VEC_AT(struct context_item, items, i);
		struct sp_vec *members;
		const char *key;

		if (sp_set_has(prior_ids, item->item_id) ||
		    (item->layer != CONTEXT_LAYER_RECENT_CONVERSATION &&
		     item->layer != CONTEXT_LAYER_TOOL_EVIDENCE))
			continue;

		key = sp_empty(item->eviction_group) ? sp_fmt("item:%zu", i) : item->eviction_group;
		members = static_cast<struct sp_vec*>(sp_map_get(by_group, key));

		if (!members) {
			members = sp_vec_new();
			sp_map_set(by_group, key, members);
			sp_vec_push(groups, members);
		}

		sp_vec_push(members, item);
	}

	cutoff = (int64_t)groups->len - self->policy->recent_tail_groups;

	for (i = 0; (int64_t)i < cutoff; i++) {
		struct sp_vec *members = SP_VEC_AT(struct sp_vec, groups, i);
		bool protected_ = false;

		for (j = 0; j < members->len; j++)
			protected_ = protected_ || SP_VEC_AT(struct context_item, members, j)->protected_;

		if (!protected_)
			sp_vec_extend(result, members);
	}

	return result;
}

/**
 * @brief The inputs of the trigger decision.
 */

struct trigger_inputs {
	struct sp_set *prior_ids;
	struct sp_vec *candidates;	/**< struct context_item *. */
	int64_t eligible_tokens;
	int64_t raw_tokens;
	int64_t available;
};

/**
 * @brief Computes what the trigger decision is taken on.
 *
 * Already-compacted items are never reconsidered, so successive passes
 * summarize new context rather than re-summarizing their own summary.
 *
 * @param self     Service.
 * @param request  Request evaluated.
 * @param out      Receives the inputs.
 * @return 0, or -1 with a pending error.
 */

static int trigger_inputs(struct compaction_service *self, const struct compaction_request *request,
			  struct trigger_inputs *out)
{
	const struct context_request *context = request->context_request;
	int64_t available;
	size_t i;

	out->prior_ids = request->existing_artifact ? request->existing_artifact->compacted_item_ids
						    : sp_set_new();
	out->candidates = eligible_items(self, context->items, out->prior_ids);
	out->eligible_tokens = 0;

	for (i = 0; i < out->candidates->len; i++) {
		int64_t tokens = item_tokens(self,
					     SP_VEC_AT(struct context_item, out->candidates, i));

		if (tokens < 0)
			return -1;

		out->eligible_tokens += tokens;
	}

	out->raw_tokens = context_engine_estimate_request_tokens(self->engine, context);
	if (out->raw_tokens < 0)
		return -1;

	available = context->context_limit - context->output_reserve - context->safety_margin;
	out->available = available > 0 ? available : 0;

	return 0;
}

/**
 * @brief Tells whether compaction_service_compact() would do anything at all.
 *
 * It is the same question asked of the same numbers, so the two cannot
 * disagree.
 *
 * @param self     Service.
 * @param request  Request to evaluate.
 * @return true when the policy triggers; false also when the request has no
 *         working state.
 */

bool compaction_service_will_compact(struct compaction_service *self,
				     const struct compaction_request *request)
{
	struct trigger_inputs inputs;

	if (!request->working_state)
		return false;

	if (trigger_inputs(self, request, &inputs) < 0)
		return false;

	return compaction_policy_triggered(self->policy, inputs.raw_tokens, inputs.available,
					   inputs.eligible_tokens);
}

/**
 * @brief Emits a trace event when the service has a trace.
 *
 * @param self        Service.
 * @param event_type  What the event reports.
 * @param task_id     Task it belongs to.
 * @param fields      Its fields.
 */

static void emit(struct compaction_service *self, enum event_type event_type,
		 const char *task_id, const struct trace_fields *fields)
{
	if (self->trace)
		trace_emitter_emit(self->trace, event_type, task_id, fields);
}

/**
 * @brief Renders the items being compacted as the summarizer's source text.
 *
 * Tracing's bounded obvious-secret redaction is reused before model use.
 *
 * @param items  struct context_item * items.
 * @return The text, one labelled block per item.
 */

static char *source_text(const struct sp_vec *items)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len; i++) {
		const struct context_item *item = SP_VEC_AT(struct context_item, items, i);
		sp_val *content = tracing_safe_value(spv_str(item->content));

		sp_strv_push(parts, sp_fmt("[%s:%s]\n%s", context_layer_str(item->layer),
					   item->item_id, spv_to_str(content)));
	}

	return sp_join("\n\n", parts);
}

/**
 * @brief Reads a summarizer's answer.
 *
 * Models fence JSON even when told not to, and the fence is the one deviation
 * tolerated here, with literal newlines inside JSON strings: a summary
 * rejected for an unescaped line break has not saved anyone from anything.
 *
 * @param raw      The answer.
 * @param claimed  Receives the restated projection, NULL when there is none.
 * @return The stripped narrative; NULL with a pending error.
 * @exception CompactionError when the answer is not a JSON object with a
 *            non-empty narrative and, if any, an object as the projection.
 */

static const char *parse(const char *raw, sp_val **claimed)
{
	sp_val *value, *narrative;
	char *text;

	if (!raw)
		return static_cast<const char*>(sp_raise(&CompactionError, "summarizer output must be text"));

	text = sp_strip(raw);

	if (sp_startswith(text, "```")) {
		text = sp_re_sub_p("^```(?:json)?\\s*|\\s*```$", SP_RE_I, "", text, 0);
		if (!text)
			return NULL;
	}

	value = sp_json_loads_lax(text);
	if (sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		return static_cast<const char*>(sp_raise(&CompactionError, "malformed summarizer JSON: %s", sp_err_msg()));
	}

	if (!spv_is_dict(value))
		return static_cast<const char*>(sp_raise(&CompactionError, "summarizer output must be a JSON object"));

	narrative = spv_get(value, "narrative_summary");

	if (!spv_is_str(narrative) || sp_empty(sp_strip(spv_as_str(narrative))))
		return static_cast<const char*>(sp_raise(&CompactionError, "narrative_summary must be non-empty text"));

	/*
	 * Restating the projection is optional; claiming it in the wrong shape
	 * is not, since the validator has to compare it field by field.
	 */

	*claimed = spv_get(value, "structured_state");

	if (*claimed && !spv_is_dict(*claimed))
		return static_cast<const char*>(sp_raise(&CompactionError, "structured_state claim must be an object"));

	return sp_strip(spv_as_str(narrative));
}

/**
 * @brief Builds a request with the given items and the limits of another.
 *
 * @param items     struct context_item * items.
 * @param template  Request whose limits are copied.
 * @return The request.
 */

static struct context_request *request_like(struct sp_vec *items,
					    const struct context_request *template_)
{
	struct context_request *request = context_request_new();

	request->items = items;
	request->context_limit = template_->context_limit;
	request->output_reserve = template_->output_reserve;
	request->safety_margin = template_->safety_margin;
	request->fixed_input_tokens = template_->fixed_input_tokens;

	return request;
}

/**
 * @brief Runs one summarize-and-validate attempt.
 *
 * @param self         Service.
 * @param request      Request served.
 * @param inputs       Trigger inputs of the request.
 * @param structured   Projection with the compacted-context evidence.
 * @param source       Text of the items being compacted.
 * @param attempt      Number of the attempt, from zero.
 * @param asked_chars  Length asked of the summarizer; lowered on an overrun.
 * @return The artifact; NULL with a pending error when the attempt failed.
 */

static struct compaction_artifact *attempt_once(struct compaction_service *self,
						const struct compaction_request *request,
						const struct trigger_inputs *inputs,
						struct structured_compaction_state *structured,
						const char *source, int64_t attempt,
						int64_t *asked_chars)
{
	const struct compaction_artifact *existing = request->existing_artifact;
	const struct context_request *context = request->context_request;
	struct structured_compaction_state *candidate = structured;
	struct compaction_validation_result *validation;
	int64_t written, summary_tokens, generation, after, messages = 0, evidence = 0;
	struct compaction_artifact *artifact;
	struct context_snapshot *snapshot;
	struct sp_vec *remaining;
	struct sp_set *compacted;
	sp_val *claimed = NULL;
	const char *narrative;
	char *raw;
	size_t i;

	raw = self->summarizer->summarize(self->summarizer->self, structured,
					  existing ? existing->conversation_summary->content : NULL,
					  source, *asked_chars);
	if (!raw && sp_err())
		return NULL;

	narrative = parse(raw, &claimed);
	if (!narrative)
		return NULL;

	/*
	 * A summary that overruns its own bound has not compacted anything, so
	 * it is rejected before it is validated. It is counted, not estimated:
	 * the question is whether the model obeyed its instruction.
	 */

	written = (int64_t)sp_cplen(narrative);

	if (written > self->policy->max_summary_chars) {
		/*
		 * Ask the next attempt for as much less as this one overran by, so
		 * the retry has a reason to come out shorter than the one it replaces.
		 */

		*asked_chars = *asked_chars * self->policy->max_summary_chars /
			       (written > 1 ? written : 1);
		if (*asked_chars < 200)
			*asked_chars = 200;

		return static_cast<struct compaction_artifact*>(sp_raise(&CompactionError, "narrative summary exceeds configured bound"));
	}

	/*
	 * The model may restate the projection; if it does, its version is what
	 * gets validated against the working state.
	 */

	if (claimed) {
		candidate = structured_compaction_state_from_val(claimed);
		if (!candidate)
			return NULL;
	}

	validation = compaction_validate_compaction(request->working_state, candidate, narrative,
						    structured);
	if (!validation)
		return NULL;

	if (!validation->valid)
		return static_cast<struct compaction_artifact*>(sp_raise(&CompactionError, "%s", sp_join("; ", validation->errors)));

	compacted = sp_set_copy(inputs->prior_ids);
	for (i = 0; i < inputs->candidates->len; i++)
		sp_set_add(compacted,
			   SP_VEC_AT(struct context_item, inputs->candidates, i)->item_id);

	summary_tokens = estimate(self, sp_cat(CONTINUITY_HEADING, narrative, NULL));
	if (summary_tokens < 0)
		return NULL;

	generation = existing ? existing->conversation_summary->generation + 1 : 1;

	remaining = sp_vec_new();
	for (i = 0; i < context->items->len; i++) {
		struct context_item *item = SP_VEC_AT(struct context_item, context->items, i);

		if (!sp_set_has(compacted, item->item_id))
			sp_vec_push(remaining, item);
	}

	for (i = 0; i < inputs->candidates->len; i++) {
		enum context_layer layer =
			SP_VEC_AT(struct context_item, inputs->candidates, i)->layer;

		messages += layer == CONTEXT_LAYER_RECENT_CONVERSATION;
		evidence += layer == CONTEXT_LAYER_TOOL_EVIDENCE;
	}

	after = context_engine_estimate_request_tokens(self->engine,
						       request_like(remaining, context));
	if (after < 0)
		return NULL;

	artifact = compaction_artifact_new(
		candidate, conversation_summary_new(generation, narrative, summary_tokens, true),
		compacted, messages, evidence, inputs->raw_tokens, after + summary_tokens,
		request->trigger_reason, attempt);

	/*
	 * Last gate: a compaction that still does not fit has not solved the
	 * problem it was run for.
	 */

	snapshot = context_engine_compose(self->engine,
					  compaction_service_apply_artifact(self, context, artifact));
	if (!snapshot)
		return NULL;

	if (snapshot->overflow_tokens)
		return static_cast<struct compaction_artifact*>(sp_raise(&CompactionError,
				"compacted context cannot fit effective input budget"));

	return artifact;
}

/**
 * @brief Compacts the eligible context, or leaves it untouched.
 *
 * Nothing is committed until an attempt validates: a summary that overruns
 * its bound, drops or invents a fact, or still does not fit costs a retry,
 * never the context. A failed pass is reported in the result and traced.
 *
 * @param self     Service.
 * @param request  Request to serve.
 * @return The result; NULL with a pending error on failure.
 * @exception CompactionError when the request has no working state.
 */

struct compaction_result *compaction_service_compact(struct compaction_service *self,
						     const struct compaction_request *request)
{
	struct working_state *state = request->working_state;
	struct structured_compaction_state *structured;
	const char *category = "CompactionError", *summary = "compaction failed";
	struct sp_vec *evidence, *candidates;
	struct trigger_inputs inputs;
	struct trace_fields fields;
	struct sp_set *seen;
	int64_t started_ns, asked_chars, attempt;
	const char *source;
	size_t i;

	if (!state)
		return static_cast<struct compaction_result*>(sp_raise(&CompactionError, "compaction request requires WorkingState"));

	if (trigger_inputs(self, request, &inputs) < 0)
		return NULL;

	if (!compaction_policy_triggered(self->policy, inputs.raw_tokens, inputs.available,
					 inputs.eligible_tokens))
		return compaction_result_new(false, false, NULL, NULL, NULL, 0);

	candidates = inputs.candidates;
	started_ns = monotonic_ns();
	fields = (struct trace_fields){
		.status = EVENT_STATUS_STARTED,
		.metadata = spv_dict_of("trigger_reason", spv_str(request->trigger_reason),
					"context_tokens_before", spv_int(inputs.raw_tokens),
					"eligible_item_count", spv_int((int64_t)candidates->len),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	emit(self, EVENT_TYPE_COMPACTION_STARTED, state->task_id, &fields);

	structured = structured_compaction_state_from_working_state(state);
	if (!structured)
		return NULL;

	/*
	 * What is about to be compacted away is itself recorded as evidence, so
	 * the projection names the context it replaced, this pass and previous
	 * ones. A reference already listed is not listed twice.
	 */

	evidence = sp_vec_copy(structured->evidence);

	if (request->existing_artifact) {
		const struct sp_vec *prior = request->existing_artifact->structured_state->evidence;

		for (i = 0; i < prior->len; i++) {
			struct evidence_reference *ref =
				SP_VEC_AT(struct evidence_reference, prior, i);

			if (sp_streq(ref->kind, "compacted_context"))
				sp_vec_push(evidence, ref);
		}
	}

	for (i = 0; i < candidates->len; i++)
		sp_vec_push(evidence, evidence_reference_new(
				    SP_VEC_AT(struct context_item, candidates, i)->item_id,
				    "compacted_context", false));

	seen = sp_set_new();
	structured->evidence = sp_vec_new();

	for (i = 0; i < evidence->len; i++) {
		struct evidence_reference *ref = SP_VEC_AT(struct evidence_reference, evidence, i);

		if (sp_set_add(seen, evidence_key(ref)))
			sp_vec_push(structured->evidence, ref);
	}

	source = source_text(candidates);

	/*
	 * Nothing is committed until an attempt validates: a summarizer that
	 * invents or drops a fact costs a retry, never the context. A retry asks
	 * for less than the attempt that overran; the bound checked never moves.
	 */

	asked_chars = self->policy->max_summary_chars;

	for (attempt = 0; attempt < self->policy->max_retries + 1; attempt++) {
		struct compaction_artifact *artifact;

		artifact = attempt_once(self, request, &inputs, structured, source, attempt,
					&asked_chars);

		if (!artifact) {
			if (!sp_err_is(&Exception))
				return NULL;

			category = sp_err_type()->name;
			summary = sp_cpslice(sp_err_msg(), 0, 240);
			sp_err_clear();
			continue;
		}

		fields = (struct trace_fields){
			.status = EVENT_STATUS_OK,
			.duration_ms = spv_float((double)(monotonic_ns() - started_ns) / 1000000),
			.metadata = spv_dict_of(
				"trigger_reason", spv_str(request->trigger_reason),
				"context_tokens_before", spv_int(artifact->tokens_before),
				"context_tokens_after", spv_int(artifact->tokens_after),
				"messages_compacted", spv_int(artifact->messages_compacted),
				"tool_evidence_compacted", spv_int(artifact->tool_evidence_compacted),
				"summary_token_estimate",
				spv_int(artifact->conversation_summary->token_estimate),
				"validation_result", spv_str("passed"),
				"retries", spv_int(attempt),
				"raw_content_recorded", spv_bool(false), NULL),
		};
		emit(self, EVENT_TYPE_COMPACTION_FINISHED, state->task_id, &fields);

		return compaction_result_new(true, true, artifact, NULL, NULL, attempt);
	}

	/*
	 * Every attempt failed. The context is returned untouched: a failed
	 * compaction costs tokens, never fidelity.
	 */

	fields = (struct trace_fields){
		.status = EVENT_STATUS_FAILED,
		.duration_ms = spv_float((double)(monotonic_ns() - started_ns) / 1000000),
		.error_category = category,
		.error_summary = summary,
		.metadata = spv_dict_of("trigger_reason", spv_str(request->trigger_reason),
					"context_tokens_before", spv_int(inputs.raw_tokens),
					"validation_result", spv_str("failed"),
					"retries", spv_int(self->policy->max_retries),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	emit(self, EVENT_TYPE_COMPACTION_FAILED, state->task_id, &fields);

	return compaction_result_new(true, false, NULL, category, summary,
				     self->policy->max_retries);
}

/**
 * @brief Replaces the compacted items of a request by the artifact's summary.
 *
 * The previous summary item is dropped too. The caller commits the artifact.
 *
 * @param self             Service.
 * @param context_request  Request to rewrite; left unchanged.
 * @param artifact         Artifact to apply.
 * @return A new request with the same limits.
 */

struct context_request *compaction_service_apply_artifact(
	struct compaction_service *self, const struct context_request *context_request,
	const struct compaction_artifact *artifact)
{
	struct sp_vec *items = sp_vec_new();
	size_t i;

	/*
	 * The previous summary is dropped along with the compacted items: the
	 * new artifact's summary already subsumes it.
	 */

	for (i = 0; i < context_request->items->len; i++) {
		struct context_item *item = SP_VEC_AT(struct context_item, context_request->items, i);

		if (!sp_set_has(artifact->compacted_item_ids, item->item_id) &&
		    item->layer != CONTEXT_LAYER_CONVERSATION_SUMMARY)
			sp_vec_push(items, item);
	}

	sp_vec_push(items, compaction_artifact_summary_context_item(artifact));

	return request_like(items, context_request);
}
