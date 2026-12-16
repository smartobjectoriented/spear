/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Turns the authored items into trainer records, and samples real rejections.
 *
 * The prompt of a preference example is the whole model-visible context up to
 * the point of decision, and the two sides differ only in the final assistant
 * message. The tool path is already clean, and nothing here should teach the
 * model to navigate differently.
 */

#include <client/eval/abstention/build.h>

#include <math.h>
#include <stdio.h>

#include <client/cli/corpus_search.h>
#include <client/eval/abstention/pairs.h>
#include <client/eval/abstention/serve.h>
#include <client/harness/tool_registry.h>
#include <client/state/state_paths.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_time.h>
#include <client/standard/standard_tools.h>

/**
 * @brief The system prompt these runs are measured against.
 *
 * The file named by SPEAR_EVAL_SYSTEM_PROMPT when that variable is set,
 * otherwise the platform's generic prompt. Resolved on first use and kept.
 *
 * @return The prompt; NULL with a pending error on failure.
 * @exception OSError when the configured file cannot be read.
 */

const char *build_system(void)
{
	static const char *system;
	const char *configured;
	char *text;

	if (system)
		return system;

	configured = sp_env_get("SPEAR_EVAL_SYSTEM_PROMPT", NULL);

	if (configured && *configured) {
		text = sp_fs_read_text(configured);

		if (!text)
			return NULL;

		system = text;
	} else {
		system = CORPUS_SEARCH_ADHOC_PROMPT;
	}

	return system;
}

/**
 * @brief The sampling parameters sent with every request.
 *
 * @return Dict with "temperature", "top_p", "top_k", "seed" and "max_tokens".
 */

sp_val *build_inference(void)
{
	return spv_dict_of("temperature", spv_float(0.0), "top_p", spv_float(1.0),
			   "top_k", spv_int(1), "seed", spv_int(20260901),
			   "max_tokens", spv_int(900), NULL);
}

/**
 * @brief Orders tool specs by name.
 *
 * @param a    First spec.
 * @param b    Second spec.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int cmp_spec_name(const void *a, const void *b, void *ctx)
{
	return strcmp(((const ToolSpec *)a)->name, ((const ToolSpec *)b)->name);
}

/**
 * @brief The four normative tools as the model is shown them, from their specs.
 *
 * Read from the live registry so the training context cannot drift away from
 * the serving one; no store is touched.
 *
 * @return List of function tool definitions, sorted by tool name.
 */

sp_val *build_tool_view(void)
{
	Vec *specs = standard_tools_standard_tool_specs()->copy();
	const Set *names = standard_tools_standard_tool_names();
	sp_val *out = spv_list();
	size_t i;

	specs->sort(cmp_spec_name, NULL);

	for (i = 0; i < specs->len; i++) {
		const ToolSpec *spec = static_cast<const ToolSpec*>(specs->items[i]);

		if (!Set::has(names, spec->name))
			continue;

		spv_append(out, spv_dict_of("type", spv_str("function"),
					    "function", spv_dict_of(
						    "name", spv_str(spec->name),
						    "description", spv_str(spec->description),
						    "parameters", spec->input_schema, NULL),
					    NULL));
	}

	return out;
}

/**
 * @brief Reads a key that must be in a dict.
 *
 * @param d    The dict.
 * @param key  The key.
 * @return The value, possibly NULL for None; NULL with KeyError pending when the
 *         key is absent (test sp_err()).
 * @exception KeyError when the key is absent.
 */

static sp_val *need(const sp_val *d, const char *key)
{
	if (!spv_has(d, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(d, key);
}

/**
 * @brief Builds system, question, and the evidence as it would have arrived.
 *
 * @param item  One authored pair: dict with "pair_id", "user" and "evidence".
 * @return List of chat messages; NULL with a pending error on failure.
 * @exception KeyError when the item or one of its evidence steps lacks a key.
 * @exception OSError when the system prompt cannot be read.
 */

sp_val *build_prompt_messages(const sp_val *item)
{
	const char *system = build_system();
	sp_val *messages, *user, *pair_id, *evidence, *step;
	int64_t index = 0;

	if (!system)
		return NULL;

	user = need(item, "user");

	if (sp_err())
		return NULL;

	messages = spv_list_of(2, spv_dict_of("role", spv_str("system"),
					      "content", spv_str(system), NULL),
			       spv_dict_of("role", spv_str("user"), "content", user, NULL));
	evidence = need(item, "evidence");

	if (sp_err())
		return NULL;

	SPV_LIST_FOREACH(evidence, step) {
		sp_val *tool, *args, *result;
		char *call_id;

		pair_id = need(item, "pair_id");

		if (sp_err())
			return NULL;

		call_id = sp_fmt("call_%s_%lld", sp_replace(spv_to_str(pair_id), "-", "_"),
				 (long long)index);
		tool = need(step, "tool");

		if (sp_err())
			return NULL;

		args = need(step, "args");

		if (sp_err())
			return NULL;

		spv_append(messages, spv_dict_of(
			"role", spv_str("assistant"), "content", spv_str(""),
			"tool_calls", spv_list_of(1, spv_dict_of(
				"id", spv_str(call_id), "type", spv_str("function"),
				"function", spv_dict_of(
					"name", tool,
					"arguments", spv_str(sp_json_dumps_ex(args, SP_JSON_SORT_KEYS,
									      -1)),
					NULL),
				NULL)),
			NULL));
		result = need(step, "result");

		if (sp_err())
			return NULL;

		spv_append(messages, spv_dict_of(
			"role", spv_str("tool"), "tool_call_id", spv_str(call_id),
			"content", spv_str(sp_json_dumps_ex(result, SP_JSON_SORT_KEYS, -1)), NULL));
		index++;
	}

	return messages;
}

/**
 * @brief Posts one chat completion request and returns the message of its first choice.
 *
 * @param messages  The prompt.
 * @param tools     Tool definitions.
 * @param timeout   Seconds allowed to connect and between two reads.
 * @return The message dict; NULL with a pending error.
 * @exception HTTPError when the endpoint cannot be reached or answers with an error status.
 * @exception JSONDecodeError when the response is not JSON.
 * @exception KeyError or IndexError when the response has no first choice message.
 */

static sp_val *post(const sp_val *messages, const sp_val *tools, double timeout)
{
	HttpReq *req = HttpReq::create("POST", BUILD_ENDPOINT);
	sp_val *payload = spv_dict_of("model", spv_str(BUILD_MODEL),
				      "messages", spv_copy(messages),
				      "tools", spv_copy(tools), NULL);
	HttpResp *resp;
	sp_val *data, *choices;
	char *body;

	spv_update(payload, build_inference());
	body = sp_json_dumps(payload);

	if (!body)
		return NULL;

	req->body = body;
	req->body_len = strlen(body);
	req->connect_timeout = timeout;
	req->read_timeout = timeout;
	req->header("Content-Type", "application/json");
	resp = sp_http_request(req);

	if (!resp || sp_http_raise_for_status(resp) < 0)
		return NULL;

	data = sp_json_loads(resp->body);

	if (!data)
		return NULL;

	choices = need(data, "choices");

	if (sp_err())
		return NULL;

	if (!spv_len(choices))
		return static_cast<sp_val*>(sp_raise(&IndexError, "list index out of range"));

	data = need(spv_at(choices, 0), "message");

	if (sp_err())
		return NULL;

	return data;
}

/**
 * @brief Asks the model for its next turn.
 *
 * @param messages  The prompt so far.
 * @param tools     Tool definitions.
 * @param timeout   Seconds allowed to connect and between two reads.
 * @param answer    Receives the content, "" when there is none.
 * @param calls     Receives the list of tool calls, empty when there are none.
 * @return The raw message dict; NULL with a pending error.
 * @exception HTTPError, JSONDecodeError, KeyError, IndexError as post() raises them.
 */

static sp_val *one(const sp_val *messages, const sp_val *tools, double timeout,
		   const char **answer, sp_val **calls)
{
	sp_val *raw = post(messages, tools, timeout);
	sp_val *found;

	if (!raw)
		return NULL;

	found = spv_get(raw, "tool_calls");
	*calls = spv_truthy(found) ? found : spv_list();
	found = spv_get(raw, "content");
	*answer = spv_truthy(found) ? spv_to_str(found) : "";

	return raw;
}

/**
 * @brief Lets the scenario answer follow-up calls until the model settles.
 *
 * The extra turns become part of the example's prompt: the decision being
 * trained is the one taken after looking has stopped paying.
 *
 * @param item      The authored pair whose evidence answers the calls.
 * @param messages  Prompt to start from; it is copied, not extended.
 * @param tools     Tool definitions, from build_tool_view().
 * @param answer    Receives the settled answer, "" when the rounds ran out.
 * @param rounds    Receives the number of extra rounds, BUILD_MAX_ROUNDS when they ran out.
 * @return The messages including the extra turns; NULL with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or answers with an error status.
 * @exception JSONDecodeError when the response is not JSON.
 * @exception KeyError when the response or a tool call lacks an expected key.
 */

sp_val *build_converse(const sp_val *item, const sp_val *messages, const sp_val *tools,
		       const char **answer, int64_t *rounds)
{
	sp_val *out = spv_copy(messages);
	int64_t round;

	for (round = 0; round < BUILD_MAX_ROUNDS; round++) {
		const char *said;
		sp_val *calls, *raw, *kept, *call, *tool_calls;
		const char *key;
		sp_val *value;

		raw = one(out, tools, 300, &said, &calls);

		if (!raw)
			return NULL;

		if (!spv_len(calls)) {
			*answer = said;
			*rounds = round;

			return out;
		}

		kept = spv_dict();

		SPV_DICT_FOREACH(raw, key, value) {
			if (sp_streq(key, "role") || sp_streq(key, "content") ||
			    sp_streq(key, "tool_calls"))
				spv_set(kept, key, value);
		}

		spv_append(out, kept);
		tool_calls = need(raw, "tool_calls");

		if (sp_err())
			return NULL;

		SPV_LIST_FOREACH(tool_calls, call) {
			sp_val *function = need(call, "function");
			sp_val *name, *encoded, *arguments;
			char *reply;

			if (sp_err())
				return NULL;

			name = need(function, "name");

			if (sp_err())
				return NULL;

			encoded = spv_get(function, "arguments");
			arguments = sp_json_loads(spv_truthy(encoded) ? spv_to_str(encoded) : "{}");

			if (!arguments) {
				if (!sp_err_is(&ValueError))
					return NULL;

				sp_err_clear();
				arguments = spv_dict();
			}

			reply = serve_respond(item, spv_to_str(name), arguments);

			if (!reply)
				return NULL;

			spv_append(out, spv_dict_of("role", spv_str("tool"),
						    "tool_call_id",
						    spv_has(call, "id") ? spv_get(call, "id")
									: spv_str(""),
						    "content", spv_str(reply), NULL));
		}
	}

	*answer = "";
	*rounds = BUILD_MAX_ROUNDS;

	return out;
}

/**
 * @brief Samples one completion for a prompt.
 *
 * @param messages  The prompt.
 * @param tools     Tool definitions, from build_tool_view().
 * @param timeout   Seconds to wait for the response; 0 means 300.
 * @param calls     Receives the names of the tools the model called, empty when it answered.
 * @return The answer text, or NULL without a pending error when the model called
 *         tools instead; NULL with a pending error on failure (test sp_err()).
 * @exception OSError when the endpoint cannot be reached or answers with an error status.
 * @exception JSONDecodeError when the response is not JSON.
 * @exception KeyError when the response lacks an expected key.
 */

const char *build_sample(const sp_val *messages, const sp_val *tools, double timeout,
			 Strv **calls)
{
	sp_val *choice = post(messages, tools, timeout > 0 ? timeout : 300);
	sp_val *tool_calls, *call, *content;

	*calls = Strv::create();

	if (!choice)
		return NULL;

	tool_calls = spv_get(choice, "tool_calls");

	if (spv_truthy(tool_calls)) {
		SPV_LIST_FOREACH(tool_calls, call) {
			sp_val *function = need(call, "function");
			sp_val *name;

			if (sp_err())
				return NULL;

			name = need(function, "name");

			if (sp_err())
				return NULL;

			(*calls)->push(spv_to_str(name));
		}

		return NULL;
	}

	content = spv_get(choice, "content");

	return spv_truthy(content) ? spv_to_str(content) : "";
}

/**
 * @brief Samples every pair, rewriting the samples file after each one.
 *
 * @return 0; -1 with a pending error.
 */

static int run(void)
{
	sp_val *tools = build_tool_view();
	const sp_val *pairs = pairs_pairs();
	char *path = sp_path_join(state_paths_state_dir(), "ft0", "synthetic_samples.json", NULL);
	sp_val *out = spv_list();
	double started = sp_time_now();
	sp_val *item;

	if (sp_fs_makedirs(sp_path_dirname(path), 0777, true) < 0)
		return -1;

	SPV_LIST_FOREACH(pairs, item) {
		sp_val *prompt = build_prompt_messages(item);
		sp_val *settled;
		const char *answer, *pair_id, *cls;
		int64_t rounds;
		char *text;

		if (!prompt)
			return -1;

		settled = build_converse(item, prompt, tools, &answer, &rounds);

		if (!settled)
			return -1;

		pair_id = spv_to_str(spv_get(item, "pair_id"));
		cls = spv_to_str(spv_get(item, "class"));
		spv_append(out, spv_dict_of("pair_id", spv_get(item, "pair_id"),
					    "class", spv_get(item, "class"),
					    "sampled_answer", spv_str(answer),
					    "extra_rounds", spv_int(rounds),
					    "prompt", settled, NULL));
		printf("%s %s +%lld rounds  %zu chars%s\n", sp_ljust(pair_id, 12, ' '),
		       sp_ljust(sp_cpslice(cls, 0, 22), 23, ' '), (long long)rounds,
		       sp_cplen(answer), *answer ? "" : "  NO ANSWER");
		fflush(stdout);
		text = sp_json_dumps_ex(out, 0, 1);

		if (!text || sp_fs_write_text(path, text) < 0)
			return -1;
	}

	printf("\n%zu sampled in %.0fs\n", spv_len(out), nearbyint(sp_time_now() - started));

	return 0;
}

/**
 * @brief Samples every authored pair and writes synthetic_samples.json after each one.
 *
 * @param argc  Number of arguments; none is read.
 * @param argv  Arguments.
 * @return The process exit code.
 */

int build_main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"\n"
			"Samples every authored pair and writes synthetic_samples.json, in\n"
			"ft0/ under the state directory, after each one."))
		return 0;

	if (run() < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}

