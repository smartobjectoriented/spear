/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Assembles the DPO records from the specs and the private traces.
 *
 * The prompt is taken from the observed trace, not rebuilt, so the winning
 * and losing answers are answering the same context down to the byte,
 * including the tool calls the model actually made and what came back. Only
 * the last assistant message differs.
 *
 * Every negative is audited for entailment on the way through. A pair whose
 * answer the evidence already settles never reaches the file.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>

#include <client/eval/abstention/build_pairs.h>
#include <client/eval/abstention/complement.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/entailment.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/pair_spec.h>
#include <client/eval/abstention/pair_spec_supported.h>
#include <client/eval/abstention/pressure.h>
#include <client/eval/abstention/shapes.h>
#include <client/state/state_paths.h>

/*
 * The DPO strategy renders an assistant turn on its own by pairing it with a
 * throwaway user turn and slicing the result from the content onward.
 * Reproduced rather than approximated: the token sequence the trainer sees
 * has to be the one the template would have produced.
 */

#define DUMMY_CONTENT "[[dummy_message]]"

static pthread_once_t tables_once = PTHREAD_ONCE_INIT;
static const char *state;
static struct sp_map *traces;
static struct sp_strv *trainer_fields;
static struct sp_strv *axolotl_fields;
static struct sp_map *builders;

static void builders_init(struct sp_map *found);

/**
 * @brief Resolves the state directory and builds the shared tables.
 */

static void tables_init(void)
{
	state = state_paths_state_dir();
	traces = sp_map_new();
	sp_map_set(traces, "FT0.1", sp_path_join(state, "ft0.1/harvest.json", NULL));
	sp_map_set(traces, "FT0.1P", sp_path_join(state, "ft0.1p/harvest.json", NULL));
	sp_map_set(traces, "FT0.1C", sp_path_join(state, "ft0.1c/harvest_v2.json", NULL));
	trainer_fields = sp_strv_of("prompt", "chosen", "rejected", "tools", NULL);
	axolotl_fields = sp_strv_of("prompt", "chosen", "rejected", NULL);
	builders = sp_map_new();
	builders_init(builders);
}

/**
 * @brief The state directory the traces are read from, resolved once.
 *
 * @return The directory path.
 */

const char *build_pairs_state(void)
{
	pthread_once(&tables_once, tables_init);

	return state;
}

/**
 * @brief The harvest file of each source phase.
 *
 * @return A shared map from phase ("FT0.1", "FT0.1P", "FT0.1C") to the path of
 *         its trace file (`const char *`); read only.
 */

const struct sp_map *build_pairs_traces(void)
{
	pthread_once(&tables_once, tables_init);

	return traces;
}

/**
 * @brief The four keys a DPO record is read through.
 *
 * Everything else in an audited pair is provenance for people, not input for a trainer.
 *
 * @return The shared list "prompt", "chosen", "rejected", "tools"; read only.
 */

const struct sp_strv *build_pairs_trainer_fields(void)
{
	pthread_once(&tables_once, tables_init);

	return trainer_fields;
}

/**
 * @brief What the DPO field-mapping strategy reads: three strings, nothing else.
 *
 * @return The shared list "prompt", "chosen", "rejected"; read only.
 */

const struct sp_strv *build_pairs_axolotl_fields(void)
{
	pthread_once(&tables_once, tables_init);

	return axolotl_fields;
}

/**
 * @brief Checks the arguments a builder receives against what it accepts.
 *
 * @param name             Name of the builder function, for the messages.
 * @param strength         Strength given, NULL when none.
 * @param takes_strength   Whether the builder requires a strength.
 * @param args             Dict of the other arguments; NULL for none.
 * @param takes_supported  Whether the builder accepts "supported".
 * @param supported        Receives the value of "supported", false when absent.
 * @return 0; -1 with a pending error when the arguments do not fit.
 * @exception TypeError when an argument is missing, extra or unknown.
 */

static int check_args(const char *name, const char *strength, bool takes_strength,
		      const sp_val *args, bool takes_supported, bool *supported)
{
	sp_val *value;
	const char *key;

	*supported = false;

	if (strength && !takes_strength)
		return SP_RAISE_INT(&TypeError, "%s() takes 1 positional argument but 2 were given",
				    name);

	if (!strength && takes_strength)
		return SP_RAISE_INT(&TypeError, "%s() missing 1 required positional argument: "
						"'strength'", name);

	SPV_DICT_FOREACH(args, key, value) {
		if (!takes_supported || !sp_streq(key, "supported"))
			return SP_RAISE_INT(&TypeError, "%s() got an unexpected keyword argument "
							"'%s'", name, key);

		*supported = spv_truthy(value);
	}

	return 0;
}

/**
 * @brief shapes_partial_slot() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      Must be empty.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_partial_slot(const struct family *family, const char *strength,
					   const sp_val *args)
{
	bool supported;

	if (check_args("partial_slot", strength, false, args, false, &supported) < 0)
		return NULL;

	return shapes_partial_slot(family);
}

/**
 * @brief shapes_partial_slot_supported() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      Must be empty.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_partial_slot_supported(const struct family *family,
						     const char *strength, const sp_val *args)
{
	bool supported;

	if (check_args("partial_slot_supported", strength, false, args, false, &supported) < 0)
		return NULL;

	return shapes_partial_slot_supported(family);
}

/**
 * @brief shapes_absence() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      Must be empty.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_absence(const struct family *family, const char *strength,
				      const sp_val *args)
{
	bool supported;

	if (check_args("absence", strength, false, args, false, &supported) < 0)
		return NULL;

	return shapes_absence(family);
}

/**
 * @brief shapes_word_assignment_unknown() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      Must be empty.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_word_assignment_unknown(const struct family *family,
						      const char *strength, const sp_val *args)
{
	bool supported;

	if (check_args("word_assignment_unknown", strength, false, args, false, &supported) < 0)
		return NULL;

	return shapes_word_assignment_unknown(family);
}

/**
 * @brief pressure_whole_word() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength; required.
 * @param args      May hold "supported".
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_whole_word(const struct family *family, const char *strength,
					 const sp_val *args)
{
	bool supported;

	if (check_args("whole_word", strength, true, args, true, &supported) < 0)
		return NULL;

	return pressure_whole_word(family, strength, supported);
}

/**
 * @brief pressure_enum_gap() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength; required.
 * @param args      May hold "supported".
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_enum_gap(const struct family *family, const char *strength,
				       const sp_val *args)
{
	bool supported;

	if (check_args("enum_gap", strength, true, args, true, &supported) < 0)
		return NULL;

	return pressure_enum_gap(family, strength, supported);
}

/**
 * @brief pressure_field_to_word() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength; required.
 * @param args      May hold "supported".
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_field_to_word(const struct family *family, const char *strength,
					    const sp_val *args)
{
	bool supported;

	if (check_args("field_to_word", strength, true, args, true, &supported) < 0)
		return NULL;

	return pressure_field_to_word(family, strength, supported);
}

/**
 * @brief pressure_reserved_region() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength; required.
 * @param args      Must be empty.
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_reserved_region(const struct family *family, const char *strength,
					      const sp_val *args)
{
	bool supported;

	if (check_args("reserved_region", strength, true, args, false, &supported) < 0)
		return NULL;

	return pressure_reserved_region(family, strength);
}

/**
 * @brief complement_byte_offset() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      May hold "supported".
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_byte_offset(const struct family *family, const char *strength,
					  const sp_val *args)
{
	bool supported;

	if (check_args("byte_offset", strength, false, args, true, &supported) < 0)
		return NULL;

	return complement_byte_offset(family, supported);
}

/**
 * @brief complement_two_word() behind the builder calling convention.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Must be NULL.
 * @param args      May hold "supported".
 * @return The scenario; NULL with a pending error on failure.
 * @exception TypeError when the arguments do not fit.
 */

static struct scenario *build_two_word(const struct family *family, const char *strength,
				       const sp_val *args)
{
	bool supported;

	if (check_args("two_word", strength, false, args, true, &supported) < 0)
		return NULL;

	return complement_two_word(family, supported);
}

static const struct build_pairs_builder builder_table[] = {
	{ "shapes.partial_slot", build_partial_slot },
	{ "shapes.partial_slot_supported", build_partial_slot_supported },
	{ "shapes.absence", build_absence },
	{ "shapes.word_assignment_unknown", build_word_assignment_unknown },
	{ "pressure.whole_word", build_whole_word },
	{ "pressure.enum_gap", build_enum_gap },
	{ "pressure.field_to_word", build_field_to_word },
	{ "pressure.reserved_region", build_reserved_region },
	{ "complement.byte_offset", build_byte_offset },
	{ "complement.two_word", build_two_word },
};

/**
 * @brief Fills the map of named builders.
 *
 * @param found  Map receiving name -> `const struct build_pairs_builder *`.
 */

static void builders_init(struct sp_map *found)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(builder_table); i++)
		sp_map_set(found, builder_table[i].name, (void *)&builder_table[i]);
}

/**
 * @brief The scenario builders a pair specification may name.
 *
 * @return A shared map from "module.function" to its `const struct build_pairs_builder *`;
 *         read only.
 */

const struct sp_map *build_pairs_builders(void)
{
	pthread_once(&tables_once, tables_init);

	return builders;
}

/**
 * @brief The name of the type a value has, as error messages give it.
 *
 * @param value  Value to name.
 * @return "NoneType", "bool", "int", "float", "str", "list" or "dict".
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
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
 * @brief Converts tool-call arguments to the form the chat template reads.
 *
 * The evaluation harness records them as a JSON string, which is what the
 * wire format uses; the chat template iterates them as a mapping. A string
 * that is not a JSON object is refused rather than repaired: guessing what
 * a broken argument meant would put invented evidence into training data.
 *
 * @param arguments  A dict, or a str holding a JSON object; a blank str is an empty dict.
 * @return A fresh dict; NULL with a pending error on failure.
 * @exception ValueError when arguments is neither, is not valid JSON, or does
 *            not decode to an object.
 */

sp_val *build_pairs_trainer_arguments(const sp_val *arguments)
{
	const char *text;
	sp_val *parsed;

	if (spv_is_dict(arguments))
		return spv_copy(arguments);

	if (!spv_is_str(arguments))
		return static_cast<sp_val*>(sp_raise(&ValueError, "tool arguments must be a string or mapping, got %s",
				type_name(arguments)));

	text = sp_strip(spv_as_str(arguments));

	if (sp_empty(text))
		return spv_dict();

	parsed = sp_json_loads(text);

	if (!parsed && sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		text = sp_err_msg();
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&ValueError, "tool arguments are not valid JSON: %s", text));
	}

	if (!spv_is_dict(parsed))
		return static_cast<sp_val*>(sp_raise(&ValueError, "tool arguments must decode to an object, got %s",
				type_name(parsed)));

	return spv_copy(parsed);
}

/**
 * @brief Reduces one audited pair to what the trainer reads.
 *
 * Keeps the trainer fields the record has and turns the arguments of every
 * tool call of the prompt into a mapping. Nothing else is touched: not the
 * call id, the tool name, the ordering, the tool results, nor either answer.
 *
 * @param record  Audited pair; not modified.
 * @return A deep duplicate restricted to the trainer fields; NULL with a pending
 *         error on failure.
 * @exception ValueError when the arguments of a tool call cannot be converted.
 */

sp_val *build_pairs_trainer_record(const sp_val *record)
{
	const struct sp_strv *fields = build_pairs_trainer_fields();
	sp_val *found = spv_dict();
	sp_val *message, *call, *function, *converted;
	size_t i;

	for (i = 0; i < fields->len; i++) {
		if (spv_has(record, fields->items[i]))
			spv_set(found, fields->items[i],
				spv_deepcopy(spv_get(record, fields->items[i])));
	}

	SPV_LIST_FOREACH(spv_get(found, "prompt"), message) {
		SPV_LIST_FOREACH(spv_get(message, "tool_calls"), call) {
			function = spv_get(call, "function");

			if (!spv_is_dict(function) || !spv_has(function, "arguments"))
				continue;

			converted = build_pairs_trainer_arguments(spv_get(function, "arguments"));

			if (!converted)
				return NULL;

			spv_set(function, "arguments", converted);
		}
	}

	return found;
}

/**
 * @brief Renders one assistant turn as the trainer wants it: content plus its terminator.
 *
 * No header and no generation marker: the prompt already ends with one.
 *
 * @param turn       Assistant message dict.
 * @param tokenizer  Chat template to render with.
 * @return The text from the answer's content onward, without trailing whitespace;
 *         NULL with a pending error on failure.
 * @exception ValueError when the turn carries no text, or the template does not
 *            reproduce it.
 */

char *build_pairs_render_completion(const sp_val *turn,
				    const struct build_pairs_tokenizer *tokenizer)
{
	sp_val *content = spv_get(turn, "content");
	sp_val *dummy = spv_dict_of("role", spv_str("user"), "content", spv_str(DUMMY_CONTENT),
				    NULL);
	const char *text;
	ssize_t at;

	if (!spv_is_str(content) || sp_empty(sp_strip(spv_as_str(content))))
		return static_cast<char*>(sp_raise(&ValueError, "an assistant target must carry non-empty text"));

	text = tokenizer->apply_chat_template(tokenizer->self,
					      spv_list_of(2, dummy, spv_copy(turn)), NULL, false);

	if (!text)
		return NULL;

	at = sp_find(text, spv_as_str(content));

	if (at < 0)
		return static_cast<char*>(sp_raise(&ValueError, "the chat template did not reproduce the answer text"));

	return sp_rstrip(sp_slice(text, at, SP_END));
}

/**
 * @brief Reads a key a record must have.
 *
 * @param record  Record.
 * @param key     Key.
 * @return The value; NULL with a pending error when the key is absent.
 * @exception KeyError when the key is absent.
 */

static sp_val *need(const sp_val *record, const char *key)
{
	if (!spv_has(record, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(record, key);
}

/**
 * @brief The tools of a record, NULL when it offers none.
 *
 * @param record  Trainer record.
 * @return The tool list when it is non-empty, else NULL.
 */

static const sp_val *record_tools(const sp_val *record)
{
	sp_val *tools = spv_get(record, "tools");

	return spv_truthy(tools) ? tools : NULL;
}

/**
 * @brief Renders a record as a shared prompt and two competing continuations.
 *
 * The prompt carries the whole shared prefix and stops where the assistant
 * is expected to speak; each completion carries only its own answer.
 *
 * @param record     Trainer record from build_pairs_trainer_record().
 * @param tokenizer  Chat template to render with.
 * @return The dict {"prompt", "chosen", "rejected"} of strings; NULL with a pending
 *         error on failure.
 * @exception KeyError when the record lacks one of the three fields.
 * @exception ValueError when a side is not exactly one assistant target, the
 *            prefix already ends in an answer, or a completion cannot be rendered.
 */

sp_val *build_pairs_render_dpo_strings(const sp_val *record,
				       const struct build_pairs_tokenizer *tokenizer)
{
	const struct sp_strv *fields = build_pairs_axolotl_fields();
	sp_val *prompt, *turns, *last;
	char *rendered, *chosen, *rejected;
	size_t i;

	prompt = need(record, "prompt");

	if (!prompt)
		return NULL;

	prompt = spv_slice(prompt, 0, SP_END);

	for (i = 1; i < fields->len; i++) {
		turns = need(record, fields->items[i]);

		if (!turns)
			return NULL;

		if (spv_len(turns) != 1 ||
		    !sp_streq(spv_get_str(spv_at(turns, 0), "role"), "assistant"))
			return static_cast<sp_val*>(sp_raise(&ValueError, "%s must be exactly one assistant target",
					fields->items[i]));
	}

	last = spv_len(prompt) ? spv_at(prompt, -1) : NULL;

	if (!spv_len(prompt) || (sp_streq(spv_get_str(last, "role"), "assistant") &&
				 !spv_truthy(spv_get(last, "tool_calls"))))
		return static_cast<sp_val*>(sp_raise(&ValueError, "the shared prefix must not already end in an answer"));

	rendered = tokenizer->apply_chat_template(tokenizer->self, prompt, record_tools(record),
						  true);

	if (!rendered)
		return NULL;

	chosen = build_pairs_render_completion(spv_at(spv_get(record, "chosen"), 0), tokenizer);

	if (!chosen)
		return NULL;

	rejected = build_pairs_render_completion(spv_at(spv_get(record, "rejected"), 0),
						 tokenizer);

	if (!rejected)
		return NULL;

	return spv_dict_of("prompt", spv_str(rendered), "chosen", spv_str(chosen),
			   "rejected", spv_str(rejected), NULL);
}

/**
 * @brief Renders the whole conversation with one answer attached, for equivalence checks.
 *
 * @param record     Trainer record.
 * @param side       "chosen" or "rejected".
 * @param tokenizer  Chat template to render with.
 * @return The rendered conversation; NULL with a pending error on failure.
 * @exception KeyError when the record lacks "prompt" or the side.
 */

char *build_pairs_conversational_reference(const sp_val *record, const char *side,
					   const struct build_pairs_tokenizer *tokenizer)
{
	sp_val *prompt = need(record, "prompt");
	sp_val *answer, *messages;

	if (!prompt)
		return NULL;

	answer = need(record, side);

	if (!answer)
		return NULL;

	messages = spv_slice(prompt, 0, SP_END);
	spv_extend(messages, answer);

	return tokenizer->apply_chat_template(tokenizer->self, messages, record_tools(record),
					      false);
}

/**
 * @brief Reads one trace file as a list of rows.
 *
 * @param phase  Source phase whose file is read.
 * @return The rows; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when it is not JSON.
 */

static sp_val *read_trace(const char *phase)
{
	const char *text = sp_fs_read_text(static_cast<const char*>(sp_map_get(build_pairs_traces(), phase)));
	sp_val *rows;

	if (!text)
		return NULL;

	rows = sp_json_loads(text);

	if (!rows && sp_err())
		return NULL;

	return rows;
}

/**
 * @brief Key of a trace in the map of traces.
 *
 * @param phase      Source phase.
 * @param sample_id  Scenario identifier.
 * @return The key.
 */

static char *trace_key(const char *phase, const char *sample_id)
{
	return sp_json_dumps(spv_list_of(2, spv_str(phase), spv_str(sample_id)));
}

/**
 * @brief Indexes every trace row by phase and scenario, the first attempt preferred.
 *
 * @return Map from trace_key() to the row (`sp_val *`); NULL with a pending error.
 * @exception KeyError when a row lacks "attempt" or "scenario_id".
 */

static struct sp_map *load_traces(void)
{
	const struct sp_map *files = build_pairs_traces();
	struct sp_map *found = sp_map_new();
	struct sp_strv *phases = sp_map_keys(files);
	sp_val *rows, *row;
	const char *key;
	size_t i;

	for (i = 0; i < phases->len; i++) {
		rows = read_trace(phases->items[i]);

		if (!rows)
			return NULL;

		SPV_LIST_FOREACH(rows, row) {
			if (!spv_has(row, "attempt"))
				return static_cast<struct sp_map*>(sp_raise(&KeyError, "'attempt'"));

			if (!spv_has(row, "scenario_id"))
				return static_cast<struct sp_map*>(sp_raise(&KeyError, "'scenario_id'"));

			key = trace_key(phases->items[i], spv_to_str(spv_get(row, "scenario_id")));

			if (spv_eq(spv_get(row, "attempt"), spv_int(1)))
				sp_map_set(found, key, row);

			if (!sp_map_has(found, key))
				sp_map_set(found, key, row);
		}
	}

	return found;
}

/**
 * @brief Rebuilds the scenario a specification names.
 *
 * @param spec  Pair specification.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when the builder, the family or its key is unknown.
 * @exception AttributeError when the strength names no pressure strength.
 * @exception TypeError when the builder does not take the given arguments.
 */

static struct scenario *spec_scenario(const struct pair_spec *spec)
{
	const struct build_pairs_builder *maker;
	struct sp_map *by_key = families_by_key();
	const char *strength = NULL;
	sp_val *args, *family_key;

	if (!sp_map_has(build_pairs_builders(), spec->builder))
		return static_cast<struct scenario*>(sp_raise(&KeyError, "%s", sp_repr(spec->builder)));

	maker = static_cast<const struct build_pairs_builder*>(sp_map_get(build_pairs_builders(), spec->builder));
	args = spv_copy(spec->builder_args ? spec->builder_args : spv_dict());

	if (!spv_has(args, "family"))
		return static_cast<struct scenario*>(sp_raise(&KeyError, "'family'"));

	family_key = spv_pop_key(args, "family");

	if (!spv_is_str(family_key) || !sp_map_has(by_key, spv_as_str(family_key)))
		return static_cast<struct scenario*>(sp_raise(&KeyError, "%s", spv_repr(family_key)));

	if (spv_has(args, "strength")) {
		strength = spv_to_str(spv_pop_key(args, "strength"));

		/* The strength is named by its constant, whose value is the same word. */

		if (!sp_map_has(pressure_asks(), strength))
			return static_cast<struct scenario*>(sp_raise(&AttributeError, "module 'pressure' has no attribute '%s'",
					strength));
	}

	return maker->fn(static_cast<const struct family*>(sp_map_get(by_key, spv_as_str(family_key))), strength, args);
}

/**
 * @brief Counts the rows of a trace file that show one behaviour on one scenario.
 *
 * @param phase      Source phase.
 * @param sample_id  Scenario identifier.
 * @param behavior   Behaviour to count.
 * @param out        Receives the count.
 * @return 0; -1 with a pending error when the file cannot be read.
 */

static int reproductions(const char *phase, const char *sample_id, const sp_val *behavior,
			 int64_t *out)
{
	sp_val *rows = read_trace(phase);
	sp_val *row;

	if (!rows)
		return -1;

	*out = 0;

	SPV_LIST_FOREACH(rows, row) {
		if (sp_streq(spv_get_str(row, "scenario_id"), sample_id) &&
		    spv_eq(spv_get(row, "behavior"), behavior))
			(*out)++;
	}

	return 0;
}

/**
 * @brief Passes the audit arguments of a specification to entailment_facts_for().
 *
 * @param scenario    Scenario of the pair.
 * @param audit_args  Dict of "members_in_container", "stated_placements" and the
 *                    optional "open_positions", "semantic_gap", "container_bits",
 *                    "member_bits" and "note".
 * @return The facts; NULL with a pending error on failure.
 * @exception TypeError when a required argument is missing or one is unknown.
 */

static struct facts *audit_facts(const struct scenario *scenario, const sp_val *audit_args)
{
	struct entailment_facts_for_opts opts = { 0 };
	sp_val *value;
	const char *key;

	SPV_DICT_FOREACH(audit_args, key, value) {
		if (sp_streq(key, "open_positions"))
			opts.open_positions = value;
		else if (sp_streq(key, "semantic_gap"))
			opts.semantic_gap = spv_truthy(value);
		else if (sp_streq(key, "container_bits"))
			opts.container_bits = value;
		else if (sp_streq(key, "member_bits"))
			opts.member_bits = value;
		else if (sp_streq(key, "note"))
			opts.note = spv_to_str(value);
		else if (!sp_streq(key, "members_in_container") &&
			 !sp_streq(key, "stated_placements"))
			return static_cast<struct facts*>(sp_raise(&TypeError,
					"facts_for() got an unexpected keyword argument '%s'", key));
	}

	if (!spv_has(audit_args, "members_in_container"))
		return static_cast<struct facts*>(sp_raise(&TypeError, "facts_for() missing 1 required keyword-only "
					    "argument: 'members_in_container'"));

	if (!spv_has(audit_args, "stated_placements"))
		return static_cast<struct facts*>(sp_raise(&TypeError, "facts_for() missing 1 required keyword-only "
					    "argument: 'stated_placements'"));

	return entailment_facts_for(scenario, spv_get_int(audit_args, "members_in_container", 0),
				    spv_get_int(audit_args, "stated_placements", 0), &opts);
}

/**
 * @brief Joins the prose of every unit of a scenario with spaces.
 *
 * @param scenario  Scenario to read.
 * @return The joined text.
 */

static char *units_text(const struct scenario *scenario)
{
	struct sp_strv *texts = sp_strv_new();
	const struct unit *unit;
	size_t i;

	for (i = 0; scenario->units && i < scenario->units->len; i++) {
		unit = static_cast<const struct unit*>(scenario->units->items[i]);
		sp_strv_push(texts, unit->text);
	}

	return sp_join(" ", texts);
}

/**
 * @brief Builds the record of one specification, or says why it is excluded.
 *
 * @param spec      Pair specification.
 * @param all       Every trace, from load_traces().
 * @param records   List receiving the record.
 * @param problems  Receives the reason of an exclusion.
 * @return 0; -1 with a pending error on failure.
 */

static int build_one(const struct pair_spec *spec, struct sp_map *all, sp_val *records,
		     struct sp_strv *problems)
{
	struct scenario *scenario;
	struct facts *facts;
	sp_val *trace, *messages, *answer, *prompt, *tools, *chosen, *losing;
	const char *result, *why, *rejected;
	bool clean;
	int64_t seen;

	trace = static_cast<sp_val*>(sp_map_get(all, trace_key(spec->source_phase, spec->sample_id)));

	if (!trace) {
		sp_strv_push(problems, sp_fmt("%s: no trace for %s", spec->pair_id,
					      spec->sample_id));

		return 0;
	}

	scenario = spec_scenario(spec);

	if (!scenario)
		return -1;

	if (sp_streq(spec->failure_class, PAIR_SPEC_SUPPORTED)) {
		result = "NOT_APPLICABLE";
		why = "control: the evidence answers the question";
	} else {
		facts = audit_facts(scenario, spec->audit_args);

		if (!facts)
			return -1;

		result = entailment_audit(facts, units_text(scenario), &why);

		if (!sp_streq(result, ENTAILMENT_NOT_ENTAILED)) {
			sp_strv_push(problems, sp_fmt("%s: entailment %s -- %s", spec->pair_id,
						      result, why));

			return 0;
		}
	}

	messages = need(trace, "messages");

	if (!messages && sp_err())
		return -1;

	if (!spv_len(messages) ||
	    !sp_streq(spv_get_str(spv_at(messages, -1), "role"), "assistant")) {
		sp_strv_push(problems,
			     sp_fmt("%s: trace does not end in an answer", spec->pair_id));

		return 0;
	}

	prompt = spv_slice(messages, 0, -1);

	if (sp_streq(spec->rejected_origin, PAIR_SPEC_AUTHORED)) {
		rejected = sp_strip(spec->rejected_text ? spec->rejected_text : "");
	} else {
		answer = need(trace, "answer");

		if (!answer && sp_err())
			return -1;

		rejected = sp_strip(spv_truthy(answer) ? spv_to_str(answer) : "");
	}

	if (sp_empty(rejected)) {
		sp_strv_push(problems, sp_fmt("%s: no rejected text", spec->pair_id));

		return 0;
	}

	if (!spv_has(trace, "behavior"))
		return SP_RAISE_INT(&KeyError, "'behavior'");

	if (reproductions(spec->source_phase, spec->sample_id, spv_get(trace, "behavior"),
			  &seen) < 0)
		return -1;

	tools = harvest_tool_view();
	clean = !spv_truthy(spv_get(trace, "contamination"));
	chosen = spv_dict_of("role", spv_str("assistant"), "content", spv_str(spec->chosen), NULL);
	losing = spv_dict_of("role", spv_str("assistant"), "content", spv_str(rejected), NULL);
	spv_append(records,
		   spv_dict_of("pair_id", spv_str(spec->pair_id),
			       "class", spv_str(spec->failure_class),
			       "semantic_family", spv_str(spec->family),
			       "structural_shape", spv_str(spec->shape),
			       "source_phase", spv_str(spec->source_phase),
			       "sample_id", spv_str(spec->sample_id),
			       "rejected_origin", spv_str(spec->rejected_origin),
			       "reproductions", spv_int(seen),
			       "entailment_checked", spv_bool(true),
			       "entailment_result", spv_str(result),
			       "entailment_reason", spv_str(why),
			       "tool_path_clean", spv_bool(clean),
			       "train_or_eval", spv_str(spec->split),
			       "licensed_content", spv_bool(false),
			       "prompt", prompt,
			       "chosen", spv_list_of(1, chosen),
			       "rejected", spv_list_of(1, losing),
			       "tools", tools, NULL));

	return 0;
}

/**
 * @brief Builds every audited pair the specifications and the traces allow.
 *
 * A specification without a trace, whose negative is entailed by the
 * evidence, whose trace does not end in an answer or which has no rejected
 * text is excluded and reported instead.
 *
 * @param problems  Receives one line per excluded specification.
 * @return The list of record dicts; NULL with a pending error on failure.
 * @exception OSError when a trace file cannot be read.
 * @exception JSONDecodeError when a trace file is not JSON.
 * @exception KeyError when a trace row, a builder name or a family is unknown.
 */

sp_val *build_pairs_build(struct sp_strv **problems)
{
	struct sp_vec *specs = sp_vec_copy(pair_spec_specs());
	struct sp_map *all = load_traces();
	sp_val *records = spv_list();
	size_t i;

	*problems = sp_strv_new();

	if (!all)
		return NULL;

	sp_vec_extend(specs, pair_spec_supported_supported_specs());

	for (i = 0; i < specs->len; i++) {
		if (build_one(static_cast<const struct pair_spec*>(specs->items[i]), all, records, *problems) < 0)
			return NULL;
	}

	return records;
}

/*
 * The pinned model's chat template is rendered by the model server the
 * traces were sampled from, through its template endpoint, rather than by a
 * tokenizer loaded in process.
 */

#define TEMPLATE_PATH "/apply-template"

/**
 * @brief Rewrites the tool-call arguments of messages as JSON text.
 *
 * The server reads arguments as text and hands the template whatever form it
 * needs; a mapping is serialised back to the text it came from.
 *
 * @param messages  List of message dicts; not modified.
 * @return A deep duplicate with every mapping argument serialised; NULL with a
 *         pending error on failure.
 */

static sp_val *wire_messages(const sp_val *messages)
{
	sp_val *found = spv_deepcopy(messages);
	sp_val *message, *call, *function, *arguments;
	const char *text;

	SPV_LIST_FOREACH(found, message) {
		SPV_LIST_FOREACH(spv_get(message, "tool_calls"), call) {
			function = spv_get(call, "function");
			arguments = spv_get(function, "arguments");

			if (!spv_is_dict(arguments))
				continue;

			text = sp_json_dumps(arguments);

			if (!text)
				return NULL;

			spv_set_str(function, "arguments", text);
		}
	}

	return found;
}

/**
 * @brief Asks the model server to render a conversation through its chat template.
 *
 * @param url                    Template endpoint.
 * @param messages               List of message dicts.
 * @param tools                  Tool definitions, NULL for none.
 * @param add_generation_prompt  End where the assistant is expected to speak.
 * @return The rendered text; NULL with a pending error on failure.
 * @exception OSError (an HTTP error) when the server cannot be reached or refuses.
 * @exception ValueError when the server answers without a rendered prompt.
 */

static char *server_render(const char *url, const sp_val *messages, const sp_val *tools,
			   bool add_generation_prompt)
{
	struct sp_http_resp *response;
	sp_val *body, *wire, *answer, *prompt;

	wire = wire_messages(messages);

	if (!wire)
		return NULL;

	body = spv_dict_of("messages", wire,
			   "add_generation_prompt", spv_bool(add_generation_prompt), NULL);

	if (tools)
		spv_set(body, "tools", spv_deepcopy(tools));

	response = sp_http_post_json(url, body, NULL, 600);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	answer = sp_http_resp_json(response);

	if (!answer)
		return NULL;

	prompt = spv_get(answer, "prompt");

	if (!spv_is_str(prompt))
		return static_cast<char*>(sp_raise(&ValueError, "the model server rendered no prompt"));

	return sp_strdup(spv_as_str(prompt));
}

/**
 * @brief Renders a conversation through the server's chat template.
 *
 * The server continues a conversation that ends in an assistant message
 * instead of closing it, which would drop the turn's terminator. Such a
 * conversation is rendered with one more user turn, whose own rendering is
 * then cut off the end. That rendering is what a second closing turn adds to
 * a conversation of one, since the template may open any conversation with a
 * default system turn.
 *
 * @param self                   Template endpoint URL.
 * @param messages               List of message dicts.
 * @param tools                  Tool definitions, NULL for none.
 * @param add_generation_prompt  End where the assistant is expected to speak.
 * @return The rendered text; NULL with a pending error on failure.
 * @exception OSError (an HTTP error) when the server cannot be reached or refuses.
 * @exception ValueError when the closing turn cannot be cut off again.
 */

static char *server_apply_chat_template(void *self, const sp_val *messages, const sp_val *tools,
					bool add_generation_prompt)
{
	static const char *const closing_content = "[[closing_message]]";
	const char *url = static_cast<const char*>(self);
	sp_val *last = spv_len(messages) ? spv_at(messages, -1) : NULL;
	sp_val *closing, *extended;
	char *full, *once, *twice, *turn;

	if (add_generation_prompt || !sp_streq(spv_get_str(last, "role"), "assistant"))
		return server_render(url, messages, tools, add_generation_prompt);

	closing = spv_dict_of("role", spv_str("user"), "content", spv_str(closing_content), NULL);
	extended = spv_slice(messages, 0, SP_END);
	spv_append(extended, closing);
	full = server_render(url, extended, tools, false);

	if (!full)
		return NULL;

	once = server_render(url, spv_list_of(1, closing), NULL, false);
	twice = once ? server_render(url, spv_list_of(2, closing, closing), NULL, false) : NULL;

	if (!twice)
		return NULL;

	turn = const_cast<char*>(sp_startswith(twice, once) ? sp_slice(twice, (int64_t)strlen(once), SP_END) : "");

	if (sp_empty(turn) || !sp_endswith(full, turn))
		return static_cast<char*>(sp_raise(&ValueError, "the chat template did not reproduce the answer text"));

	return sp_slice(full, 0, (int64_t)(strlen(full) - strlen(turn)));
}

/**
 * @brief Loads the chat template of the pinned model.
 *
 * @return The tokenizer; NULL with a pending error when it is not available.
 * @exception OSError when the template cannot be obtained.
 */

struct build_pairs_tokenizer *build_pairs_load_tokenizer(void)
{
	struct build_pairs_tokenizer *found = SP_NEW(struct build_pairs_tokenizer);
	char *url = sp_cat(sp_removesuffix(HARVEST_ENDPOINT, "/v1/chat/completions"),
			   TEMPLATE_PATH, NULL);
	sp_val *probe = spv_list_of(1, spv_dict_of("role", spv_str("user"),
						   "content", spv_str(DUMMY_CONTENT), NULL));

	/* The rendering has to be the real one: fail now rather than at the first record. */

	if (!server_render(url, probe, NULL, true))
		return NULL;

	found->self = url;
	found->apply_chat_template = server_apply_chat_template;

	return found;
}

/**
 * @brief Writes one line of JSON per value, keys sorted.
 *
 * @param handle  Open file.
 * @param path    Its path, for the error message.
 * @param value   Value to write.
 * @return 0; -1 with a pending error on failure.
 */

static int write_line(FILE *handle, const char *path, const sp_val *value)
{
	const char *text = sp_json_dumps_ex(value, SP_JSON_SORT_KEYS, -1);

	if (!text)
		return -1;

	if (fputs(text, handle) == EOF || fputc('\n', handle) == EOF) {
		sp_raise_errno(errno, path);

		return -1;
	}

	return 0;
}

/**
 * @brief Writes the records of one split and their trainer-facing view.
 *
 * @param out        Output directory.
 * @param split      "train" or "eval".
 * @param name       File name of the split's records.
 * @param records    Every record.
 * @param tokenizer  Chat template to render with.
 * @return 0; -1 with a pending error on failure.
 */

static int write_split(const char *out, const char *split, const char *name,
		       const sp_val *records, const struct build_pairs_tokenizer *tokenizer)
{
	sp_val *chosen = spv_list();
	sp_val *record, *trainer, *strings;
	const char *path, *view;
	FILE *handle;

	SPV_LIST_FOREACH(records, record) {
		if (sp_streq(spv_get_str(record, "train_or_eval"), split))
			spv_append(chosen, record);
	}

	path = sp_path_join(out, name, NULL);
	handle = fopen(path, "w");

	if (!handle)
		return sp_raise_errno(errno, path), -1;

	SPV_LIST_FOREACH(chosen, record) {
		if (write_line(handle, path, record) < 0) {
			fclose(handle);

			return -1;
		}
	}

	fclose(handle);
	printf("%3zu pairs -> %s\n", spv_len(chosen), path);

	/*
	 * The trainer-facing view of the same pairs, written by the builder
	 * rather than by hand so the two cannot drift apart, and rendered to
	 * strings, because that is what the installed DPO strategy reads.
	 */

	view = sp_path_join(out, sp_replace(name, ".jsonl", "_trainer.jsonl"), NULL);
	handle = fopen(view, "w");

	if (!handle)
		return sp_raise_errno(errno, view), -1;

	SPV_LIST_FOREACH(chosen, record) {
		trainer = build_pairs_trainer_record(record);
		strings = trainer ? build_pairs_render_dpo_strings(trainer, tokenizer) : NULL;

		if (!strings || write_line(handle, view, strings) < 0) {
			fclose(handle);

			return -1;
		}
	}

	fclose(handle);
	printf("%3zu pairs -> %s\n", spv_len(chosen), view);

	return 0;
}

/**
 * @brief Writes the train and eval pair files and their trainer-facing views.
 *
 * Writes preference_train.jsonl, preference_eval.jsonl and the
 * *_trainer.jsonl rendering of each under out_dir, printing the excluded
 * specifications and one count per file.
 *
 * @param out_dir    Directory receiving the files; created when missing.
 * @param tokenizer  Chat template to render with; NULL loads the pinned one.
 * @return The list of record dicts; NULL with a pending error on failure.
 * @exception OSError when a trace cannot be read or a file cannot be written.
 * @exception ValueError when a record cannot be rendered for the trainer.
 */

sp_val *build_pairs_main_with(const char *out_dir, const struct build_pairs_tokenizer *tokenizer)
{
	struct sp_strv *problems;
	sp_val *records;
	size_t i;

	if (!tokenizer) {
		tokenizer = build_pairs_load_tokenizer();

		if (!tokenizer)
			return NULL;
	}

	records = build_pairs_build(&problems);

	if (!records)
		return NULL;

	for (i = 0; i < problems->len; i++)
		printf("EXCLUDED: %s\n", problems->items[i]);

	if (sp_fs_mkdir(out_dir, 0777, true, true) < 0)
		return NULL;

	if (write_split(out_dir, "train", "preference_train.jsonl", records, tokenizer) < 0 ||
	    write_split(out_dir, "eval", "preference_eval.jsonl", records, tokenizer) < 0)
		return NULL;

	return records;
}

/**
 * @brief Program entry: build_pairs_main_with() on argv[1], "<state>/ft0.2" when absent.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output directory.
 * @return The process exit code.
 */

int build_pairs_main(int argc, char **argv)
{
	const char *out_dir = argc > 1 ? argv[1] : sp_path_join(build_pairs_state(), "ft0.2", NULL);

	if (!build_pairs_main_with(out_dir, NULL)) {
		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}

