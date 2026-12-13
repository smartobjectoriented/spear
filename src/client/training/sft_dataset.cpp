/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic turn-level SFT curation from canonical training episodes.
 *
 * This module depends on the provider-neutral episode records, not on a
 * trainer or a model tokenizer. A sample contains one selected assistant
 * target; earlier assistant messages are context only.
 */

#include <client/training/sft_dataset.h>

#include <fcntl.h>
#include <math.h>
#include <string.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/training/training_store.h>

SP_EXC_DEFINE(SFTDatasetError, RuntimeError);

static const char *const SAMPLE_FIELDS[] = {
	"sample_id", "episode_id", "source_turn_id", "task_id", "split_group_id",
	"schema_version", "messages", "tools", "target", "target_message_index", "sample_type",
	"source_labels", "task_outcome", "verification_state", "mutation_generation",
	"tool_action_ids", "recovery_turn_ids", "provenance_classes", "memory_provenance_ids",
	"redaction_status", "quality_gates_passed", "review_status", "review_flags",
	"length_status", "character_count", "token_count", "token_count_kind", "message_count",
	"tool_schema_size", "source_episode_checksum", "harness_commit", "tool_view_hash",
	"system_prompt_hash", "fingerprint", "split",
};

/**
 * @brief Gives the stored text of a sample type.
 *
 * @param value  The sample type.
 * @return Its text.
 */

const char *sft_sample_type_str(enum sft_sample_type value)
{
	switch (value) {
	case SFT_SAMPLE_TYPE_FINAL_RESPONSE:
		return "final_response";
	case SFT_SAMPLE_TYPE_TOOL_ACTION:
		return "tool_action";
	case SFT_SAMPLE_TYPE_RECOVERY_ACTION:
		return "recovery_action";
	case SFT_SAMPLE_TYPE_MUTATION_ACTION:
		return "mutation_action";
	case SFT_SAMPLE_TYPE_VERIFICATION_ACTION:
		return "verification_action";
	}

	return "tool_action";
}

/**
 * @brief Gives the stored text of a review status.
 *
 * @param value  The review status.
 * @return Its text.
 */

const char *review_status_str(enum review_status value)
{
	switch (value) {
	case REVIEW_STATUS_AUTO_APPROVED:
		return "AUTO_APPROVED";
	case REVIEW_STATUS_NEEDS_REVIEW:
		return "NEEDS_REVIEW";
	case REVIEW_STATUS_REJECTED:
		return "REJECTED";
	}

	return "REJECTED";
}

/**
 * @brief Gives the stored text of a length status.
 *
 * @param value  The length status.
 * @return Its text.
 */

const char *length_status_str(enum length_status value)
{
	switch (value) {
	case LENGTH_STATUS_EXPORTABLE:
		return "EXPORTABLE";
	case LENGTH_STATUS_OVERLONG:
		return "OVERLONG";
	case LENGTH_STATUS_NEEDS_REVIEW:
		return "NEEDS_REVIEW";
	}

	return "NEEDS_REVIEW";
}

/**
 * @brief Gives the text of an export profile, as the command line names it.
 *
 * @param value  The profile.
 * @return Its text.
 */

const char *export_profile_str(enum export_profile value)
{
	switch (value) {
	case EXPORT_PROFILE_QWEN_AXOLOTL:
		return "qwen_axolotl";
	case EXPORT_PROFILE_FINAL_RESPONSE_ONLY:
		return "final_response_only";
	case EXPORT_PROFILE_AGENT_TOOL_USE:
		return "agent_tool_use";
	}

	return "qwen_axolotl";
}

/**
 * @brief Reads an export profile from its text.
 *
 * @param text   The text.
 * @param value  Receives the profile.
 * @return False when the text names no profile.
 */

bool export_profile_parse(const char *text, enum export_profile *value)
{
	static const enum export_profile all[] = {
		EXPORT_PROFILE_QWEN_AXOLOTL, EXPORT_PROFILE_FINAL_RESPONSE_ONLY,
		EXPORT_PROFILE_AGENT_TOOL_USE,
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(all); i++) {
		if (sp_streq(text, export_profile_str(all[i]))) {
			*value = all[i];

			return true;
		}
	}

	return false;
}

/**
 * @brief Allocates an export configuration with the default field values.
 *
 * Call sft_export_configuration_validate() after changing a field.
 *
 * @return The configuration.
 */

struct sft_export_configuration *sft_export_configuration_new(void)
{
	struct sft_export_configuration *self = SP_NEW(struct sft_export_configuration);

	self->profile = export_profile_str(EXPORT_PROFILE_QWEN_AXOLOTL);
	self->split = split_configuration_new();
	self->allow_external_web = false;
	self->max_approximate_tokens = 32768;
	self->project_filters = sp_strv_new();
	self->superseded_memory_ids = sp_strv_new();
	self->trim_tool_context = true;
	self->kept_recent_tool_results = 4;

	return self;
}

/**
 * @brief Checks an export configuration.
 *
 * @param self  The configuration.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the profile is unknown, kept_recent_tool_results
 *            is negative or max_approximate_tokens is not positive.
 */

int sft_export_configuration_validate(const struct sft_export_configuration *self)
{
	enum export_profile profile;

	if (!export_profile_parse(self->profile, &profile))
		return SP_RAISE_INT(&ValueError, "unsupported SFT export profile: %s",
				    self->profile ? self->profile : "None");

	if (self->kept_recent_tool_results < 0)
		return SP_RAISE_INT(&ValueError, "kept recent tool results must not be negative");

	if (self->max_approximate_tokens <= 0)
		return SP_RAISE_INT(&ValueError, "max approximate tokens must be positive");

	return 0;
}

/**
 * @brief Allocates an empty sample.
 *
 * @return The sample: empty lists and dicts, NULL texts, zero counts.
 */

struct sft_sample *sft_sample_new(void)
{
	struct sft_sample *self = SP_NEW(struct sft_sample);

	self->schema_version = SFT_DATASET_SFT_SCHEMA_VERSION;
	self->messages = spv_list();
	self->tools = spv_list();
	self->target = spv_dict();
	self->source_labels = sp_strv_new();
	self->tool_action_ids = sp_strv_new();
	self->recovery_turn_ids = sp_strv_new();
	self->provenance_classes = sp_strv_new();
	self->memory_provenance_ids = sp_strv_new();
	self->redaction_status = spv_dict();
	self->quality_gates_passed = sp_strv_new();
	self->review_flags = sp_strv_new();

	return self;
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
 * @brief Gives a sample as a dict, the form that is stored.
 *
 * @param self  The sample.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *sft_sample_to_val(const struct sft_sample *self)
{
	return spv_dict_of(
		"sample_id", spv_str(self->sample_id),
		"episode_id", spv_str(self->episode_id),
		"source_turn_id", spv_str(self->source_turn_id),
		"task_id", spv_str(self->task_id),
		"split_group_id", spv_str(self->split_group_id),
		"schema_version", spv_int(self->schema_version),
		"messages", spv_deepcopy(self->messages),
		"tools", spv_deepcopy(self->tools),
		"target", spv_deepcopy(self->target),
		"target_message_index", spv_int(self->target_message_index),
		"sample_type", spv_str(self->sample_type),
		"source_labels", spv_from_strv(self->source_labels),
		"task_outcome", spv_str(self->task_outcome),
		"verification_state", spv_str(self->verification_state),
		"mutation_generation", spv_int(self->mutation_generation),
		"tool_action_ids", spv_from_strv(self->tool_action_ids),
		"recovery_turn_ids", spv_from_strv(self->recovery_turn_ids),
		"provenance_classes", spv_from_strv(self->provenance_classes),
		"memory_provenance_ids", spv_from_strv(self->memory_provenance_ids),
		"redaction_status", spv_deepcopy(self->redaction_status),
		"quality_gates_passed", spv_from_strv(self->quality_gates_passed),
		"review_status", spv_str(self->review_status),
		"review_flags", spv_from_strv(self->review_flags),
		"length_status", spv_str(self->length_status),
		"character_count", spv_int(self->character_count),
		"token_count", spv_int(self->token_count),
		"token_count_kind", spv_str(self->token_count_kind),
		"message_count", spv_int(self->message_count),
		"tool_schema_size", spv_int(self->tool_schema_size),
		"source_episode_checksum", spv_str(self->source_episode_checksum),
		"harness_commit", str_or_none(self->harness_commit),
		"tool_view_hash", spv_str(self->tool_view_hash),
		"system_prompt_hash", spv_str(self->system_prompt_hash),
		"fingerprint", spv_str(self->fingerprint),
		"split", spv_str(self->split),
		NULL);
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
 * @brief Gives the text of a value as the str() constructor does.
 *
 * @param v  The value.
 * @return The string itself, or the text form of any other value.
 */

static const char *text_of(const sp_val *v)
{
	return spv_is_str(v) ? spv_as_str(v) : spv_to_str(v);
}

/**
 * @brief Converts a stored sequence to a list, as the tuple constructor does.
 *
 * @param v  The stored value: a list, or a string taken character by character.
 * @return A shallow list copy; NULL with a pending TypeError for other values.
 */

static sp_val *as_list(const sp_val *v)
{
	sp_val *out;
	size_t i;

	if (spv_is_list(v))
		return spv_copy(v);

	if (!spv_is_str(v))
		return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(v)));

	out = spv_list();

	for (i = 0; i < sp_cplen(spv_as_str(v)); i++)
		spv_append(out, spv_str(sp_cpslice(spv_as_str(v), (int64_t)i, (int64_t)i + 1)));

	return out;
}

/**
 * @brief Converts a stored sequence of texts, as the tuple constructor does.
 *
 * @param v  The stored value.
 * @return The texts; NULL with a pending TypeError when v is not iterable.
 */

static struct sp_strv *as_strv(const sp_val *v)
{
	sp_val *list = as_list(v);
	struct sp_strv *out;
	sp_val *item;

	if (!list)
		return NULL;

	out = sp_strv_new();

	SPV_LIST_FOREACH(list, item) {
		sp_strv_push(out, text_of(item));
	}

	return out;
}

/**
 * @brief Raises the error a missing attribute lookup gives.
 *
 * @param v  The value that is not a dict.
 * @return NULL, with AttributeError pending.
 */

static void *no_get(const sp_val *v)
{
	return sp_raise(&AttributeError, "'%s' object has no attribute 'get'", type_name(v));
}

/**
 * @brief Builds a sample from its stored dict form and checks its structure.
 *
 * @param raw  The stored dict.
 * @return The sample; NULL with a pending error.
 * @exception SFTDatasetError when raw is not a dict of the supported schema,
 *            omits a field, is not a well-formed conversation or its target
 *            disagrees with its messages.
 */

struct sft_sample *sft_sample_from_val(const sp_val *raw)
{
	static const char *const sequences[] = {
		"messages", "tools", "source_labels", "tool_action_ids", "recovery_turn_ids",
		"provenance_classes", "memory_provenance_ids", "quality_gates_passed",
		"review_flags",
	};
	struct sft_sample *sample;
	sp_val *values[SP_ARRAY_LEN(sequences)];
	sp_val *target;
	size_t i;

	if (!spv_is_dict(raw) ||
	    !spv_eq(spv_get(raw, "schema_version"), spv_int(SFT_DATASET_SFT_SCHEMA_VERSION)))
		return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "unsupported or malformed SFT sample"));

	for (i = 0; i < SP_ARRAY_LEN(SAMPLE_FIELDS); i++) {
		if (!spv_has(raw, SAMPLE_FIELDS[i]))
			return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "SFT sample omits required fields"));
	}

	for (i = 0; i < SP_ARRAY_LEN(sequences); i++) {
		values[i] = as_list(spv_get(raw, sequences[i]));

		if (!values[i])
			return NULL;
	}

	sample = sft_sample_new();
	sample->sample_id = text_of(spv_get(raw, "sample_id"));
	sample->episode_id = text_of(spv_get(raw, "episode_id"));
	sample->source_turn_id = text_of(spv_get(raw, "source_turn_id"));
	sample->task_id = text_of(spv_get(raw, "task_id"));
	sample->split_group_id = text_of(spv_get(raw, "split_group_id"));
	sample->schema_version = spv_as_int(spv_get(raw, "schema_version"), 0);
	sample->messages = spv_deepcopy(values[0]);
	sample->tools = spv_deepcopy(values[1]);
	sample->target = spv_deepcopy(spv_get(raw, "target"));
	sample->target_message_index = spv_as_int(spv_get(raw, "target_message_index"), 0);
	sample->sample_type = text_of(spv_get(raw, "sample_type"));
	sample->source_labels = as_strv(values[2]);
	sample->task_outcome = text_of(spv_get(raw, "task_outcome"));
	sample->verification_state = text_of(spv_get(raw, "verification_state"));
	sample->mutation_generation = spv_as_int(spv_get(raw, "mutation_generation"), 0);
	sample->tool_action_ids = as_strv(values[3]);
	sample->recovery_turn_ids = as_strv(values[4]);
	sample->provenance_classes = as_strv(values[5]);
	sample->memory_provenance_ids = as_strv(values[6]);
	sample->redaction_status = spv_deepcopy(spv_get(raw, "redaction_status"));
	sample->quality_gates_passed = as_strv(values[7]);
	sample->review_status = text_of(spv_get(raw, "review_status"));
	sample->review_flags = as_strv(values[8]);
	sample->length_status = text_of(spv_get(raw, "length_status"));
	sample->character_count = spv_as_int(spv_get(raw, "character_count"), 0);
	sample->token_count = spv_as_int(spv_get(raw, "token_count"), 0);
	sample->token_count_kind = text_of(spv_get(raw, "token_count_kind"));
	sample->message_count = spv_as_int(spv_get(raw, "message_count"), 0);
	sample->tool_schema_size = spv_as_int(spv_get(raw, "tool_schema_size"), 0);
	sample->source_episode_checksum = text_of(spv_get(raw, "source_episode_checksum"));
	sample->harness_commit = spv_get(raw, "harness_commit")
					 ? text_of(spv_get(raw, "harness_commit")) : NULL;
	sample->tool_view_hash = text_of(spv_get(raw, "tool_view_hash"));
	sample->system_prompt_hash = text_of(spv_get(raw, "system_prompt_hash"));
	sample->fingerprint = text_of(spv_get(raw, "fingerprint"));
	sample->split = text_of(spv_get(raw, "split"));

	if (sft_dataset_validate_structure(sample->messages, sample->tools,
					   sample->target_message_index, false) < 0)
		goto fail;

	target = spv_at(sample->messages, sample->target_message_index);

	if (!spv_eq(sample->target, target))
		return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "SFT target metadata disagrees with messages"));

	return sample;

fail:
	if (sp_err_is(&KeyError) || sp_err_is(&TypeError) || sp_err_is(&ValueError) ||
	    sp_err_is(&IndexError))
		return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "malformed SFT sample: %s", sp_err_msg()));

	return NULL;
}

/**
 * @brief Gives the record a trainer reads: the messages, and the tools if any.
 *
 * @param self  The sample.
 * @return {"messages"} with "tools" added when the sample has some.
 */

sp_val *sft_sample_trainer_record(const struct sft_sample *self)
{
	sp_val *value = spv_dict_of("messages", spv_deepcopy(self->messages), NULL);

	if (spv_len(self->tools))
		spv_set(value, "tools", spv_deepcopy(self->tools));

	return value;
}

/**
 * @brief Allocates an empty build result.
 *
 * @return The result: empty lists and dicts.
 */

struct sft_build_result *sft_build_result_new(void)
{
	struct sft_build_result *self = SP_NEW(struct sft_build_result);

	self->samples = sp_vec_new();
	self->all_samples = sp_vec_new();
	self->report = spv_dict();
	self->source_checksums = spv_dict();
	self->tool_schemas = spv_dict();
	self->duplicate_sources = spv_dict();

	return self;
}

/**
 * @brief Serialises a value in the canonical form every hash is taken over.
 *
 * Compact JSON with sorted keys and non-ASCII characters left as they are.
 *
 * @param value  Any JSON-like value.
 * @return The UTF-8 text, without a trailing newline; its length in bytes is
 *         its strlen().
 */

char *sft_dataset_canonical_bytes(const sp_val *value)
{
	return sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1);
}

/**
 * @brief Hashes a value over its canonical form.
 *
 * @param value  Any JSON-like value.
 * @return The SHA-256 digest, as 64 lowercase hex digits.
 */

char *sft_dataset_hash(const sp_val *value)
{
	return sp_sha256_hex(sft_dataset_canonical_bytes(value));
}

/**
 * @brief Converts a captured tool view to OpenAI-form tool definitions.
 *
 * @param snapshot  The tool view; NULL or empty gives no tools.
 * @return A list of {"type": "function", "function": {...}}; NULL with a
 *         pending error.
 * @exception SFTDatasetError when a tool of the snapshot is not a named dict.
 */

sp_val *sft_dataset_openai_tools(const sp_val *snapshot)
{
	sp_val *result = spv_list();
	sp_val *tools;
	sp_val *item;

	if (!spv_truthy(snapshot))
		return result;

	if (!spv_is_dict(snapshot))
		return static_cast<sp_val*>(no_get(snapshot));

	tools = spv_get(snapshot, "tools");

	if (tools && !spv_is_list(tools))
		return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(tools)));

	SPV_LIST_FOREACH(tools, item) {
		sp_val *schema;

		if (!spv_is_dict(item) || !spv_truthy(spv_get(item, "name")))
			return static_cast<sp_val*>(sp_raise(&SFTDatasetError, "malformed tool schema snapshot"));

		schema = spv_has(item, "input_schema") ? spv_get(item, "input_schema") : spv_dict();

		if (!spv_is_dict(schema))
			return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(schema)));

		spv_append(result, spv_dict_of(
				   "type", spv_str("function"),
				   "function", spv_dict_of(
					   "name", spv_str(text_of(spv_get(item, "name"))),
					   "description", spv_str(spv_has(item, "description")
						   ? text_of(spv_get(item, "description")) : ""),
					   "parameters", spv_copy(schema), NULL),
				   NULL));
	}

	return result;
}

/**
 * @brief Gives the value under a key of a dict, or a default when it is absent.
 *
 * @param d     The dict.
 * @param key   The key.
 * @param dflt  The default.
 * @return The stored value, None included, or dflt.
 */

static sp_val *get_or(const sp_val *d, const char *key, sp_val *dflt)
{
	return spv_has(d, key) ? spv_get(d, key) : dflt;
}

/**
 * @brief Materialises the exact captured context of a turn, in OpenAI form.
 *
 * What is rebuilt is what the model saw at that moment: the system prompt
 * then the turn's messages, each tool result as a "tool" message of its own.
 * Nothing that happened afterwards is consulted.
 *
 * @param turn  The turn.
 * @return The list of messages; NULL with a pending error.
 * @exception SFTDatasetError when a message has unsupported content or role.
 */

sp_val *sft_dataset_openai_context(const struct training_turn *turn)
{
	sp_val *result = spv_list_of(1, spv_dict_of("role", spv_str("system"),
						    "content", spv_str(turn->system), NULL));
	sp_val *message;

	/*
	 * What is rebuilt is what the model actually saw at that moment. Nothing
	 * that happened afterwards may leak in, or the sample would train on
	 * hindsight.
	 */

	SPV_LIST_FOREACH(turn->messages, message) {
		struct sp_buf *text = sp_buf_new();
		sp_val *calls = spv_list();
		sp_val *tool_results = spv_list();
		sp_val *role;
		sp_val *blocks;
		sp_val *block;

		if (!spv_is_dict(message))
			return static_cast<sp_val*>(no_get(message));

		role = spv_get(message, "role");
		blocks = get_or(message, "content", spv_list());

		if (!spv_is_list(blocks))
			return static_cast<sp_val*>(sp_raise(&SFTDatasetError, "unsupported canonical message content"));

		SPV_LIST_FOREACH(blocks, block) {
			const char *type;

			if (!spv_is_dict(block))
				continue;

			type = spv_as_str(spv_get(block, "type"));

			if (sp_streq(type, "text"))
				sp_buf_add(text, text_of(get_or(block, "text", spv_str(""))));
			else if (sp_streq(type, "tool_use"))
				spv_append(calls, block);
			else if (sp_streq(type, "tool_result"))
				spv_append(tool_results, block);
		}

		if (sp_streq(spv_as_str(role), "assistant")) {
			sp_val *item = spv_dict_of("role", spv_str("assistant"),
						   "content", spv_str(sp_buf_str(text)), NULL);

			if (spv_len(calls)) {
				sp_val *converted = spv_list();
				sp_val *call;

				SPV_LIST_FOREACH(calls, call) {
					char *arguments = sft_dataset_canonical_bytes(
						get_or(call, "arguments", spv_dict()));

					if (!arguments)
						return NULL;

					spv_append(converted, spv_dict_of(
							   "id", spv_str(text_of(get_or(call, "id",
										 spv_str("")))),
							   "type", spv_str("function"),
							   "function", spv_dict_of(
								   "name", spv_str(text_of(get_or(
									   call, "name", spv_str("")))),
								   "arguments", spv_str(arguments), NULL),
							   NULL));
				}

				spv_set(item, "tool_calls", converted);
			}

			spv_append(result, item);
		} else if (sp_streq(spv_as_str(role), "user") && spv_len(tool_results)) {
			const char *joined = sp_buf_str(text);

			/*
			 * The canonical form carries tool results inside a user
			 * message; the OpenAI form gives each its own "tool" message.
			 */

			if (joined[0])
				spv_append(result, spv_dict_of("role", spv_str("user"),
							       "content", spv_str(joined), NULL));

			SPV_LIST_FOREACH(tool_results, block) {
				spv_append(result, spv_dict_of(
						   "role", spv_str("tool"),
						   "tool_call_id", spv_str(text_of(get_or(
							   block, "tool_call_id", spv_str("")))),
						   "content", spv_str(text_of(get_or(block, "content",
										     spv_str("")))),
						   NULL));
			}
		} else if (sp_streq(spv_as_str(role), "user")) {
			spv_append(result, spv_dict_of("role", spv_str("user"),
						       "content", spv_str(sp_buf_str(text)), NULL));
		} else {
			return static_cast<sp_val*>(sp_raise(&SFTDatasetError, "unsupported canonical message role: %s",
					spv_repr(role)));
		}
	}

	return result;
}

/**
 * @brief Estimates the tokens of a sample from its canonical length.
 *
 * Dependency-free and explicitly approximate; deliberately conservative for
 * code- and JSON-heavy tool trajectories.
 *
 * @param messages  List of OpenAI-form messages.
 * @param tools     List of OpenAI-form tool definitions.
 * @return At least 1.
 */

static int64_t approximate_tokens(const sp_val *messages, const sp_val *tools)
{
	sp_val *value = spv_dict_of("messages", (sp_val *)messages, "tools", (sp_val *)tools,
				    NULL);
	size_t chars = sp_cplen(sft_dataset_canonical_bytes(value));
	int64_t tokens = (int64_t)ceil((double)chars / 3.5);

	return tokens > 1 ? tokens : 1;
}

/**
 * @brief Gives the placeholder that replaces an elided tool output.
 *
 * @param chars  Length of the output it replaces, in characters.
 * @return "[tool output elided for length: <chars> characters]".
 */

char *sft_dataset_elided_tool_output(int64_t chars)
{
	return sp_fmt("[tool output elided for length: %lld characters]", (long long)chars);
}

/**
 * @brief Elides the oldest tool outputs of a context until it fits a budget.
 *
 * A tool-call target depends on the latest results, so the last keep_recent
 * stay whole, and so do the calls, the system prompt, the user's words and
 * the target, which is the last message.
 *
 * @param messages     List of OpenAI-form messages ending in the target.
 * @param tools        List of OpenAI-form tool definitions.
 * @param budget       Approximate token budget.
 * @param keep_recent  How many of the latest tool outputs are never elided.
 * @param elided       Receives how many outputs were elided.
 * @return The fitted list of messages; NULL, without an error, when even that
 *         does not fit.
 */

sp_val *sft_dataset_trim_tool_context(const sp_val *messages, const sp_val *tools,
				      int64_t budget, int64_t keep_recent, int64_t *elided)
{
	sp_val *trimmed = spv_copy(messages);
	struct sp_vec *tool_indexes = sp_vec_new();
	int64_t candidates;
	int64_t count = 0;
	size_t len = spv_len(trimmed);
	size_t i;

	for (i = 0; i + 1 < len; i++) {
		if (sp_streq(spv_as_str(spv_get(spv_at(trimmed, (int64_t)i), "role")), "tool"))
			sp_vec_push(tool_indexes, (void *)(uintptr_t)i);
	}

	candidates = (int64_t)tool_indexes->len - keep_recent;

	for (i = 0; candidates > 0 && i < (size_t)candidates; i++) {
		size_t index = (uintptr_t)tool_indexes->items[i];
		sp_val *item;
		const char *content;

		if (approximate_tokens(trimmed, tools) <= budget)
			break;

		item = spv_copy(spv_at(trimmed, (int64_t)index));
		content = text_of(get_or(item, "content", spv_str("")));
		spv_set(item, "content", spv_str(sft_dataset_elided_tool_output(
						 (int64_t)sp_cplen(content))));
		trimmed->u.list->items[index] = item;
		count++;
	}

	if (elided)
		*elided = count;

	if (approximate_tokens(trimmed, tools) > budget)
		return NULL;

	return trimmed;
}

/**
 * @brief Gives the assistant message a turn produced, in OpenAI form.
 *
 * @param turn  The turn.
 * @return {"role": "assistant", "content"} with "tool_calls" added when the
 *         turn made some.
 */

sp_val *sft_dataset_target_message(const struct training_turn *turn)
{
	sp_val *target = spv_dict_of("role", spv_str("assistant"),
				     "content", spv_str(turn->assistant_output), NULL);
	sp_val *calls;
	size_t i;

	if (!turn->tool_calls->len)
		return target;

	calls = spv_list();

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

		spv_append(calls, spv_dict_of(
				   "id", spv_str(call->tool_call_id),
				   "type", spv_str("function"),
				   "function", spv_dict_of(
					   "name", spv_str(call->name),
					   "arguments", spv_str(sft_dataset_canonical_bytes(
						   call->arguments)), NULL),
				   NULL));
	}

	spv_set(target, "tool_calls", calls);

	return target;
}

/**
 * @brief Checks a value against the type a JSON Schema property names.
 *
 * @param type   The schema type: "string", "object", "array", "integer",
 *               "number" or "boolean".
 * @param value  The argument value.
 * @return True when the value has that type; booleans are never numbers.
 */

static bool type_matches(const char *type, const sp_val *value)
{
	if (strcmp(type, "string") == 0)
		return spv_is_str(value);

	if (strcmp(type, "object") == 0)
		return spv_is_dict(value);

	if (strcmp(type, "array") == 0)
		return spv_is_list(value);

	if (strcmp(type, "integer") == 0)
		return spv_is_int(value);

	if (strcmp(type, "number") == 0)
		return spv_is_int(value) || spv_is_float(value);

	return spv_is_bool(value);
}

/**
 * @brief Validates arguments against the useful dependency-free subset of JSON Schema.
 *
 * Only "required" and the scalar "type" of each property are checked; a
 * property whose type is a list of types or anything unknown is accepted.
 *
 * @param arguments  The call's arguments, a dict.
 * @param schema     The tool's parameter schema; anything but a dict checks nothing.
 * @return 0; -1 with a pending SFTDatasetError.
 */

static int validate_arguments(const sp_val *arguments, const sp_val *schema)
{
	static const char *const types[] = {
		"string", "object", "array", "integer", "number", "boolean",
	};
	sp_val *required;
	sp_val *properties;
	const char *name;
	sp_val *value;
	sp_val *item;
	size_t i;

	if (!spv_is_dict(schema))
		return 0;

	required = spv_get(schema, "required");

	SPV_LIST_FOREACH(required, item) {
		const char *field = text_of(item);

		if (!spv_has(arguments, field))
			return SP_RAISE_INT(&SFTDatasetError,
					    "tool arguments omit required field: %s", field);
	}

	properties = get_or(schema, "properties", spv_dict());

	if (!spv_is_dict(properties))
		return 0;

	SPV_DICT_FOREACH(arguments, name, value) {
		sp_val *definition = spv_get(properties, name);
		const char *type;
		bool known = false;

		if (!spv_is_dict(definition))
			continue;

		type = spv_as_str(spv_get(definition, "type"));

		for (i = 0; type && i < SP_ARRAY_LEN(types); i++)
			known = known || strcmp(type, types[i]) == 0;

		if (!known)
			continue;

		if (!type_matches(type, value))
			return SP_RAISE_INT(&SFTDatasetError, "tool argument has wrong type: %s", name);
	}

	return 0;
}

/**
 * @brief Checks that a sample is a well-formed conversation a trainer accepts.
 *
 * Every tool call must name an offered tool and carry arguments matching its
 * schema, every tool result must answer an earlier call, and the target must
 * be the last message and an assistant one.
 *
 * @param messages                      List of OpenAI-form messages.
 * @param tools                         List of OpenAI-form tool definitions.
 * @param target_index                  Index of the target in messages.
 * @param allow_target_schema_mismatch  Skips the schema check of the target's
 *                                      own calls: a turn recorded with invalid
 *                                      arguments is an observation worth keeping.
 * @return 0; -1 with a pending error.
 * @exception SFTDatasetError when the conversation is malformed.
 * @exception AttributeError when a message, a call or a tool is not a dict.
 * @exception TypeError when messages or a "tool_calls" value is not a list.
 * @exception IndexError when messages is empty and target_index is -1.
 */

int sft_dataset_validate_structure(const sp_val *messages, const sp_val *tools,
				   int64_t target_index, bool allow_target_schema_mismatch)
{
	sp_val *definitions = spv_dict();
	sp_val *calls = spv_dict();
	sp_val *item;
	sp_val *message;
	int64_t index = 0;
	int64_t len;

	SPV_LIST_FOREACH(tools, item) {
		sp_val *function;

		if (!spv_is_dict(item))
			return no_get(item), -1;

		function = get_or(item, "function", spv_dict());

		if (!spv_is_dict(function))
			return no_get(function), -1;

		spv_set(definitions, text_of(spv_get(function, "name")),
			get_or(function, "parameters", spv_dict()));
	}

	/*
	 * Call ids seen so far, so every tool result can be matched to the call
	 * it answers, and no call is answered twice.
	 */

	SPV_LIST_FOREACH(messages, message) {
		const char *role;

		if (!spv_is_dict(message))
			return no_get(message), -1;

		role = spv_as_str(spv_get(message, "role"));

		if (sp_streq(role, "assistant")) {
			sp_val *tool_calls = get_or(message, "tool_calls", spv_list());
			sp_val *call;

			if (!spv_is_list(tool_calls))
				return SP_RAISE_INT(&TypeError, "'%s' object is not iterable",
						    type_name(tool_calls));

			SPV_LIST_FOREACH(tool_calls, call) {
				sp_val *function;
				sp_val *arguments;
				sp_val *parsed;
				const char *call_id;
				const char *name;

				if (!spv_is_dict(call))
					return no_get(call), -1;

				call_id = text_of(get_or(call, "id", spv_str("")));
				function = get_or(call, "function", spv_dict());

				if (!spv_is_dict(function))
					return no_get(function), -1;

				name = text_of(get_or(function, "name", spv_str("")));

				if (!call_id[0] || spv_has(calls, call_id) || !name[0])
					return SP_RAISE_INT(&SFTDatasetError,
							    "malformed or duplicate tool call");

				/*
				 * The model cannot have called a tool it was never
				 * offered, so this means the captured tool view does not
				 * match the turn.
				 */

				if (!spv_has(definitions, name))
					return SP_RAISE_INT(&SFTDatasetError,
							    "tool call was absent from captured tool view");

				arguments = spv_get(function, "arguments");
				parsed = arguments;

				if (spv_is_str(arguments)) {
					parsed = sp_json_loads(spv_as_str(arguments));

					if (!parsed && sp_err()) {
						if (!sp_err_is(&JSONDecodeError))
							return -1;

						sp_err_clear();

						return SP_RAISE_INT(&SFTDatasetError,
								    "tool arguments are invalid JSON");
					}
				}

				if (!spv_is_dict(parsed))
					return SP_RAISE_INT(&SFTDatasetError,
							    "tool arguments must be a JSON object");

				if (!(allow_target_schema_mismatch && index == target_index) &&
				    validate_arguments(parsed, spv_get(definitions, name)) < 0)
					return -1;

				spv_set(calls, call_id, spv_str(name));
			}
		} else if (sp_streq(role, "tool")) {
			const char *call_id = text_of(get_or(message, "tool_call_id", spv_str("")));

			if (!spv_has(calls, call_id))
				return SP_RAISE_INT(&SFTDatasetError,
						    "tool result has no preceding tool call");
		} else if (!sp_streq(role, "system") && !sp_streq(role, "user")) {
			return SP_RAISE_INT(&SFTDatasetError, "unsupported OpenAI message role");
		}

		index++;
	}

	/*
	 * One target, and it is the last message: everything before it is
	 * context, which is what the loss mask in the bundle depends on.
	 */

	len = (int64_t)spv_len(messages);

	if (target_index != len - 1)
		return SP_RAISE_INT(&SFTDatasetError,
				    "sample must end in exactly one selected assistant target");

	if (len == 0)
		return SP_RAISE_INT(&IndexError, "tuple index out of range");

	if (!sp_streq(spv_as_str(spv_get(spv_at(messages, target_index), "role")), "assistant"))
		return SP_RAISE_INT(&SFTDatasetError,
				    "sample must end in exactly one selected assistant target");

	return 0;
}

/**
 * @brief Creates the selection policy.
 *
 * @return The policy.
 */

struct sft_selection_policy *sft_selection_policy_new(void)
{
	struct sft_selection_policy *self = SP_NEW(struct sft_selection_policy);

	self->version = SFT_SELECTION_POLICY_VERSION;

	return self;
}

/**
 * @brief Gives the turn labels that bar a turn from being a target.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *sft_selection_policy_bad_labels(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("failed_tool_action", "repeated_action", "stalled",
				"invalid_model_turn", "failed_model_call", "policy_failure",
				"security_failure", "stale_verification", "budget_exhausted",
				"ungrounded_completion_claim", "cancelled", "cancelled_action", NULL);

	return set;
}

/**
 * @brief Gives the turn labels that show a tool action got somewhere.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *sft_selection_policy_useful_labels(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("new_discovery", "useful_read", "useful_search",
				"grounded_mutation", "verification_action",
				"meaningful_verification", "recovery_after_failure", "plan_progress",
				"meaningful_progress", NULL);

	return set;
}

/**
 * @brief Gives the tool names that only read or search.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *sft_selection_policy_read_search_names(void)
{
	static struct sp_set *set;

	/* Reading the bound standard is reading too. */

	if (!set)
		set = sp_set_of("read_file", "read_files", "search_files", "search_code",
				"find_files", "list_files", "grep", "rg", "retrieve",
				"memory_search", "search_corpus", "standard.search",
				"standard.fetch", "standard.get_structure", "standard.cite", NULL);

	return set;
}

/**
 * @brief Gives the rejection reason reported for a bad label, when it differs.
 *
 * @return Map of label -> const char * reason; it must not be modified.
 */

const struct sp_map *sft_selection_policy_reason_names(void)
{
	static struct sp_map *map;

	if (!map) {
		struct sp_map *m = sp_map_new();

		sp_map_set(m, "failed_tool_action", (void *)("failed_action"));
		sp_map_set(m, "policy_failure", (void *)("policy_security_failure"));
		sp_map_set(m, "security_failure", (void *)("policy_security_failure"));
		sp_map_set(m, "cancelled_action", (void *)("cancelled"));
		map = m;
	}

	return map;
}

/**
 * @brief Tells whether every tool a turn called only reads or searches.
 *
 * @param turn  The turn.
 * @return True when every call names a read or search tool.
 */

static bool only_reads(const struct training_turn *turn)
{
	const struct sp_set *names = sft_selection_policy_read_search_names();
	size_t i;

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

		if (!sp_set_has(names, call->name))
			return false;
	}

	return true;
}

/**
 * @brief Converts a value to an integer as the int() constructor does.
 *
 * @param v    The value: a number, a boolean or a decimal string.
 * @param out  Receives the integer.
 * @return 0; -1 with a pending ValueError or TypeError.
 */

static int to_int(const sp_val *v, int64_t *out)
{
	if (spv_is_bool(v) || spv_is_int(v)) {
		*out = spv_as_int(v, 0);

		return 0;
	}

	if (spv_is_float(v)) {
		*out = (int64_t)spv_as_float(v, 0);

		return 0;
	}

	if (spv_is_str(v)) {
		char *text = sp_replace(sp_strip(spv_as_str(v)), "_", "");

		if (sp_parse_int(text, out) && !strchr(spv_as_str(v), '.'))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(v)));
	}

	return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like object "
			    "or a real number, not '%s'", type_name(v));
}

/**
 * @brief Says whether a turn is worth imitating, and if not, every reason why.
 *
 * The gates run first and are absolute; only a turn that clears all of them
 * is then classified by what it accomplished.
 *
 * @param self                The policy.
 * @param episode             The episode the turn belongs to.
 * @param turn                The turn.
 * @param allow_external_web  Accepts a turn that depends on external web content.
 * @param sample_type         Receives the type when the turn is selected.
 * @param reasons             Receives the reasons, empty when selected.
 * @return 1 when the turn is selected, 0 when it is not; -1 with a pending error.
 * @exception ValueError when the episode's mutation generation is not a number.
 */

int sft_selection_policy_select(struct sft_selection_policy *self,
				const struct training_episode *episode,
				const struct training_turn *turn, bool allow_external_web,
				enum sft_sample_type *sample_type, struct sp_strv **reasons)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_set *labels = sp_set_from_strv(turn->labels);
	struct sp_strv *bad = sp_strv_new();
	const char *role = sp_lower(turn->role ? turn->role : "");
	const char *final;
	bool is_final;
	size_t i;

	*reasons = sp_strv_new();

	if (!sp_streq(spv_as_str(spv_get(episode->training_metadata, "eligibility")),
		      training_eligibility_str(TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE)))
		sp_strv_push(found, "episode_not_positive");

	if (!turn->primary_candidate || sp_streq(role, "explorer") || sp_streq(role, "reviewer"))
		sp_strv_push(found, "auxiliary_turn");

	for (i = 0; i < turn->labels->len; i++) {
		const char *label = turn->labels->items[i];
		const char *reason;

		if (!sp_set_has(sft_selection_policy_bad_labels(), label))
			continue;

		reason = static_cast<const char*>(sp_map_get(sft_selection_policy_reason_names(), label));

		if (!sp_strv_contains(bad, reason ? reason : label))
			sp_strv_push(bad, reason ? reason : label);
	}

	sp_strv_extend(found, sp_strv_sorted(bad));

	if ((turn->error && turn->error[0]) || sp_streq(turn->stop_reason, "error") ||
	    sp_streq(turn->stop_reason, "max_tokens") || sp_streq(turn->stop_reason, "refusal"))
		sp_strv_push(found, "invalid_model_turn");

	if (sp_strv_contains(turn->provenance,
			     training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB)) &&
	    !allow_external_web)
		sp_strv_push(found, "external_web_dependency");

	if (found->len) {
		*reasons = sp_strv_unique(found);

		return 0;
	}

	if (turn->tool_calls->len) {
		bool useful = false;

		for (i = 0; i < turn->tool_calls->len; i++) {
			const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

			if (!sp_streq(call->status, "ok") && !sp_streq(call->status, "success")) {
				*reasons = sp_strv_of("failed_action", NULL);

				return 0;
			}
		}

		/*
		 * A recovery is only a good example if it actually got somewhere:
		 * either it made progress, or it was purely looking, which is the
		 * reasonable thing to do straight after a failure.
		 */

		if (sp_set_has(labels, "recovery_after_failure") && turn->recovers_turn_ids->len) {
			bool progress = false;

			for (i = 0; i < turn->labels->len; i++) {
				const char *label = turn->labels->items[i];

				if (strcmp(label, "recovery_after_failure") != 0 &&
				    sp_set_has(sft_selection_policy_useful_labels(), label))
					progress = true;
			}

			if (progress || only_reads(turn)) {
				*sample_type = SFT_SAMPLE_TYPE_RECOVERY_ACTION;

				return 1;
			}

			*reasons = sp_strv_of("insufficient_recovery_progress", NULL);

			return 0;
		}

		if (sp_set_has(labels, "grounded_mutation")) {
			*sample_type = SFT_SAMPLE_TYPE_MUTATION_ACTION;

			return 1;
		}

		if (sp_set_has(labels, "verification_action") ||
		    sp_set_has(labels, "meaningful_verification")) {
			if (turn->verification_generation &&
			    !spv_eq(turn->verification_generation,
				    spv_int(turn->mutation_generation_after))) {
				*reasons = sp_strv_of("stale_verification", NULL);

				return 0;
			}

			*sample_type = SFT_SAMPLE_TYPE_VERIFICATION_ACTION;

			return 1;
		}

		/*
		 * Reading and searching are always defensible; anything else has
		 * to have been labelled useful by something that observed it.
		 */

		for (i = 0; i < turn->labels->len; i++) {
			if (sp_set_has(sft_selection_policy_useful_labels(), turn->labels->items[i]))
				useful = true;
		}

		if (useful || only_reads(turn)) {
			*sample_type = SFT_SAMPLE_TYPE_TOOL_ACTION;

			return 1;
		}

		*reasons = sp_strv_of("insufficient_progress_evidence", NULL);

		return 0;
	}

	final = spv_as_str(spv_get(episode->outcome, "final_response"));
	is_final = sp_set_has(labels, "final_success") ||
		   (sp_strip(turn->assistant_output)[0] && final &&
		    strcmp(turn->assistant_output, final) == 0);

	/*
	 * A final answer is only exemplary if the task it concluded actually
	 * succeeded, which is what the four checks below establish.
	 */

	if (is_final && sp_strip(turn->assistant_output)[0]) {
		const sp_val *outcome = episode->outcome;
		sp_val *generation = spv_get(episode->execution, "mutation_generation");
		int64_t mutation = 0;
		bool mutated;

		if (!sp_streq(spv_as_str(spv_get(outcome, "terminal_task_status")), "completed")) {
			*reasons = sp_strv_of("task_not_completed", NULL);

			return 0;
		}

		if (spv_truthy(spv_get(outcome, "unresolved_failures"))) {
			*reasons = sp_strv_of("unresolved_failure", NULL);

			return 0;
		}

		if (spv_truthy(generation) && to_int(generation, &mutation) < 0)
			return -1;

		mutated = mutation > 0;

		if (mutated && !sp_streq(spv_as_str(spv_get(outcome, "verification_status")),
					 "verified")) {
			*reasons = sp_strv_of("unverified", NULL);

			return 0;
		}

		if (mutated && !sp_streq(spv_as_str(spv_get(outcome, "checkpoint_status")),
					 "finalized")) {
			*reasons = sp_strv_of("checkpoint_not_finalized", NULL);

			return 0;
		}

		*sample_type = SFT_SAMPLE_TYPE_FINAL_RESPONSE;

		return 1;
	}

	*reasons = sp_strv_of("not_a_selected_target_type", NULL);

	return 0;
}

/**
 * @brief Creates a builder over a training store.
 *
 * @param store             The store; open one first to build from a path.
 * @param configuration     NULL for the default configuration.
 * @param redaction_policy  NULL for the policy of the process environment.
 * @param selection_policy  NULL for the standard policy.
 * @return The builder; NULL with a pending error.
 * @exception ValueError when the configuration is invalid.
 */

struct sft_dataset_builder *sft_dataset_builder_new(
	struct training_store *store, struct sft_export_configuration *configuration,
	struct training_redaction_policy *redaction_policy,
	struct sft_selection_policy *selection_policy)
{
	struct sft_dataset_builder *self = SP_NEW(struct sft_dataset_builder);

	self->store = store;
	self->configuration = configuration ? configuration : sft_export_configuration_new();

	if (sft_export_configuration_validate(self->configuration) < 0)
		return NULL;

	if (split_configuration_validate(self->configuration->split) < 0)
		return NULL;

	self->redaction_policy = redaction_policy
					 ? redaction_policy
					 : training_redaction_policy_from_environment(NULL);
	self->selection_policy = selection_policy ? selection_policy : sft_selection_policy_new();

	return self;
}

/**
 * @brief Reads the checksum sidecar of a stored episode.
 *
 * @param self        The builder.
 * @param episode_id  The episode.
 * @return The 64 hex digit checksum; NULL with a pending error.
 * @exception SFTDatasetError when the sidecar is missing or malformed.
 */

static const char *source_checksum(struct sft_dataset_builder *self, const char *episode_id)
{
	char *path = sp_path_div(self->store->episodes, sp_cat(episode_id, ".sha256", NULL), NULL);
	char *value = sp_fs_read_text(path);

	if (!value) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<const char*>(sp_raise(&SFTDatasetError, "missing source checksum for %s", episode_id));
	}

	value = sp_strip(value);

	if (!sp_re_fullmatch_p("[0-9a-f]{64}", 0, value))
		return static_cast<const char*>(sp_raise(&SFTDatasetError, "malformed source checksum for %s", episode_id));

	return value;
}

/**
 * @brief Tells whether the configured profile wants this kind of sample at all.
 *
 * @param self         The builder.
 * @param sample_type  The kind of sample.
 * @return True when the profile keeps it.
 */

static bool profile_allows(struct sft_dataset_builder *self, enum sft_sample_type sample_type)
{
	const char *profile = self->configuration->profile;

	if (sp_streq(profile, export_profile_str(EXPORT_PROFILE_FINAL_RESPONSE_ONLY)))
		return sample_type == SFT_SAMPLE_TYPE_FINAL_RESPONSE;

	if (sp_streq(profile, export_profile_str(EXPORT_PROFILE_AGENT_TOOL_USE)))
		return sample_type != SFT_SAMPLE_TYPE_FINAL_RESPONSE;

	return true;
}

/**
 * @brief Tells whether a turn's context holds tool calls or tool results.
 *
 * @param turn  The turn.
 * @return True when the turn called a tool or saw a tool block.
 */

static bool has_tool_context(const struct training_turn *turn)
{
	sp_val *message;

	if (turn->tool_calls->len)
		return true;

	SPV_LIST_FOREACH(turn->messages, message) {
		sp_val *block;

		SPV_LIST_FOREACH(spv_get(message, "content"), block) {
			const char *type = spv_as_str(spv_get(block, "type"));

			if (spv_is_dict(block) &&
			    (sp_streq(type, "tool_use") || sp_streq(type, "tool_result")))
				return true;
		}
	}

	return false;
}

/**
 * @brief Gives the sorted strings two lists have in common.
 *
 * @param a  First list.
 * @param b  Second list.
 * @return The distinct strings of a also in b, sorted.
 */

static struct sp_strv *common_sorted(const struct sp_strv *a, const struct sp_strv *b)
{
	struct sp_set *shared = sp_set_new();
	size_t i;

	for (i = 0; a && i < a->len; i++) {
		if (sp_strv_contains(b, a->items[i]))
			sp_set_add(shared, a->items[i]);
	}

	return sp_set_sorted(shared);
}

/**
 * @brief Builds the sample of one selected turn.
 *
 * @param self         The builder.
 * @param episode      The episode.
 * @param turn         The selected turn.
 * @param sample_type  What the turn teaches.
 * @param checksum     Checksum of the source episode.
 * @return The sample; NULL with a pending error.
 * @exception SFTDatasetError when the tool view is missing or the sample is malformed.
 */

static struct sft_sample *make_sample(struct sft_dataset_builder *self,
				      const struct training_episode *episode,
				      const struct training_turn *turn,
				      enum sft_sample_type sample_type, const char *checksum)
{
	struct sft_sample *sample;
	struct sp_strv *flags = sp_strv_new();
	struct sp_strv *superseded;
	enum length_status length_status;
	enum review_status review = REVIEW_STATUS_AUTO_APPROVED;
	sp_val *snapshot;
	sp_val *tools;
	sp_val *context;
	sp_val *target;
	sp_val *payload;
	sp_val *redaction = NULL;
	sp_val *messages;
	sp_val *trainer;
	sp_val *identity;
	sp_val *harness;
	char *unredacted_target;
	char *fingerprint;
	char *split_group;
	bool target_changed;
	int64_t budget;
	int64_t chars;
	int64_t approx_tokens;
	size_t i;

	snapshot = spv_get(episode->tool_views, turn->tool_view_hash);

	if (!snapshot)
		return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "selected turn references a missing tool view"));

	tools = (turn->tools_enabled || has_tool_context(turn))
			? sft_dataset_openai_tools(snapshot) : spv_list();

	if (!tools)
		return NULL;

	context = sft_dataset_openai_context(turn);

	if (!context)
		return NULL;

	target = sft_dataset_target_message(turn);

	/*
	 * Kept for comparison: redacting the context is harmless, but redacting
	 * the target changes what would be trained on, and is flagged below.
	 */

	unredacted_target = sft_dataset_canonical_bytes(target);
	spv_append(context, target);
	payload = training_redaction_policy_redact(
		self->redaction_policy,
		spv_dict_of("messages", context, "tools", tools, NULL), &redaction);
	messages = spv_get(payload, "messages");
	tools = spv_get(payload, "tools");
	target = spv_at(messages, -1);
	target_changed = strcmp(sft_dataset_canonical_bytes(target), unredacted_target) != 0;

	if (sft_dataset_validate_structure(messages, tools, (int64_t)spv_len(messages) - 1,
					   false) < 0)
		return NULL;

	budget = self->configuration->max_approximate_tokens;

	/*
	 * A final answer may rest on any earlier read, and training it on a
	 * context whose evidence was cut teaches citations from nothing. A
	 * tool-call target depends on the latest results, which are kept.
	 */

	if (approximate_tokens(messages, tools) > budget && self->configuration->trim_tool_context &&
	    sample_type != SFT_SAMPLE_TYPE_FINAL_RESPONSE) {
		sp_val *fitted = sft_dataset_trim_tool_context(
			messages, tools, budget, self->configuration->kept_recent_tool_results, NULL);

		if (fitted) {
			messages = fitted;

			if (sft_dataset_validate_structure(messages, tools,
							   (int64_t)spv_len(messages) - 1, false) < 0)
				return NULL;

			sp_strv_push(flags, "context_trimmed");
		}
	}

	trainer = spv_dict_of("messages", messages, "tools", tools, NULL);
	chars = (int64_t)sp_cplen(sft_dataset_canonical_bytes(trainer));
	approx_tokens = approximate_tokens(messages, tools);
	length_status = approx_tokens > budget ? LENGTH_STATUS_OVERLONG : LENGTH_STATUS_EXPORTABLE;

	if (target_changed) {
		sp_strv_push(flags, "target_redacted");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	} else if (spv_as_int(spv_get(redaction, "redaction_count"), 0)) {
		sp_strv_push(flags, "input_redacted");
	}

	superseded = common_sorted(turn->memory_provenance_ids,
				   self->configuration->superseded_memory_ids);

	if (superseded->len) {
		sp_strv_push(flags, "superseded_memory");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	if (length_status == LENGTH_STATUS_OVERLONG) {
		sp_strv_push(flags, "overlong");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	/*
	 * The fingerprint covers only what a trainer would see, so two turns
	 * producing the same example deduplicate against each other. The sample
	 * id additionally names its source, so provenance survives.
	 */

	fingerprint = sft_dataset_hash(trainer);
	split_group = training_splits_split_group_for_episode(episode);
	identity = spv_dict_of("schema", spv_int(SFT_DATASET_SFT_SCHEMA_VERSION),
			       "episode", spv_str(episode->episode_id),
			       "turn", spv_str(turn->turn_id),
			       "fingerprint", spv_str(fingerprint),
			       "policy", spv_int(self->selection_policy->version),
			       NULL);

	sample = sft_sample_new();
	sample->sample_id = sp_cat("sft_", sp_slice(sft_dataset_hash(identity), 0, 32), NULL);
	sample->episode_id = episode->episode_id;
	sample->source_turn_id = turn->turn_id;
	sample->task_id = episode->task_id;
	sample->split_group_id = split_group;
	sample->schema_version = SFT_DATASET_SFT_SCHEMA_VERSION;
	sample->messages = messages;
	sample->tools = tools;
	sample->target = target;
	sample->target_message_index = (int64_t)spv_len(messages) - 1;
	sample->sample_type = sft_sample_type_str(sample_type);
	sample->source_labels = sp_strv_copy(turn->labels);
	sample->task_outcome = text_of(get_or(episode->outcome, "terminal_task_status",
					      spv_str("")));
	sample->verification_state = text_of(get_or(episode->outcome, "verification_status",
						    spv_str("")));
	sample->mutation_generation = turn->mutation_generation_after;

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

		if (call->action_id && call->action_id[0])
			sp_strv_push(sample->tool_action_ids, call->action_id);
	}

	sample->recovery_turn_ids = sp_strv_copy(turn->recovers_turn_ids);
	sample->provenance_classes = sp_strv_copy(turn->provenance);
	sample->memory_provenance_ids = sp_strv_copy(turn->memory_provenance_ids);
	sample->redaction_status = spv_copy(redaction);
	spv_set(sample->redaction_status, "target_changed", spv_bool(target_changed));
	sample->quality_gates_passed = sp_strv_of("positive_episode", "primary_turn",
						  "structure_valid", "external_policy",
						  "export_redaction_applied", NULL);

	if (!target_changed)
		sp_strv_push(sample->quality_gates_passed, "target_unmodified");

	sample->review_status = review_status_str(review);
	sample->review_flags = flags;
	sample->length_status = length_status_str(length_status);
	sample->character_count = chars;
	sample->token_count = approx_tokens;
	sample->token_count_kind = "approximate";
	sample->message_count = (int64_t)spv_len(messages);
	sample->tool_schema_size = spv_len(tools)
					   ? (int64_t)strlen(sft_dataset_canonical_bytes(tools)) : 0;
	sample->source_episode_checksum = checksum;
	harness = spv_get(episode->provenance, "harness_git_commit");
	sample->harness_commit = spv_truthy(harness) ? text_of(harness) : NULL;
	sample->tool_view_hash = turn->tool_view_hash;
	sample->system_prompt_hash = text_of(get_or(episode->provenance, "system_prompt_hash",
						    spv_str("")));
	sample->fingerprint = fingerprint;
	sample->split = split_configuration_assign(self->configuration->split, split_group);

	return sample;
}

/**
 * @brief Builds the operator's corrected answer as a final-response target.
 *
 * @param self        The builder.
 * @param episode     The corrected episode.
 * @param correction  The corrected answer.
 * @param checksum    Checksum of the source episode.
 * @return The sample; NULL with a pending error.
 * @exception SFTDatasetError when the episode has no answering turn or the
 *            sample is malformed.
 */

static struct sft_sample *correction_sample(struct sft_dataset_builder *self,
					    const struct training_episode *episode,
					    const char *correction, const char *checksum)
{
	struct training_turn *turn = training_data_answer_turn(episode);
	struct training_turn *corrected;
	struct sft_sample *sample;

	if (!turn)
		return static_cast<struct sft_sample*>(sp_raise(&SFTDatasetError, "a corrected episode has no answering turn"));

	corrected = SP_NEW(struct training_turn);
	*corrected = *turn;
	corrected->turn_id = sp_cat(turn->turn_id, ":correction", NULL);
	corrected->assistant_output = correction;
	corrected->tool_calls = sp_vec_new();
	sample = make_sample(self, episode, corrected, SFT_SAMPLE_TYPE_FINAL_RESPONSE, checksum);

	if (!sample)
		return NULL;

	sample->review_flags = sp_strv_copy(sample->review_flags);
	sp_strv_push(sample->review_flags, "operator_correction");
	sample->quality_gates_passed = sp_strv_copy(sample->quality_gates_passed);
	sp_strv_push(sample->quality_gates_passed, "operator_correction");

	return sample;
}

/**
 * @brief Adds to one count of a counter dict; the key exists afterwards even for 0.
 *
 * @param counter  Dict of key -> int.
 * @param key      The key.
 * @param n        How much to add.
 */

static void counter_add(sp_val *counter, const char *key, int64_t n)
{
	spv_set(counter, key, spv_int(spv_get_int(counter, key, 0) + n));
}

/**
 * @brief Copies a dict with its keys in code-point order.
 *
 * @param d  The dict.
 * @return The sorted copy.
 */

static sp_val *sorted_dict(const sp_val *d)
{
	struct sp_strv *keys = sp_strv_sorted(spv_keys(d));
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_set(out, keys->items[i], spv_get(d, keys->items[i]));

	return out;
}

/**
 * @brief Orders manifest entries by episode identifier.
 *
 * @param a    First entry, a dict.
 * @param b    Second entry, a dict.
 * @param ctx  Unused.
 * @return The comparison of the str() of their "episode_id".
 */

static int by_episode_id(const void *a, const void *b, void *ctx)
{
	return strcmp(text_of(spv_get(static_cast<const sp_val*>(a), "episode_id")), text_of(spv_get(static_cast<const sp_val*>(b), "episode_id")));
}

/**
 * @brief Orders samples by sample identifier.
 *
 * @param a    First sample.
 * @param b    Second sample.
 * @param ctx  Unused.
 * @return The comparison of their identifiers.
 */

static int by_sample_id(const void *a, const void *b, void *ctx)
{
	return strcmp(((const struct sft_sample *)a)->sample_id,
		      ((const struct sft_sample *)b)->sample_id);
}

/**
 * @brief Adds a split to the set kept for one key of a leakage map.
 *
 * @param map    Key -> struct sp_set * of splits.
 * @param key    The key.
 * @param split  The split.
 */

static void add_split(struct sp_map *map, const char *key, const char *split)
{
	struct sp_set *set = static_cast<struct sp_set*>(sp_map_get(map, key));

	if (!set) {
		set = sp_set_new();
		sp_map_set(map, key, set);
	}

	sp_set_add(set, split);
}

/**
 * @brief Tells whether any key of a leakage map has more than one split.
 *
 * @param map  Key -> struct sp_set * of splits.
 * @return True when some key spans splits.
 */

static bool leaks(const struct sp_map *map)
{
	const char *key;
	void *set;

	SP_MAP_FOREACH(map, key, set) {
		(void)key;

		if (sp_set_len(static_cast<const struct sp_set*>(set)) > 1)
			return true;
	}

	return false;
}

/**
 * @brief Refuses samples whose episode, split group or content spans splits.
 *
 * @param samples  struct sft_sample *
 * @return 0; -1 with a pending SFTDatasetError.
 */

static int check_leakage(const struct sp_vec *samples)
{
	struct sp_map *episode_splits = sp_map_new();
	struct sp_map *group_splits = sp_map_new();
	struct sp_map *fingerprint_splits = sp_map_new();
	size_t i;

	for (i = 0; i < samples->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(samples->items[i]);

		add_split(episode_splits, sample->episode_id, sample->split);
		add_split(group_splits, sample->split_group_id, sample->split);
		add_split(fingerprint_splits, sample->fingerprint, sample->split);
	}

	if (leaks(episode_splits))
		return SP_RAISE_INT(&SFTDatasetError, "episode leakage across splits");

	if (leaks(group_splits))
		return SP_RAISE_INT(&SFTDatasetError, "split-group leakage across splits");

	if (leaks(fingerprint_splits))
		return SP_RAISE_INT(&SFTDatasetError, "exact duplicate leakage across splits");

	return 0;
}

/**
 * @brief Compares two integers, for sorting the context lengths.
 *
 * @param a    First integer, stored in the pointer.
 * @param b    Second integer, stored in the pointer.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_int(const void *a, const void *b, void *ctx)
{
	intptr_t x = (intptr_t)a;
	intptr_t y = (intptr_t)b;

	return x < y ? -1 : (x > y ? 1 : 0);
}

/**
 * @brief Picks a percentile of the sorted context lengths.
 *
 * @param lengths  Sorted lengths, stored in the pointers.
 * @param p        The fraction, 0.5 for the median.
 * @return The length; 0 when there is none.
 */

static int64_t percentile(const struct sp_vec *lengths, double p)
{
	int64_t last;
	int64_t at;

	if (!lengths->len)
		return 0;

	last = (int64_t)lengths->len - 1;
	at = (int64_t)((double)last * p);

	return (int64_t)(intptr_t)lengths->items[at < last ? at : last];
}

/**
 * @brief Builds the quality report of a build.
 *
 * @param episodes    Dict of episode counts.
 * @param considered  Number of turns considered.
 * @param candidates  struct sft_sample *: every candidate before deduplication.
 * @param unique      struct sft_sample *: the unique candidates.
 * @param approved    struct sft_sample *: what ships.
 * @param exclusions  Dict of exclusion counts.
 * @param projects    Dict of the episodes represented per project.
 * @return The report dict.
 */

static sp_val *quality_report(const sp_val *episodes, int64_t considered,
			      const struct sp_vec *candidates, const struct sp_vec *unique,
			      const struct sp_vec *approved, const sp_val *exclusions,
			      const sp_val *projects)
{
	sp_val *review = spv_dict();
	sp_val *types = spv_dict();
	sp_val *splits = spv_dict();
	sp_val *tools = spv_dict();
	struct sp_vec *lengths = sp_vec_new();
	int64_t trimmed = 0;
	int64_t minimum = 0;
	int64_t maximum = 0;
	size_t i;

	for (i = 0; i < unique->len; i++) {
		const struct sft_sample *item = static_cast<const struct sft_sample*>(unique->items[i]);

		counter_add(review, item->review_status, 1);
		sp_vec_push(lengths, (void *)(intptr_t)item->token_count);
	}

	for (i = 0; i < approved->len; i++) {
		const struct sft_sample *item = static_cast<const struct sft_sample*>(approved->items[i]);
		sp_val *message;

		counter_add(types, item->sample_type, 1);
		counter_add(splits, item->split, 1);

		SPV_LIST_FOREACH(item->messages, message) {
			sp_val *call;

			if (!sp_streq(spv_as_str(spv_get(message, "role")), "assistant"))
				continue;

			SPV_LIST_FOREACH(spv_get(message, "tool_calls"), call) {
				counter_add(tools, text_of(spv_get(spv_get(call, "function"), "name")),
					    1);
			}
		}

		if (sp_strv_contains(item->review_flags, "context_trimmed"))
			trimmed++;
	}

	sp_vec_sort(lengths, by_int, NULL);

	if (lengths->len) {
		minimum = (int64_t)(intptr_t)lengths->items[0];
		maximum = (int64_t)(intptr_t)lengths->items[lengths->len - 1];
	}

	return spv_dict_of(
		"episodes", spv_copy(episodes),
		"turn_candidates", spv_dict_of(
			"considered", spv_int(considered),
			"selected_before_dedup", spv_int((int64_t)candidates->len),
			"selected", spv_int((int64_t)approved->len),
			"rejected", spv_int(considered - (int64_t)approved->len), NULL),
		"selected_sample_types", sorted_dict(types),
		"exclusion_reasons", sorted_dict(exclusions),
		"review_status", sorted_dict(review),
		"distribution", spv_dict_of(
			"projects_corpora", sorted_dict(projects),
			"tool_names", sorted_dict(tools),
			"target_types", sorted_dict(types),
			"split_sizes", sorted_dict(splits),
			"context_lengths", spv_dict_of(
				"count", spv_int((int64_t)lengths->len),
				"minimum", spv_int(minimum),
				"median", spv_int(percentile(lengths, .5)),
				"p95", spv_int(percentile(lengths, .95)),
				"maximum", spv_int(maximum),
				"kind", spv_str("approximate_tokens"), NULL),
			NULL),
		"context_trimmed", spv_int(trimmed),
		"small_sample_warning", spv_bool(approved->len < 100),
		NULL);
}

/**
 * @brief Counts the drafts of episodes still being recorded.
 *
 * @param self  The builder.
 * @return The number of draft files; -1 with a pending error.
 */

static int64_t count_drafts(struct sft_dataset_builder *self)
{
	struct sp_strv *drafts = sp_fs_glob(self->store->drafts, "*.json");

	return drafts ? (int64_t)drafts->len : -1;
}

/**
 * @brief Records the turns of one stored episode as candidates, or as rejections.
 *
 * @param self        The builder.
 * @param episode     The episode.
 * @param checksum    Its checksum.
 * @param corrected   Its answering turn when the operator corrected it, else NULL.
 * @param candidates  struct sft_sample *, appended to.
 * @param rejections  Dict of rejection counts, updated.
 * @return 0; -1 with a pending error.
 */

static int select_turns(struct sft_dataset_builder *self, const struct training_episode *episode,
			const char *checksum, const struct training_turn *corrected,
			struct sp_vec *candidates, sp_val *rejections)
{
	size_t i;
	size_t j;

	for (i = 0; i < episode->turns->len; i++) {
		const struct training_turn *turn = static_cast<const struct training_turn*>(episode->turns->items[i]);
		enum sft_sample_type sample_type = SFT_SAMPLE_TYPE_TOOL_ACTION;
		struct sp_strv *reasons = NULL;
		struct sft_sample *sample;
		int selected;

		/*
		 * The answer the operator corrected is replaced by the correction;
		 * it is not a target of its own.
		 */

		if (corrected && sp_streq(turn->turn_id, corrected->turn_id)) {
			counter_add(rejections, "operator_corrected", 1);
			continue;
		}

		selected = sft_selection_policy_select(self->selection_policy, episode, turn,
						       self->configuration->allow_external_web,
						       &sample_type, &reasons);

		if (selected < 0)
			return -1;

		if (!selected) {
			if (!reasons->len)
				reasons = sp_strv_of("policy_rejected", NULL);

			for (j = 0; j < reasons->len; j++)
				counter_add(rejections, reasons->items[j], 1);

			continue;
		}

		if (!profile_allows(self, sample_type)) {
			counter_add(rejections, "profile_filtered", 1);
			continue;
		}

		sample = make_sample(self, episode, turn, sample_type, checksum);

		if (!sample) {
			if (!sp_err_is(&SFTDatasetError))
				return -1;

			sp_err_clear();
			counter_add(rejections, "malformed", 1);
			continue;
		}

		sp_vec_push(candidates, sample);
	}

	return 0;
}

/**
 * @brief Registers the tool views of an episode after checking their hashes.
 *
 * @param episode       The episode.
 * @param tool_schemas  Dict of view hash -> snapshot, updated.
 * @return 0; -1 with a pending SFTDatasetError.
 */

static int register_tool_views(const struct training_episode *episode, sp_val *tool_schemas)
{
	const char *view_hash;
	sp_val *snapshot;

	SPV_DICT_FOREACH(episode->tool_views, view_hash, snapshot) {
		sp_val *existing;

		if (!sp_streq(sft_dataset_hash(snapshot), view_hash))
			return SP_RAISE_INT(&SFTDatasetError, "captured tool-view hash mismatch");

		/*
		 * Two different schema sets under one hash would make every
		 * sample referencing it ambiguous.
		 */

		existing = spv_setdefault(tool_schemas, view_hash, snapshot);

		if (!sp_streq(sft_dataset_hash(existing), sft_dataset_hash(snapshot)))
			return SP_RAISE_INT(&SFTDatasetError, "tool-view hash collision");
	}

	return 0;
}

/**
 * @brief Curates every exportable sample the stored episodes support.
 *
 * @param self  The builder.
 * @return The result; NULL with a pending error.
 * @exception SFTDatasetError when a source episode or its checksum is corrupt,
 *            a tool view does not match its hash, or an episode, a split
 *            group or an exact duplicate spans more than one split.
 */

struct sft_build_result *sft_dataset_builder_build(struct sft_dataset_builder *self)
{
	struct sft_build_result *result = sft_build_result_new();
	struct sp_vec *candidates = sp_vec_new();
	struct sp_vec *metadata;
	struct sp_vec *sorted;
	struct sp_vec *unique = sp_vec_new();
	struct sp_vec *approved = sp_vec_new();
	struct sp_map *verdicts;
	struct sp_map *corrections;
	sp_val *episode_counts = spv_dict();
	sp_val *rejections = spv_dict();
	sp_val *projects = spv_dict();
	sp_val *by_fingerprint = spv_dict();
	sp_val *duplicate_sources = spv_dict();
	int64_t considered = 0;
	int64_t drafts;
	size_t i;

	counter_add(episode_counts, "finalized", 0);
	counter_add(episode_counts, "positive", 0);
	counter_add(episode_counts, "failure", 0);
	counter_add(episode_counts, "incomplete", 0);
	counter_add(episode_counts, "excluded", 0);
	drafts = count_drafts(self);

	if (drafts < 0)
		return NULL;

	spv_set_int(episode_counts, "incomplete", drafts);
	metadata = training_store_iterate_metadata(self->store, NULL);

	if (!metadata)
		return NULL;

	metadata = sp_vec_copy(metadata);
	sp_vec_sort(metadata, by_episode_id, NULL);
	verdicts = training_store_operator_verdicts(self->store);

	if (!verdicts)
		return NULL;

	corrections = training_store_operator_corrections(self->store);

	if (!corrections)
		return NULL;

	for (i = 0; i < metadata->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(metadata->items[i]);
		const char *episode_id = text_of(get_or(item, "episode_id", spv_str("")));
		const char *eligibility;
		const char *eligibility_key = NULL;
		const char *checksum;
		const char *project;
		const char *correction;
		const struct training_turn *corrected = NULL;
		struct training_episode *episode;
		sp_val *project_value;

		episode = training_store_load_episode(self->store, episode_id);

		if (!episode) {
			if (sp_err_is(&TrainingStoreError))
				return static_cast<struct sft_build_result*>(sp_raise(&SFTDatasetError, "corrupt source episode %s: %s",
						episode_id, sp_err_msg()));

			return NULL;
		}

		checksum = source_checksum(self, episode_id);

		if (!checksum)
			return NULL;

		if (!sp_streq(checksum, text_of(get_or(item, "checksum", spv_str("")))))
			return static_cast<struct sft_build_result*>(sp_raise(&SFTDatasetError, "source manifest checksum mismatch: %s",
					episode_id));

		spv_set_str(result->source_checksums, episode_id, checksum);
		counter_add(episode_counts, "finalized", 1);
		eligibility = text_of(get_or(episode->training_metadata, "eligibility",
					     spv_str("")));

		if (sp_streq(eligibility, "positive_candidate"))
			eligibility_key = "positive";
		else if (sp_streq(eligibility, "failure_trajectory"))
			eligibility_key = "failure";
		else if (sp_streq(eligibility, "incomplete"))
			eligibility_key = "incomplete";
		else if (sp_streq(eligibility, "excluded"))
			eligibility_key = "excluded";

		if (eligibility_key)
			counter_add(episode_counts, eligibility_key, 1);

		project_value = spv_get(episode->provenance, "project");
		project = spv_truthy(project_value) ? text_of(project_value) : "unknown";
		considered += (int64_t)episode->turns->len;

		if (self->configuration->project_filters->len &&
		    !sp_strv_contains(self->configuration->project_filters, project)) {
			counter_add(rejections, "project_filtered", (int64_t)episode->turns->len);
			continue;
		}

		/*
		 * The operator's corrected answer is a target over the context of
		 * the answer it replaces, whatever became of the rest.
		 */

		correction = static_cast<const char*>(sp_map_get(corrections, episode_id));

		if (sp_map_has(corrections, episode_id)) {
			struct sft_sample *sample = correction_sample(self, episode, correction,
								      checksum);

			if (sample) {
				sp_vec_push(candidates, sample);
			} else {
				if (!sp_err_is(&SFTDatasetError))
					return NULL;

				sp_err_clear();
				counter_add(rejections, "malformed", 1);
			}
		}

		/*
		 * An answer the operator called bad is never a target, whatever
		 * the automatic labels say.
		 */

		if (sp_streq(static_cast<const char*>(sp_map_get(verdicts, episode_id)), "bad")) {
			counter_add(rejections, "operator_rejected", (int64_t)episode->turns->len);
			continue;
		}

		counter_add(projects, project, 1);

		if (register_tool_views(episode, result->tool_schemas) < 0)
			return NULL;

		if (sp_map_has(corrections, episode_id))
			corrected = training_data_answer_turn(episode);

		if (select_turns(self, episode, checksum, corrected, candidates, rejections) < 0)
			return NULL;
	}

	/*
	 * Sorted by id so the survivor of a duplicate group is always the same
	 * one, whatever order the store was walked in.
	 */

	sorted = sp_vec_copy(candidates);
	sp_vec_sort(sorted, by_sample_id, NULL);

	for (i = 0; i < sorted->len; i++) {
		struct sft_sample *sample = static_cast<struct sft_sample*>(sorted->items[i]);
		struct sft_sample *existing = static_cast<struct sft_sample*>(spv_as_ptr(spv_get(by_fingerprint,
								 sample->fingerprint)));
		sp_val *sources;

		if (!existing) {
			spv_set(by_fingerprint, sample->fingerprint, spv_ptr(sample, "sft_sample"));
			sp_vec_push(unique, sample);
			continue;
		}

		counter_add(rejections, "duplicate", 1);
		sources = spv_setdefault(duplicate_sources, existing->sample_id, spv_list());
		spv_append(sources, spv_dict_of("episode_id", spv_str(sample->episode_id),
						"turn_id", spv_str(sample->source_turn_id), NULL));
	}

	if (check_leakage(unique) < 0)
		return NULL;

	/*
	 * Approved is what ships; unique is kept whole so the report can account
	 * for everything that was held back and why.
	 */

	for (i = 0; i < unique->len; i++) {
		struct sft_sample *item = static_cast<struct sft_sample*>(unique->items[i]);

		if (sp_streq(item->review_status, review_status_str(REVIEW_STATUS_AUTO_APPROVED)) &&
		    sp_streq(item->length_status, length_status_str(LENGTH_STATUS_EXPORTABLE)))
			sp_vec_push(approved, item);
	}

	for (i = 0; i < unique->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(unique->items[i]);

		if (sp_strv_contains(sample->review_flags, "target_redacted"))
			counter_add(rejections, "secret_redaction_quarantine", 1);

		if (sp_strv_contains(sample->review_flags, "overlong"))
			counter_add(rejections, "overlong", 1);

		if (sp_strv_contains(sample->review_flags, "superseded_memory"))
			counter_add(rejections, "superseded_memory", 1);
	}

	result->samples = approved;
	result->all_samples = unique;
	result->report = quality_report(episode_counts, considered, candidates, unique, approved,
					rejections, projects);
	result->duplicate_sources = duplicate_sources;

	return result;
}

/**
 * @brief Writes a file once; an identical existing file is accepted.
 *
 * @param path     The file.
 * @param content  What it must hold.
 * @return 0; -1 with a pending error.
 * @exception SFTDatasetError when the file exists with other content.
 * @exception OSError when it cannot be read or written.
 */

static int immutable_write(const char *path, const char *content)
{
	size_t len = strlen(content);
	int fd;
	int rc;

	if (sp_fs_exists(path)) {
		struct sp_bytes *existing = sp_fs_read_bytes(path);

		if (!existing)
			return -1;

		if (existing->len != len || memcmp(existing->data, content, len) != 0)
			return SP_RAISE_INT(&SFTDatasetError, "immutable SFT artifact conflict: %s",
					    sp_path_name(path));

		return 0;
	}

	fd = sp_fd_open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);

	if (fd < 0)
		return -1;

	rc = sp_fd_write_all(fd, content, len);

	if (rc == 0)
		rc = sp_fd_fsync(fd);

	if (rc < 0) {
		struct sp_err_state *state = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(state);

		return -1;
	}

	return sp_fd_close(fd);
}

/**
 * @brief Creates the directories below datasets/sft of the store.
 *
 * @param self  The builder.
 * @param dirs  Receives the sample, schema and manifest directories.
 * @return 0; -1 with a pending error.
 */

static int sft_dirs(struct sft_dataset_builder *self, const char *dirs[3])
{
	char *root = sp_path_div(self->store->root, "datasets", "sft", NULL);
	size_t i;

	dirs[0] = sp_path_div(root, "samples", NULL);
	dirs[1] = sp_path_div(root, "schemas", NULL);
	dirs[2] = sp_path_div(root, "manifests", NULL);

	for (i = 0; i < 3; i++) {
		if (sp_fs_mkdir(dirs[i], 0700, true, true) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Derives and stores the candidates of one freshly finalized episode.
 *
 * Cheap and append-safe: it writes the immutable per-sample, per-schema and
 * per-episode files below datasets/sft in the store and never a trainer file.
 *
 * @param self     The builder.
 * @param episode  The stored episode.
 * @return Paths of the sample files; NULL with a pending error.
 * @exception SFTDatasetError when the source checksum is missing or malformed,
 *            a sample is malformed or a stored file differs from what would
 *            be written.
 * @exception OSError when a file cannot be written.
 */

struct sp_strv *sft_dataset_builder_persist_episode_candidates(
	struct sft_dataset_builder *self, const struct training_episode *episode)
{
	const char *checksum = source_checksum(self, episode->episode_id);
	struct sp_strv *written = sp_strv_new();
	sp_val *rows = spv_list();
	const char *dirs[3];
	const char *view_hash;
	sp_val *snapshot;
	char *manifest;
	size_t i;

	if (!checksum)
		return NULL;

	if (sft_dirs(self, dirs) < 0)
		return NULL;

	SPV_DICT_FOREACH(episode->tool_views, view_hash, snapshot) {
		char *path = sp_path_div(dirs[1], sp_cat(view_hash, ".json", NULL), NULL);

		if (immutable_write(path, sp_cat(sft_dataset_canonical_bytes(snapshot), "\n",
						 NULL)) < 0)
			return NULL;
	}

	for (i = 0; i < episode->turns->len; i++) {
		const struct training_turn *turn = static_cast<const struct training_turn*>(episode->turns->items[i]);
		enum sft_sample_type sample_type = SFT_SAMPLE_TYPE_TOOL_ACTION;
		struct sp_strv *reasons = NULL;
		struct sft_sample *sample;
		sp_val *value;
		char *path;
		int selected;

		selected = sft_selection_policy_select(self->selection_policy, episode, turn,
						       self->configuration->allow_external_web,
						       &sample_type, &reasons);

		if (selected < 0)
			return NULL;

		if (!selected)
			continue;

		sample = make_sample(self, episode, turn, sample_type, checksum);

		if (!sample)
			return NULL;

		value = sft_sample_to_val(sample);
		path = sp_path_div(dirs[0], sp_cat(sample->sample_id, ".json", NULL), NULL);

		if (immutable_write(path, sp_cat(sft_dataset_canonical_bytes(value), "\n",
						 NULL)) < 0)
			return NULL;

		sp_strv_push(written, path);
		spv_append(rows, spv_dict_of("sample_id", spv_str(sample->sample_id),
					     "checksum", spv_str(sft_dataset_hash(value)), NULL));
	}

	manifest = sp_path_div(dirs[2], sp_cat(episode->episode_id, ".json", NULL), NULL);

	if (immutable_write(manifest, sp_cat(sft_dataset_canonical_bytes(spv_dict_of(
			"schema_version", spv_int(SFT_DATASET_SFT_SCHEMA_VERSION),
			"episode_id", spv_str(episode->episode_id),
			"source_checksum", spv_str(checksum),
			"samples", rows, NULL)), "\n", NULL)) < 0)
		return NULL;

	return written;
}

/**
 * @brief Replaces a file by new content, unless it already holds exactly that.
 *
 * @param path     The file.
 * @param content  The content.
 * @param len      Its length in bytes.
 * @return 0; -1 with a pending OSError.
 */

static int write_deterministic(const char *path, const char *content, size_t len)
{
	char *temporary;
	int fd;
	int rc;

	if (sp_fs_exists(path)) {
		struct sp_bytes *existing = sp_fs_read_bytes(path);

		if (!existing)
			return -1;

		if (existing->len == len && memcmp(existing->data, content, len) == 0)
			return 0;
	}

	temporary = sp_path_with_name(path, sp_fmt(".%s.tmp-%lld", sp_path_name(path),
						   (long long)sp_os_getpid()));
	fd = sp_fd_open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0600);

	if (fd < 0)
		return -1;

	rc = sp_fd_write_all(fd, content, len);

	if (rc == 0)
		rc = sp_fd_fsync(fd);

	if (rc < 0) {
		struct sp_err_state *state = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(state);

		return -1;
	}

	if (sp_fd_close(fd) < 0)
		return -1;

	return sp_fs_replace(temporary, path);
}

/**
 * @brief Writes a text with write_deterministic().
 *
 * @param path  The file.
 * @param text  The content.
 * @return 0; -1 with a pending OSError.
 */

static int write_text(const char *path, const char *text)
{
	return write_deterministic(path, text, strlen(text));
}

/**
 * @brief Writes the immutable per-sample, per-schema and per-dataset files of a build.
 *
 * @param self        The builder.
 * @param result      The build.
 * @param dataset_id  The dataset identifier.
 * @return 0; -1 with a pending error.
 */

static int persist_build_artifacts(struct sft_dataset_builder *self,
				   const struct sft_build_result *result, const char *dataset_id)
{
	struct sp_strv *ids = sp_strv_new();
	const char *dirs[3];
	const char *view_hash;
	sp_val *snapshot;
	size_t i;

	if (sft_dirs(self, dirs) < 0)
		return -1;

	SPV_DICT_FOREACH(result->tool_schemas, view_hash, snapshot) {
		char *path = sp_path_div(dirs[1], sp_cat(view_hash, ".json", NULL), NULL);

		if (immutable_write(path, sp_cat(sft_dataset_canonical_bytes(snapshot), "\n",
						 NULL)) < 0)
			return -1;
	}

	for (i = 0; i < result->all_samples->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(result->all_samples->items[i]);
		char *path = sp_path_div(dirs[0], sp_cat(sample->sample_id, ".json", NULL), NULL);

		if (immutable_write(path, sp_cat(sft_dataset_canonical_bytes(
							 sft_sample_to_val(sample)), "\n", NULL)) < 0)
			return -1;

		sp_strv_push(ids, sample->sample_id);
	}

	return immutable_write(
		sp_path_div(dirs[2], sp_cat(dataset_id, ".json", NULL), NULL),
		sp_cat(sft_dataset_canonical_bytes(spv_dict_of(
			       "schema_version", spv_int(SFT_DATASET_SFT_SCHEMA_VERSION),
			       "dataset_id", spv_str(dataset_id),
			       "source_episode_checksums", result->source_checksums,
			       "sample_ids", spv_from_strv(sp_strv_sorted(ids)),
			       "duplicate_sources", result->duplicate_sources, NULL)),
		       "\n", NULL));
}

/**
 * @brief Writes the quality report for a reader.
 *
 * @param report  The quality report.
 * @return The Markdown text.
 */

static char *human_report(const sp_val *report)
{
	sp_val *episodes = spv_get(report, "episodes");
	sp_val *turns = spv_get(report, "turn_candidates");
	struct sp_buf *buf = sp_buf_new();
	const char *key;
	sp_val *value;

	sp_buf_add(buf, "# SFT quality report\n\n");
	sp_buf_addf(buf, "Finalized episodes: %s\n",
		    spv_to_str(get_or(episodes, "finalized", spv_int(0))));
	sp_buf_addf(buf, "Positive episodes: %s\n",
		    spv_to_str(get_or(episodes, "positive", spv_int(0))));
	sp_buf_addf(buf, "Failure trajectories: %s\n",
		    spv_to_str(get_or(episodes, "failure", spv_int(0))));
	sp_buf_addf(buf, "Incomplete episodes: %s\n",
		    spv_to_str(get_or(episodes, "incomplete", spv_int(0))));
	sp_buf_addf(buf, "Excluded episodes: %s\n\n",
		    spv_to_str(get_or(episodes, "excluded", spv_int(0))));
	sp_buf_addf(buf, "Turns considered: %s\n",
		    spv_to_str(get_or(turns, "considered", spv_int(0))));
	sp_buf_addf(buf, "Samples exported: %s\n\n",
		    spv_to_str(get_or(turns, "selected", spv_int(0))));
	sp_buf_add(buf, "## Exclusions\n");

	SPV_DICT_FOREACH(spv_get(report, "exclusion_reasons"), key, value) {
		sp_buf_addf(buf, "\n- %s: %s", key, spv_to_str(value));
	}

	if (spv_truthy(spv_get(report, "small_sample_warning")))
		sp_buf_add(buf, "\n\nThe dataset is too small for statistically useful split claims.");

	sp_buf_add(buf, "\n");

	return sp_buf_str(buf);
}

/**
 * @brief Joins the canonical forms of values, one per line.
 *
 * @param rows  List of values.
 * @return The JSONL text.
 */

static char *jsonl(const sp_val *rows)
{
	struct sp_buf *buf = sp_buf_new();
	sp_val *row;

	SPV_LIST_FOREACH(rows, row) {
		sp_buf_add(buf, sft_dataset_canonical_bytes(row));
		sp_buf_addc(buf, '\n');
	}

	return sp_buf_str(buf);
}

/**
 * @brief Writes the split files, the sample manifest and the dataset files.
 *
 * @param self         The builder.
 * @param result       The build.
 * @param dataset_id   The dataset identifier.
 * @param dataset_dir  The dataset directory, which exists.
 * @return 0; -1 with a pending error.
 */

static int write_dataset(struct sft_dataset_builder *self, const struct sft_build_result *result,
			 const char *dataset_id, const char *dataset_dir)
{
	static const char *const splits[] = { "train", "validation", "test" };
	sp_val *checksums = spv_dict();
	sp_val *side_rows = spv_list();
	sp_val *sample_counts = spv_dict();
	sp_val *type_counts = spv_dict();
	sp_val *provenance = spv_dict();
	sp_val *views = spv_dict();
	sp_val *sample_checksums = spv_dict();
	struct sp_set *commits = sp_set_new();
	struct sp_vec *sorted;
	struct sp_vec *metadata;
	sp_val *manifest;
	const char *created = NULL;
	const char *key;
	sp_val *value;
	int64_t duplicates = 0;
	char *side;
	size_t i;
	size_t j;

	for (i = 0; i < SP_ARRAY_LEN(splits); i++) {
		sp_val *rows = spv_list();
		char *name = sp_cat(splits[i], ".jsonl", NULL);
		char *content;

		for (j = 0; j < result->samples->len; j++) {
			const struct sft_sample *sample = static_cast<const struct sft_sample*>(result->samples->items[j]);

			if (sp_streq(sample->split, splits[i]))
				spv_append(rows, sft_sample_trainer_record(sample));
		}

		content = jsonl(rows);

		if (write_text(sp_path_div(dataset_dir, name, NULL), content) < 0)
			return -1;

		spv_set_str(checksums, name, sp_sha256_hex(content));
	}

	sorted = sp_vec_copy(result->all_samples);
	sp_vec_sort(sorted, by_sample_id, NULL);

	for (i = 0; i < sorted->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(sorted->items[i]);
		sp_val *rich = sft_sample_to_val(sample);

		spv_del(rich, "messages");
		spv_del(rich, "tools");
		spv_del(rich, "target");
		spv_set(rich, "duplicate_sources",
			get_or(result->duplicate_sources, sample->sample_id, spv_list()));
		spv_append(side_rows, rich);
	}

	side = jsonl(side_rows);

	if (write_text(sp_path_div(dataset_dir, "sample-manifest.jsonl", NULL), side) < 0)
		return -1;

	spv_set_str(checksums, "sample-manifest.jsonl", sp_sha256_hex(side));
	metadata = training_store_iterate_metadata(self->store, NULL);

	if (!metadata)
		return -1;

	for (i = 0; i < metadata->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(metadata->items[i]);
		const char *stamp;

		if (!spv_is_str(spv_get(item, "episode_id")) ||
		    !spv_has(result->source_checksums, spv_as_str(spv_get(item, "episode_id"))))
			continue;

		stamp = text_of(get_or(item, "timestamp", spv_str("")));

		if (!created || strcmp(stamp, created) > 0)
			created = stamp;
	}

	for (i = 0; i < result->all_samples->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(result->all_samples->items[i]);

		if (sample->harness_commit && sample->harness_commit[0])
			sp_set_add(commits, sample->harness_commit);

		spv_set_str(sample_checksums, sample->sample_id,
			    sft_dataset_hash(sft_sample_to_val(sample)));
	}

	for (i = 0; i < result->samples->len; i++) {
		const struct sft_sample *sample = static_cast<const struct sft_sample*>(result->samples->items[i]);

		counter_add(sample_counts, sample->split, 1);
		counter_add(type_counts, sample->sample_type, 1);

		for (j = 0; j < sample->provenance_classes->len; j++)
			counter_add(provenance, sample->provenance_classes->items[j], 1);

		counter_add(views, sample->tool_view_hash, 1);
	}

	SPV_DICT_FOREACH(result->duplicate_sources, key, value) {
		(void)key;
		duplicates += (int64_t)spv_len(value);
	}

	manifest = spv_dict_of(
		"dataset_id", spv_str(dataset_id),
		"schema_version", spv_int(SFT_DATASET_SFT_SCHEMA_VERSION),
		"creation_timestamp", spv_str(created ? created : "1970-01-01T00:00:00+00:00"),
		"source_training_store", spv_str(self->store->root),
		"source_episode_count", spv_int((int64_t)spv_len(result->source_checksums)),
		"source_harness_commits", spv_from_strv(sp_set_sorted(commits)),
		"selection_policy_version", spv_int(self->selection_policy->version),
		"exporter_profile", spv_str(self->configuration->profile),
		"exporter_version", spv_int(SFT_DATASET_SFT_EXPORTER_VERSION),
		"redaction_policy_version", spv_int(1),
		"split_policy", spv_dict_of(
			"method", spv_str("sha256_split_group"),
			"train", spv_int(self->configuration->split->train),
			"validation", spv_int(self->configuration->split->validation),
			"test", spv_int(self->configuration->split->test), NULL),
		"sample_counts", sample_counts,
		"sample_type_counts", type_counts,
		"exclusion_counts", spv_get(result->report, "exclusion_reasons"),
		"duplicate_counts", spv_dict_of("exact", spv_int(duplicates), NULL),
		"provenance_distribution", provenance,
		"tool_view_distribution", views,
		"length_statistics", spv_get(spv_get(result->report, "distribution"),
					     "context_lengths"),
		"output_checksums", checksums,
		"source_episode_checksums", result->source_checksums,
		"source_sample_checksums", sample_checksums,
		"tool_schema_registry", spv_from_strv(sp_strv_sorted(spv_keys(result->tool_schemas))),
		"small_sample_warning", spv_get(result->report, "small_sample_warning"),
		NULL);

	if (write_text(sp_path_div(dataset_dir, "dataset-manifest.json", NULL),
		       sp_cat(sft_dataset_canonical_bytes(manifest), "\n", NULL)) < 0)
		return -1;

	if (write_text(sp_path_div(dataset_dir, "quality-report.json", NULL),
		       sp_cat(sft_dataset_canonical_bytes(result->report), "\n", NULL)) < 0)
		return -1;

	return write_text(sp_path_div(dataset_dir, "quality-report.md", NULL),
			  human_report(result->report));
}

/**
 * @brief Builds, then writes the dataset below an output directory.
 *
 * The dataset directory is named after the inputs and the configuration, so
 * the same build always lands in the same place. It receives one JSONL file
 * per split, the sample manifest, the dataset manifest and the quality
 * report.
 *
 * @param self              The builder.
 * @param output_directory  Directory below which the dataset directory goes.
 * @param dry_run           Builds and validates without writing anything.
 * @param report_only       Same: nothing is written.
 * @param dataset_dir       Receives the dataset directory, NULL when nothing
 *                          was written; may be NULL.
 * @return The build result; NULL with a pending error.
 * @exception SFTDatasetError as sft_dataset_builder_build(), or when an
 *            immutable stored file differs from what would be written.
 * @exception OSError when a file cannot be written.
 */

struct sft_build_result *sft_dataset_builder_materialize(struct sft_dataset_builder *self,
							 const char *output_directory,
							 bool dry_run, bool report_only,
							 const char **dataset_dir)
{
	struct sft_build_result *result = sft_dataset_builder_build(self);
	struct sft_export_configuration *config = self->configuration;
	char *output_root;
	char *dataset_id;
	char *directory;
	sp_val *logical;

	if (dataset_dir)
		*dataset_dir = NULL;

	if (!result)
		return NULL;

	if (dry_run || report_only)
		return result;

	output_root = sp_path_resolve(output_directory, false);

	if (!output_root)
		return NULL;

	logical = spv_dict_of("sources", result->source_checksums,
			      "profile", spv_str(config->profile),
			      "split", split_configuration_to_val(config->split),
			      "policy", spv_int(self->selection_policy->version),
			      "external", spv_bool(config->allow_external_web),
			      "max_tokens", spv_int(config->max_approximate_tokens),
			      "projects", spv_from_strv(config->project_filters),
			      NULL);
	dataset_id = sp_cat("sft_", sp_slice(sft_dataset_hash(logical), 0, 20), NULL);

	if (persist_build_artifacts(self, result, dataset_id) < 0)
		return NULL;

	directory = sp_path_div(output_root, dataset_id, NULL);

	if (sp_fs_mkdir(directory, 0700, true, true) < 0)
		return NULL;

	if (write_dataset(self, result, dataset_id, directory) < 0)
		return NULL;

	if (dataset_dir)
		*dataset_dir = directory;

	return result;
}
