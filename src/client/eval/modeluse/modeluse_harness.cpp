/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MODEL_USE_V1 harness: runs the live tool loop against the frozen normative
 * tools and records it. Every decision belongs to the standard answer policy.
 */

#include <math.h>

#include <client/cli/chat_settings.h>
#include <client/eval/modeluse/modeluse_harness.h>
#include <client/evidence/evidence_guard.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_time.h>
#include <client/standard/standard_answer_policy.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_tools.h>
#include <client/state/tracing.h>

/* What a tool result may show the model of itself, in code points. */

#define RESULT_CHARS 12000

/**
 * @brief Gives the standard the battery drives.
 *
 * Overridable so that the same cases, prompts and policy can be run against
 * a second extraction of the same document; the store itself is selected by
 * SPEAR_STANDARDS_ROOT.
 *
 * @return SPEAR_EVAL_STANDARD as first read, "EXAMPLE-STD-1.0" when unset or empty.
 */

const char *modeluse_harness_sid(void)
{
	static const char *sid;

	if (!sid)
		sid = sp_or(sp_env_get("SPEAR_EVAL_STANDARD", NULL), "EXAMPLE-STD-1.0");

	return sid;
}

/**
 * @brief Gives the revision of that standard.
 *
 * @return SPEAR_EVAL_REVISION as first read, "2024" when unset or empty.
 */

const char *modeluse_harness_rev(void)
{
	static const char *rev;

	if (!rev)
		rev = sp_or(sp_env_get("SPEAR_EVAL_REVISION", NULL), "2024");

	return rev;
}

/**
 * @brief Gives the sampling parameters sent with every request.
 *
 * Deterministic as far as the model server allows.
 *
 * @return A new dict: temperature 0.0, top_p 1.0, top_k 1, seed 20260901,
 *         max_tokens 900.
 */

sp_val *modeluse_harness_inference(void)
{
	return spv_dict_of("temperature", spv_float(0.0), "top_p", spv_float(1.0), "top_k",
			   spv_int(1), "seed", spv_int(20260901), "max_tokens", spv_int(900), NULL);
}

/**
 * @brief Builds a registry holding the normative tools and reads the binding.
 *
 * @param binding  Receives the binding of modeluse_harness_sid() and
 *                 modeluse_harness_rev() in the session's standard store, as
 *                 a dict.
 * @return The registry; NULL with a pending error when the store has no
 *         such binding or a tool cannot be registered.
 */

struct tool_registry *modeluse_harness_build_registry(sp_val **binding)
{
	struct standard_store *store = chat_settings_standard_store();
	struct tool_registry *registry = tool_registry_new();
	struct standard_binding *bound;

	if (!store)
		return NULL;

	if (standard_tool_service_register(standard_tool_service_new(store, NULL), registry) < 0)
		return NULL;

	bound = standard_store_binding(store, modeluse_harness_sid(), modeluse_harness_rev(),
				       NULL);

	if (!bound)
		return NULL;

	*binding = standard_binding_to_val(bound);

	return registry;
}

/**
 * @brief Orders tool specs by name.
 *
 * @param a    First spec (struct tool_spec *).
 * @param b    Second spec.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int compare_specs(const void *a, const void *b, void *ctx)
{
	return strcmp(((const struct tool_spec *)a)->name, ((const struct tool_spec *)b)->name);
}

/**
 * @brief Gives the normative tools in the OpenAI function shape the model sees.
 *
 * @param registry  Registry to read.
 * @return A list of {"type": "function", "function": {"name", "description",
 *         "parameters"}}, sorted by name, limited to the standard tools.
 */

sp_val *modeluse_harness_tool_specs(struct tool_registry *registry)
{
	struct sp_vec *specs = tool_registry_list_specs(registry, NULL);
	const struct sp_set *names = standard_tools_standard_tool_names();
	sp_val *found = spv_list();
	size_t i;

	sp_vec_sort(specs, compare_specs, NULL);

	for (i = 0; i < specs->len; i++) {
		const struct tool_spec *spec = static_cast<const struct tool_spec*>(specs->items[i]);

		if (!sp_set_has(names, spec->name))
			continue;

		spv_append(found, spv_dict_of(
			"type", spv_str("function"), "function",
			spv_dict_of("name", spv_str(spec->name), "description",
				    spv_str(spec->description), "parameters", spec->input_schema,
				    NULL),
			NULL));
	}

	return found;
}

/**
 * @brief Posts a payload to the battery's endpoint.
 *
 * @param payload  The request body.
 * @param timeout  Seconds allowed.
 * @return The decoded answer; NULL with a pending error on failure.
 * @exception HTTPError and its kinds on transport failure or error status.
 */

static sp_val *post(const sp_val *payload, double timeout)
{
	struct sp_http_resp *response = sp_http_post_json(MODELUSE_HARNESS_ENDPOINT, payload,
							  NULL, timeout);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	return sp_http_resp_json(response);
}

/**
 * @brief Gives the first message of a chat completion.
 *
 * @param reply  The decoded answer.
 * @return The message dict; NULL with a pending error.
 * @exception KeyError when the answer has no choices or no message.
 * @exception IndexError when the choices are empty.
 */

static sp_val *first_message(const sp_val *reply)
{
	sp_val *choices = spv_get(reply, "choices"), *choice;

	if (!choices)
		return static_cast<sp_val*>(sp_raise(&KeyError, "'choices'"));

	if (!spv_len(choices))
		return static_cast<sp_val*>(sp_raise(&IndexError, "list index out of range"));

	choice = spv_at(choices, 0);

	if (!spv_has(choice, "message"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'message'"));

	return spv_get(choice, "message");
}

/**
 * @brief Gives a message's content, or "" when it has none.
 *
 * @param message  The message dict.
 * @return The text.
 */

static const char *content_of(const sp_val *message)
{
	const sp_val *content = spv_get(message, "content");

	return spv_is_str(content) && *spv_as_str(content) ? spv_as_str(content) : "";
}

/**
 * @brief Asks the same model one question with no tools.
 *
 * A rewrite may use only what was already retrieved, so it is given no way
 * to retrieve.
 *
 * @param ctx   Unused.
 * @param text  The question.
 * @return The model's text; NULL with a pending error on failure.
 */

static const char *repair_ask(void *ctx, const char *text)
{
	sp_val *payload = spv_dict_of(
		"model", spv_str(MODELUSE_HARNESS_MODEL), "messages",
		spv_list_of(1, spv_dict_of("role", spv_str("user"), "content", spv_str(text), NULL)),
		NULL);
	sp_val *reply, *message;

	spv_update(payload, modeluse_harness_inference());
	reply = post(payload, 600);

	if (!reply)
		return NULL;

	message = first_message(reply);

	return message ? content_of(message) : NULL;
}

/**
 * @brief Gives the pending error as "Type: message" and clears it.
 *
 * @return The text.
 */

static char *take_error(void)
{
	char *text = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());

	sp_err_clear();

	return text;
}

/**
 * @brief Runs one tool and records what it did.
 *
 * A failing tool is recorded, never raised: the model is shown the failure.
 *
 * @param registry   Registry holding the tool.
 * @param context    Execution context of the turn.
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @param origin     Who asked for the call.
 * @return The record: "tool", "arguments", "ok", "result", "metadata",
 *         "origin", and on success "mutation" and "affected_paths".
 */

static sp_val *execute(struct tool_registry *registry, struct tool_execution_context *context,
		       const char *name, sp_val *arguments, const char *origin)
{
	sp_val *record = spv_dict_of("tool", spv_str(name), "arguments", arguments, "ok",
				     spv_bool(false), "result", spv_str(""), "metadata", spv_dict(),
				     "origin", spv_str(origin), NULL);
	struct tool_handler_result *outcome;
	tool_registry_handler_fn handler;
	void *handler_ctx;

	if (tool_registry_handler(registry, name, NULL, &handler, &handler_ctx) < 0) {
		spv_set_str(record, "result", sp_fmt("NO SUCH TOOL: %s", sp_err_msg()));
		sp_err_clear();
		spv_set(record, "unknown_tool", spv_bool(true));

		return record;
	}

	if (!handler) {
		spv_set_str(record, "result", "TypeError: 'NoneType' object is not callable");

		return record;
	}

	outcome = handler(handler_ctx, context, arguments);

	if (!outcome) {
		spv_set_str(record, "result", take_error());

		return record;
	}

	spv_set(record, "ok", spv_bool(true));
	spv_set_str(record, "result", sp_or(outcome->text, ""));
	spv_set(record, "metadata", spv_copy(outcome->metadata));
	spv_set(record, "mutation", spv_bool(outcome->mutation));
	spv_set(record, "affected_paths", spv_from_strv(outcome->affected_paths));

	return record;
}

/**
 * @brief Collects every "std-..." string a tool returned, at any depth.
 *
 * Dict keys are not looked at, only values.
 *
 * @param payload  Decoded result.
 * @param found    List of str, extended in place.
 */

static void harvest_sources(const sp_val *payload, sp_val *found)
{
	sp_val *value;

	if (spv_is_dict(payload)) {
		struct sp_strv *keys = spv_keys(payload);
		size_t i;

		for (i = 0; i < keys->len; i++) {
			value = spv_get(payload, keys->items[i]);

			if (spv_is_str(value) && sp_startswith(spv_as_str(value), "std-"))
				spv_append(found, value);
			else
				harvest_sources(value, found);
		}
	} else if (spv_is_list(payload)) {
		SPV_LIST_FOREACH(payload, value) {
			if (spv_is_str(value) && sp_startswith(spv_as_str(value), "std-"))
				spv_append(found, value);
			else
				harvest_sources(value, found);
		}
	}
}

/**
 * @brief Appends a value to a list unless it is already there.
 *
 * @param list   List.
 * @param value  Value.
 */

static void append_new(sp_val *list, sp_val *value)
{
	if (!spv_contains(list, value))
		spv_append(list, value);
}

/**
 * @brief Adds to a trace every unit a tool call put in front of the model.
 *
 * Whoever made the call: the policy's opening call is retrieval too. Sources
 * come from the record's metadata ("standard_source_ids") and from every
 * "std-..." string found at any depth of its result, when that is JSON.
 * A source already listed is not added again.
 *
 * @param trace   Trace dict; its "sources_returned" list is extended.
 * @param record  Record of one executed call, with "metadata" and "result".
 * @return 0; -1 with a pending error on failure.
 * @exception KeyError when the record or the trace lacks one of those keys.
 */

int modeluse_harness_record_sources(sp_val *trace, const sp_val *record)
{
	sp_val *metadata = spv_get(record, "metadata"), *returned, *ids, *value, *payload;
	sp_val *harvested = spv_list();

	if (!metadata)
		return SP_RAISE_INT(&KeyError, "'metadata'");

	returned = spv_get(trace, "sources_returned");

	if (!returned)
		return SP_RAISE_INT(&KeyError, "'sources_returned'");

	ids = spv_get(metadata, "standard_source_ids");

	if (ids) {
		SPV_LIST_FOREACH(ids, value)
			append_new(returned, value);
	}

	if (!spv_has(record, "result"))
		return SP_RAISE_INT(&KeyError, "'result'");

	payload = sp_json_loads(spv_to_str(spv_get(record, "result")));

	if (!payload) {
		sp_err_clear();

		return 0;
	}

	harvest_sources(payload, harvested);

	SPV_LIST_FOREACH(harvested, value)
		append_new(returned, value);

	return 0;
}

/**
 * @brief Gives the evidence ledger as the trace records it.
 *
 * @param ledger  The policy's evidence ledger.
 * @return A dict of what the guards worked from.
 */

static sp_val *ledger_view(const struct evidence_ledger *ledger)
{
	sp_val *octets = spv_dict(), *words = spv_dict(), *cells = spv_dict();
	struct sp_strv *established = spv_keys(ledger->established);
	struct sp_strv *unresolved = spv_keys(ledger->unresolved);
	struct sp_strv *keys;
	size_t i;

	sp_strv_sort(established);
	sp_strv_sort(unresolved);
	keys = spv_keys(ledger->octet_fields);

	for (i = 0; i < keys->len; i++) {
		const sp_val *item = spv_get(ledger->octet_fields, keys->items[i]);

		spv_set(octets, keys->items[i],
			spv_dict_of("offset", spv_get(item, "offset"), "length",
				    spv_get(item, "length"), NULL));
	}

	keys = spv_keys(ledger->word_fields);

	for (i = 0; i < keys->len; i++)
		spv_set(words, keys->items[i],
			spv_get(spv_get(ledger->word_fields, keys->items[i]), "word_index"));

	keys = spv_keys(ledger->cell_fields);

	for (i = 0; i < keys->len; i++) {
		const sp_val *item = spv_get(ledger->cell_fields, keys->items[i]);

		spv_set(cells, keys->items[i],
			spv_dict_of("label", spv_get(item, "label"), "msb", spv_get(item, "msb"),
				    "lsb", spv_get(item, "lsb"), "page",
				    spv_get(spv_get(item, "provenance"), "page"), NULL));
	}

	return spv_dict_of("established", spv_from_strv(established), "unresolved",
			   spv_from_strv(unresolved), "structures", spv_copy(ledger->structures),
			   "octet_fields", octets, "word_fields", words, "record",
			   spv_copy(ledger->record), "cell_fields", cells, NULL);
}

/**
 * @brief Gives an assistant message that calls one tool on the policy's behalf.
 *
 * @param id         Identifier of the call.
 * @param injection  The policy's call.
 * @return The message.
 */

static sp_val *policy_call(const char *id, const struct injection *injection)
{
	return spv_dict_of(
		"role", spv_str("assistant"), "content", NULL, "tool_calls",
		spv_list_of(1, spv_dict_of(
				       "id", spv_str(id), "type", spv_str("function"), "function",
				       spv_dict_of("name", spv_str(injection->tool), "arguments",
						   spv_str(sp_json_dumps(injection->arguments)),
						   NULL),
				       NULL)),
		NULL);
}

/**
 * @brief Gives the tool message that carries a result back to the model.
 *
 * @param id      Identifier of the call answered.
 * @param record  Record of the executed call.
 * @return The message.
 */

static sp_val *tool_message(const char *id, const sp_val *record)
{
	return spv_dict_of("role", spv_str("tool"), "tool_call_id", spv_str(id), "content",
			   spv_str(sp_cpslice(spv_get_str(record, "result"), 0, RESULT_CHARS)),
			   NULL);
}

/**
 * @brief What one question's loop works on.
 */

struct turn {
	struct tool_registry *registry;
	struct tool_execution_context *context;
	struct standard_answer_policy *policy;
	sp_val *trace;
	sp_val *messages;
};

/**
 * @brief Runs one executed call through the policy and into the trace.
 *
 * @param turn       The turn.
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @param origin     Who asked for the call; NULL for the model.
 * @return The record; NULL with a pending error.
 */

static sp_val *run_call(struct turn *turn, const char *name, sp_val *arguments,
			const char *origin)
{
	sp_val *record = execute(turn->registry, turn->context, name, arguments,
				 origin ? origin : STANDARD_ANSWER_POLICY_MODEL);
	const char *result = spv_get_str(record, "result");

	standard_answer_policy_observe_tool_result(turn->policy, name, result, origin, NULL);

	if (sp_err())
		return NULL;

	if (!origin)
		standard_answer_policy_observe_code_read(turn->policy, name, arguments, result);

	spv_append(spv_get(turn->trace, "calls"), record);

	if (modeluse_harness_record_sources(turn->trace, record) < 0)
		return NULL;

	return record;
}

/**
 * @brief Runs a call the policy decided on and shows it to the model as a call.
 *
 * @param turn       The turn.
 * @param id         Identifier given to the call.
 * @param injection  The policy's call.
 * @return 0; -1 with a pending error.
 */

static int run_injection(struct turn *turn, const char *id, const struct injection *injection)
{
	sp_val *record = run_call(turn, injection->tool, spv_copy(injection->arguments),
				  injection->origin);

	if (!record)
		return -1;

	spv_append(turn->messages, policy_call(id, injection));
	spv_append(turn->messages, tool_message(id, record));

	return 0;
}

/**
 * @brief Runs the model's tool calls of one round.
 *
 * @param turn   The turn.
 * @param calls  The calls, a list.
 * @return 0; -1 with a pending error.
 */

static int run_model_calls(struct turn *turn, const sp_val *calls)
{
	sp_val *call;

	SPV_LIST_FOREACH(calls, call) {
		sp_val *function = spv_get(call, "function"), *arguments, *record;
		const char *raw;

		if (!function || !spv_has(function, "name"))
			return SP_RAISE_INT(&KeyError, !function ? "'function'" : "'name'");

		raw = spv_get_str(function, "arguments");
		raw = sp_empty(raw) ? "{}" : raw;
		arguments = sp_json_loads(raw);

		if (!arguments) {
			if (!sp_err_is(&ValueError))
				return -1;

			sp_err_clear();
			arguments = spv_dict_of("__unparsable__", spv_str(raw), NULL);
		}

		record = run_call(turn, spv_get_str(function, "name"), arguments, NULL);

		if (!record)
			return -1;

		spv_append(turn->messages,
			   tool_message(sp_or(spv_get_str(call, "id"), ""), record));
	}

	return 0;
}

/**
 * @brief Runs the rounds of one question until the model answers or the budget ends.
 *
 * @param turn        The turn.
 * @param specs       Tools shown to the model.
 * @param max_rounds  Rounds allowed.
 * @return 0; -1 with a pending error, which may be a transport failure.
 */

static int run_rounds(struct turn *turn, const sp_val *specs, int64_t max_rounds)
{
	struct injection *opening = standard_answer_policy_opening(turn->policy);
	int64_t round;

	/* The standard is read before the first round, not after the last one. */

	if (opening && run_injection(turn, "policy-opening", opening) < 0)
		return -1;

	for (round = 0; round < max_rounds; round++) {
		sp_val *payload, *reply, *choice, *kept = spv_dict(), *calls;
		struct sp_strv *keys;
		int64_t rounds = spv_get_int(turn->trace, "rounds", 0) + 1;
		size_t i;

		spv_set_int(turn->trace, "rounds", rounds);
		payload = spv_dict_of("model", spv_str(MODELUSE_HARNESS_MODEL), "messages",
				      turn->messages, "tools", specs, NULL);
		spv_update(payload, modeluse_harness_inference());
		reply = post(payload, 600);

		if (!reply)
			return -1;

		choice = first_message(reply);

		if (!choice)
			return -1;

		keys = spv_keys(choice);

		for (i = 0; i < keys->len; i++) {
			if (sp_streq(keys->items[i], "role") || sp_streq(keys->items[i], "content") ||
			    sp_streq(keys->items[i], "tool_calls"))
				spv_set(kept, keys->items[i], spv_get(choice, keys->items[i]));
		}

		spv_append(turn->messages, kept);
		calls = spv_get(choice, "tool_calls");

		if (!spv_truthy(calls)) {
			const char *answer = content_of(choice);
			struct injection *injected;

			injected = standard_answer_policy_answer_boundary(turn->policy, answer);

			if (injected) {
				/* The answer without evidence never stands. */

				spv_pop(turn->messages, -1);

				if (run_injection(turn, "policy-0", injected) < 0)
					return -1;

				continue;
			}

			spv_set_str(turn->trace, "answer", answer);
			turn->policy->stopped_by = STANDARD_ANSWER_POLICY_STOPPED_BY_MODEL;

			return 0;
		}

		if (run_model_calls(turn, calls) < 0)
			return -1;

		standard_answer_policy_close_round(turn->policy, rounds);
	}

	spv_set_str(turn->trace, "error", "MAX_ROUNDS");
	turn->policy->stopped_by = STANDARD_ANSWER_POLICY_STOPPED_BY_BUDGET;

	return 0;
}

/**
 * @brief Runs one question through the real loop and gives the whole trace.
 *
 * The policy's opening retrieval, when it has one, is executed before the
 * first round and shown to the model as a tool call of its own. Each round
 * posts the conversation with the tools; the model's tool calls are executed
 * and observed by the policy. When the model answers, the policy may inject
 * one deterministic retrieval instead of letting an answer without evidence
 * stand. The policy's repair step asks the same model with no tools. The
 * finished answer goes through the policy's final boundary exactly as
 * production runs it.
 *
 * A transport failure does not raise: it is recorded under "error" and the
 * trace is finalised with what was gathered.
 *
 * @param question    The question.
 * @param registry    Registry holding the normative tools.
 * @param binding     Binding dict, as modeluse_harness_build_registry() gives.
 * @param system      System prompt; NULL for none.
 * @param max_rounds  Rounds allowed; MODELUSE_HARNESS_MAX_ROUNDS by default.
 * @return The trace dict: "question", "calls", "answer", "rounds", "error"
 *         (None, "MAX_ROUNDS" or the transport failure), "sources_returned",
 *         "latency_s", "messages", the policy's own trace keys and
 *         "guard_ledger"; NULL with a pending error on failure.
 * @exception AttributeError when the binding is empty: no policy applies to the turn.
 * @exception KeyError when the server's answer lacks an expected member.
 */

sp_val *modeluse_harness_run_case(const char *question, struct tool_registry *registry,
				  sp_val *binding, const char *system, int64_t max_rounds)
{
	struct turn turn = { .registry = registry, .messages = spv_list() };
	sp_val *specs = modeluse_harness_tool_specs(registry);
	double started;
	char *answer;

	if (!sp_empty(system))
		spv_append(turn.messages, spv_dict_of("role", spv_str("system"), "content",
						      spv_str(system), NULL));

	spv_append(turn.messages,
		   spv_dict_of("role", spv_str("user"), "content", spv_str(question), NULL));
	turn.context = tool_execution_context_new(
		"task_modeluse01", trace_emitter_new(&null_trace_recorder_new()->base), spv_dict());
	turn.context->metadata = spv_dict_of("standard_binding", binding, NULL);
	turn.trace = spv_dict_of("question", spv_str(question), "calls", spv_list(), "answer",
				 spv_str(""), "rounds", spv_int(0), "error", NULL,
				 "sources_returned", spv_list(), "latency_s", spv_float(0.0), NULL);
	turn.policy = standard_answer_policy_policy_for(binding, question, repair_ask, NULL);

	if (!turn.policy) {
		if (!sp_err())
			sp_raise(&AttributeError, "'NoneType' object has no attribute 'opening'");

		return NULL;
	}

	started = sp_time_now();

	if (run_rounds(&turn, specs, max_rounds) < 0) {
		if (!sp_err_is(&OSError) && !sp_err_is(&TimeoutError))
			return NULL;

		spv_set_str(turn.trace, "error", take_error());
	}

	/* The whole context the model saw, so a preference example can reuse it. */

	spv_set(turn.trace, "messages", turn.messages);
	spv_set(turn.trace, "latency_s", spv_float(rint((sp_time_now() - started) * 10) / 10));

	answer = standard_answer_policy_finalize(turn.policy, spv_get_str(turn.trace, "answer"),
						 spv_get(turn.trace, "rounds"), NULL);

	if (!answer)
		return NULL;

	spv_set_str(turn.trace, "answer", answer);
	spv_update(turn.trace, standard_answer_policy_trace(turn.policy));
	spv_set(turn.trace, "guard_ledger", ledger_view(turn.policy->evidence));

	return turn.trace;
}
