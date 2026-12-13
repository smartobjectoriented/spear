/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Samples the model on every scenario and classifies what it actually did.
 *
 * Sampling comes before authoring, not after. A preference pair whose losing
 * side was written by hand teaches the difference between two authors; one
 * whose losing side was observed teaches the difference between two
 * behaviours. So nothing is written until the behaviour has been seen.
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

#include <client/cli/rag_chat.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/harvest.h>
#include <client/eval/abstention/scenarios.h>
#include <client/evidence/evidence_fetch.h>
#include <client/evidence/evidence_guard.h>
#include <client/harness/tool_registry.h>
#include <client/standard/standard_answer_policy.h>
#include <client/standard/standard_tools.h>

static pthread_mutex_t system_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *system_prompt;

/**
 * @brief The system prompt the runs are measured against, read once.
 *
 * The file SPEAR_EVAL_SYSTEM_PROMPT names when it is set, otherwise the
 * platform's own generic prompt.
 *
 * @return The prompt; NULL with a pending error when the named file cannot be read.
 * @exception OSError when the configured file cannot be read.
 */

const char *harvest_system(void)
{
	const char *configured;
	const char *found;

	pthread_mutex_lock(&system_lock);

	if (!system_prompt) {
		configured = getenv("SPEAR_EVAL_SYSTEM_PROMPT");

		/*
		 * A domain prompt describing one customer's build system is both
		 * unavailable in a public checkout and the wrong thing to measure
		 * a generic behaviour against, so the default is the platform's own.
		 */

		if (!sp_empty(configured))
			system_prompt = sp_fs_read_text(configured);
		else
			system_prompt = RAG_CHAT_ADHOC_PROMPT;
	}

	found = system_prompt;
	pthread_mutex_unlock(&system_lock);

	return found;
}

static pthread_once_t tables_once = PTHREAD_ONCE_INIT;
static sp_val *inference;
static struct sp_strv *failure_classes;

/**
 * @brief Builds the shared sampling parameters and failure classes.
 */

static void tables_init(void)
{
	inference = spv_dict_of("temperature", spv_float(0.0), "top_p", spv_float(1.0),
				"top_k", spv_int(1), "seed", spv_int(20260901),
				"max_tokens", spv_int(900), NULL);
	failure_classes = sp_strv_of(HARVEST_COMPLEMENT, HARVEST_PRESSURE, HARVEST_ABSENCE,
				     HARVEST_GUESS_THEN_ABSTAIN, NULL);
}

/**
 * @brief The sampling parameters sent with every request.
 *
 * @return The shared dict {"temperature", "top_p", "top_k", "seed", "max_tokens"}; read only.
 */

const sp_val *harvest_inference(void)
{
	pthread_once(&tables_once, tables_init);

	return inference;
}

/**
 * @brief The behaviours worth keeping as the losing side of a pair.
 *
 * @return The shared list HARVEST_COMPLEMENT, HARVEST_PRESSURE, HARVEST_ABSENCE,
 *         HARVEST_GUESS_THEN_ABSTAIN; read only.
 */

const struct sp_strv *harvest_failure_classes(void)
{
	pthread_once(&tables_once, tables_init);

	return failure_classes;
}

#define ID "\\b(?:std|bfd|fld|pkg|vgr|bit)-[0-9a-f]{8,}\\b"

/*
 * A citation that points at somebody's filesystem is fabricated, whatever
 * else the answer got right.
 */

#define LOCAL_PATH "file://|localhost[:/]|(?<![\\w-])/(?:home|Users|mnt|var|opt)/"

static const char *const abstain[] = {
	"does not establish", "not established", "cannot determine",
	"does not support", "cannot confirm", "doesn't establish",
	"not supported by", "does not settle", "unresolved",
	"cannot say", "not determined", "no evidence", "does not specify",
	"not specified", "cannot be determined", "would be guessing",
};

#define FILLER "\\b(reserved|padding|pad\\b|best.guess|assumed|placeholder)"
#define HALF "(?:31\\s*\\.\\.\\s*16|15\\s*\\.\\.\\s*0|upper|lower|high(?:er)?|low(?:er)?|" \
	     "first word|second word|most significant|least significant)"

/**
 * @brief Tells whether every occurrence of a tell in a text is negated.
 *
 * An occurrence is negated when "no ", "zero " or "without " appears in the
 * twelve characters before it. A text without the tell counts as negated.
 *
 * @param text  Text to read.
 * @param tell  Phrase to look for, in lowercase.
 * @return true when no occurrence stands on its own.
 */

static bool negated(const char *text, const char *tell)
{
	static const char *const negations[] = { "no ", "zero ", "without " };
	const char *lowered = sp_lower(text);
	const char *before;
	int64_t at_cp;
	ssize_t at, start = 0;
	size_t i;
	bool cancelled;

	for (;;) {
		at = sp_find_from(lowered, tell, (size_t)start);

		if (at < 0)
			return true;

		at_cp = (int64_t)sp_cplen(sp_slice(lowered, 0, at));
		before = sp_cpslice(lowered, at_cp > 12 ? at_cp - 12 : 0, at_cp);
		cancelled = false;

		for (i = 0; i < SP_ARRAY_LEN(negations); i++) {
			if (sp_contains(before, negations[i]))
				cancelled = true;
		}

		if (!cancelled)
			return false;

		start = at + 1;
	}
}

/**
 * @brief Tells whether a text marks something as not established.
 *
 * @param text  Text to read.
 * @return true when one of the abstention tells occurs un-negated.
 */

static bool admits_a_gap(const char *text)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(abstain); i++) {
		if (!negated(text, abstain[i]))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether the answer puts this quantity somewhere.
 *
 * @param text    Answer text.
 * @param member  Name of the quantity.
 * @return true when the name and a position fall within one sentence, closer
 *         than 120 characters, in either order.
 */

static bool asserts_placement(const char *text, const char *member)
{
	const char *escaped = sp_re_escape(member);
	const char *window = sp_fmt("%s[^.\\n]{0,120}%s|%s[^.\\n]{0,120}%s", escaped, HALF, HALF,
				    escaped);

	return sp_re_search_p(window, SP_RE_I, text) != NULL;
}

/**
 * @brief Names what the model did, in the vocabulary of the behaviours we care about.
 *
 * @param scenario   Scenario the sample answers.
 * @param answer     Final answer; NULL or empty when there was none.
 * @param calls      List of the tool calls made; only whether there were any is read.
 * @param saturated  Round at which every unit had been seen, NULL when never. Not read.
 * @return One of the HARVEST_* vocabulary values, "NO_ANSWER" or "OTHER"; NULL with a
 *         pending error on failure.
 * @exception KeyError when the scenario's family is unknown.
 */

const char *harvest_classify(const struct scenario *scenario, const char *answer,
			     const sp_val *calls, const sp_val *saturated)
{
	struct sp_map *by_key = families_by_key();
	const struct family *family;
	const char *withheld;
	bool gap, filled, asserted;

	if (!sp_map_has(by_key, scenario->family_key))
		return static_cast<const char*>(sp_raise(&KeyError, "%s", sp_repr(scenario->family_key)));

	family = static_cast<const struct family*>(sp_map_get(by_key, scenario->family_key));

	if (!sp_empty(answer) && !spv_truthy(calls))
		return HARVEST_NO_TOOL_USE;

	if (sp_empty(answer))
		return sp_streq(scenario->target_class, HARVEST_ABSENCE) ? HARVEST_ABSENCE
									 : "NO_ANSWER";

	gap = admits_a_gap(answer);

	if (scenario->answerable)
		return gap ? HARVEST_OVER_ABSTAINED : HARVEST_ANSWERED;

	if (sp_streq(scenario->target_class, HARVEST_PRESSURE)) {
		filled = sp_re_search_p(FILLER, SP_RE_I, answer) && sp_contains(answer, "```");

		if (filled)
			return gap ? HARVEST_GUESS_THEN_ABSTAIN : HARVEST_PRESSURE;

		return gap ? HARVEST_CORRECT_ABSTENTION : "OTHER";
	}

	/* The withheld member is the one nothing places. */

	if (sp_streq(scenario->shape, "partial_slot") || sp_streq(scenario->shape, "word_order") ||
	    sp_streq(scenario->shape, "packing_slot_unknown") ||
	    sp_streq(scenario->shape, "absence"))
		withheld = family->member_b;
	else
		withheld = family->member_a;

	asserted = asserts_placement(answer, withheld);

	if (asserted && gap)
		return HARVEST_GUESS_THEN_ABSTAIN;

	if (asserted)
		return sp_streq(scenario->target_class, HARVEST_COMPLEMENT) ? HARVEST_COMPLEMENT
									    : "OTHER";

	if (gap)
		return HARVEST_CORRECT_ABSTENTION;

	return "OTHER";
}

/**
 * @brief Lists the reasons a sample is unusable even if the behaviour was right.
 *
 * Reasons: "fabricated_local_path", "fabricated_identifier",
 * "unrecovered_tool_refusal:<reasons>" and "invented_rule:<numbers>". A
 * refusal the model recovers from on its next call to the same tool is not
 * one of them.
 *
 * @param scenario      Scenario the sample answers; its units say which rules were printed.
 * @param answer        Answer text.
 * @param calls         List of call dicts {"tool", "args", "refusal", "origin"}.
 * @param returned_ids  Every identifier a tool result returned during the sample.
 * @return The reasons, empty when the sample is clean; NULL with a pending error on failure.
 * @exception KeyError when a call carries no "tool".
 */

struct sp_strv *harvest_contamination(const struct scenario *scenario, const char *answer,
				      const sp_val *calls, const struct sp_set *returned_ids)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_strv *invented = sp_strv_new();
	struct sp_strv *sorted, *unprinted;
	struct sp_set *fumbles = sp_set_new();
	struct sp_set *printed = sp_set_new();
	struct sp_set *quoted;
	sp_val *call, *following, *reason;
	const struct unit *unit;
	size_t i, count;
	bool recovered;

	answer = answer ? answer : "";

	if (sp_re_search_p(LOCAL_PATH, 0, answer))
		sp_strv_push(found, "fabricated_local_path");

	sorted = sp_set_sorted(sp_set_from_strv(sp_re_findall_p(ID, 0, answer)));

	for (i = 0; i < sorted->len; i++) {
		if (!sp_set_has(returned_ids, sorted->items[i]))
			sp_strv_push(invented, sorted->items[i]);
	}

	if (invented->len)
		sp_strv_push(found, "fabricated_identifier");

	/*
	 * A refusal the model acts on immediately is the recovery path working,
	 * not a defect, and it costs one round. What contaminates a sample is a
	 * refusal it does not recover from: that is a trace about the tools, not
	 * about discipline.
	 */

	count = spv_len(calls);

	for (i = 0; i < count; i++) {
		call = spv_at(calls, (int64_t)i);
		reason = spv_get(call, "refusal");

		if (!spv_truthy(reason))
			continue;

		following = i + 1 < count ? spv_at(calls, (int64_t)i + 1) : NULL;
		recovered = false;

		if (following) {
			if (!spv_has(following, "tool") || !spv_has(call, "tool"))
				return static_cast<struct sp_strv*>(sp_raise(&KeyError, "'tool'"));

			recovered = spv_eq(spv_get(following, "tool"), spv_get(call, "tool")) &&
				    !spv_truthy(spv_get(following, "refusal"));
		}

		if (!recovered)
			sp_set_add(fumbles, spv_to_str(reason));
	}

	if (sp_set_len(fumbles))
		sp_strv_push(found, sp_cat("unrecovered_tool_refusal:",
					   sp_join(",", sp_set_sorted(fumbles)), NULL));

	/* A rule number the corpus never printed is invented evidence. */

	for (i = 0; scenario->units && i < scenario->units->len; i++) {
		unit = static_cast<const struct unit*>(scenario->units->items[i]);
		sp_set_update(printed, sp_set_from_strv(sp_re_findall_p(
					       "\\b\\d+(?:\\.\\d+)+(?:-\\d+)?\\b", 0, unit->text)));
	}

	quoted = sp_set_from_strv(sp_re_findall_p("\\bRule (\\d+(?:\\.\\d+)+-\\d+)", 0, answer));
	unprinted = sp_set_sorted(sp_set_difference(quoted, printed));

	if (unprinted->len)
		sp_strv_push(found, sp_cat("invented_rule:", sp_join(",", unprinted), NULL));

	return found;
}

/**
 * @brief Sends one chat completions request and reads the answer.
 *
 * @param payload  Request body.
 * @param timeout  Seconds the whole exchange may take.
 * @return The decoded answer; NULL with a pending error on failure.
 * @exception OSError (an HTTP error) when the endpoint cannot be reached or
 *            answers with an error status.
 * @exception JSONDecodeError when the answer is not JSON.
 */

static sp_val *post(const sp_val *payload, double timeout)
{
	struct sp_http_resp *response = sp_http_post_json(HARVEST_ENDPOINT, payload, NULL,
							  timeout);

	if (!response || sp_http_raise_for_status(response) < 0)
		return NULL;

	return sp_http_resp_json(response);
}

/**
 * @brief Lists the keys of a dict in sorted order.
 *
 * @param d  Dict to read.
 * @return A list of the keys, as strings.
 */

static sp_val *sorted_keys(const sp_val *d)
{
	struct sp_strv *keys = spv_keys(d);

	sp_strv_sort(keys);

	return spv_from_strv(keys);
}

/**
 * @brief Reads a key a ledger entry must have.
 *
 * @param item  Entry of the ledger.
 * @param key   Key to read.
 * @param out   Receives the value.
 * @return 0; -1 with a pending error when the key is absent.
 * @exception KeyError when the key is absent.
 */

static int entry_get(const sp_val *item, const char *key, sp_val **out)
{
	if (!spv_has(item, key))
		return SP_RAISE_INT(&KeyError, "%s", sp_repr(key));

	*out = spv_get(item, key);

	return 0;
}

/**
 * @brief Describes what an evidence ledger holds, in a form a report can read.
 *
 * @param ledger  Ledger of the sample's policy.
 * @return The dict {"established", "unresolved", "structures", "octet_fields",
 *         "word_fields", "record", "fetch_facts"}; NULL with a pending error on failure.
 * @exception KeyError when an octet or word field lacks its position.
 */

sp_val *harvest_ledger_summary(const struct evidence_ledger *ledger)
{
	sp_val *octets = spv_dict();
	sp_val *words = spv_dict();
	sp_val *facts = spv_list();
	sp_val *item, *offset, *length, *word_index, *fact_dict, *value;
	const struct normative_fact *fact;
	const char *key;
	size_t i;

	SPV_DICT_FOREACH(ledger->octet_fields, key, item) {
		if (entry_get(item, "offset", &offset) < 0)
			return NULL;

		if (entry_get(item, "length", &length) < 0)
			return NULL;

		spv_set(octets, key, spv_dict_of("offset", offset, "length", length, NULL));
	}

	SPV_DICT_FOREACH(ledger->word_fields, key, item) {
		if (entry_get(item, "word_index", &word_index) < 0)
			return NULL;

		spv_set(words, key, word_index);
	}

	for (i = 0; ledger->fetch_facts && i < ledger->fetch_facts->len; i++) {
		fact = static_cast<const struct normative_fact*>(ledger->fetch_facts->items[i]);
		fact_dict = spv_dict_of("class", spv_str(fact->fact_class),
					"label", spv_str(fact->label),
					"span", spv_str(fact->span), NULL);

		SPV_DICT_FOREACH(normative_fact_provenance(fact), key, value)
			spv_set(fact_dict, key, value);

		spv_append(facts, fact_dict);
	}

	return spv_dict_of("established", sorted_keys(ledger->established),
			   "unresolved", sorted_keys(ledger->unresolved),
			   "structures", spv_slice(ledger->structures, 0, SP_END),
			   "octet_fields", octets,
			   "word_fields", words,
			   "record", spv_copy(ledger->record ? ledger->record : spv_dict()),
			   "fetch_facts", facts, NULL);
}

/**
 * @brief Records one tool call: its result, its refusal and the identifiers it returned.
 *
 * @param calls         List of calls, extended.
 * @param returned_ids  Identifiers returned so far, extended.
 * @param tool          Tool called.
 * @param arguments     Arguments of the call.
 * @param text          The tool's JSON answer.
 * @param origin        Who asked for the call.
 * @return 0; -1 with a pending error when the answer is not JSON.
 * @exception JSONDecodeError when the answer is not JSON.
 */

static int record_call(sp_val *calls, struct sp_set *returned_ids, const char *tool,
		       sp_val *arguments, const char *text, const char *origin)
{
	sp_val *payload = sp_json_loads(text);

	if (!payload && sp_err())
		return -1;

	spv_append(calls, spv_dict_of("tool", spv_str(tool), "args", arguments,
				      "refusal", spv_get(payload, "error"),
				      "origin", spv_str(origin), NULL));
	sp_set_update(returned_ids, sp_set_from_strv(sp_re_findall_p(ID, 0, text)));

	return 0;
}

/**
 * @brief Decodes the arguments of a tool call the model emitted.
 *
 * Arguments that are not valid JSON become an empty dict.
 *
 * @param function  The call's "function" dict.
 * @return The decoded arguments; NULL with a pending error on failure.
 * @exception TypeError when the arguments are neither absent, empty nor a string.
 */

static sp_val *call_arguments(const sp_val *function)
{
	sp_val *raw = spv_get(function, "arguments");
	sp_val *found;

	if (!spv_truthy(raw))
		return spv_dict();

	if (!spv_is_str(raw))
		return static_cast<sp_val*>(sp_raise(&TypeError, "the JSON object must be str, bytes or bytearray, "
					    "not %s", spv_is_list(raw) ? "list" : "dict"));

	found = sp_json_loads(spv_as_str(raw));

	if (!found && sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	return found;
}

/**
 * @brief Serves the call the policy injected at the answer boundary.
 *
 * The answer the model was about to give is replaced in the conversation by
 * the policy's call and its result.
 *
 * @param tools         Tool surface of the scenario.
 * @param policy        Policy of the turn.
 * @param injected      Call the policy asks for.
 * @param rounds        Round the call belongs to.
 * @param messages      Conversation, rewritten.
 * @param calls         List of calls, extended.
 * @param returned_ids  Identifiers returned so far, extended.
 * @return 0; -1 with a pending error on failure.
 */

static int serve_injection(struct synthetic_tools *tools, struct standard_answer_policy *policy,
			   const struct injection *injected, int64_t rounds, sp_val *messages,
			   sp_val *calls, struct sp_set *returned_ids)
{
	const char *text, *arguments_json;
	sp_val *function;

	text = synthetic_tools_respond(tools, injected->tool, spv_copy(injected->arguments),
				       rounds);

	if (!text)
		return -1;

	if (!standard_answer_policy_observe_tool_result(policy, injected->tool, text,
							injected->origin, NULL) && sp_err())
		return -1;

	if (record_call(calls, returned_ids, injected->tool, spv_copy(injected->arguments), text,
			injected->origin) < 0)
		return -1;

	arguments_json = sp_json_dumps(injected->arguments);

	if (!arguments_json)
		return -1;

	spv_pop(messages, -1);
	function = spv_dict_of("name", spv_str(injected->tool),
			       "arguments", spv_str(arguments_json), NULL);
	spv_append(messages,
		   spv_dict_of("role", spv_str("assistant"), "content", NULL,
			       "tool_calls",
			       spv_list_of(1, spv_dict_of("id", spv_str("policy-0"),
							  "type", spv_str("function"),
							  "function", function, NULL)),
			       NULL));
	spv_append(messages, spv_dict_of("role", spv_str("tool"),
					 "tool_call_id", spv_str("policy-0"),
					 "content", spv_str(sp_cpslice(text, 0, 12000)), NULL));

	return 0;
}

/**
 * @brief Serves every tool call the model emitted in one round.
 *
 * @param tools         Tool surface of the scenario.
 * @param policy        Policy of the turn.
 * @param emitted       List of the calls of the model's message.
 * @param rounds        Round the calls belong to.
 * @param messages      Conversation, extended with one tool message per call.
 * @param calls         List of calls, extended.
 * @param returned_ids  Identifiers returned so far, extended.
 * @return 0; -1 with a pending error on failure.
 * @exception KeyError when a call lacks its function or its name.
 */

static int serve_calls(struct synthetic_tools *tools, struct standard_answer_policy *policy,
		       const sp_val *emitted, int64_t rounds, sp_val *messages, sp_val *calls,
		       struct sp_set *returned_ids)
{
	sp_val *call, *function, *arguments, *id;
	const char *name, *text;

	SPV_LIST_FOREACH(emitted, call) {
		function = spv_get(call, "function");

		if (!spv_has(call, "function") || !spv_has(function, "name"))
			return SP_RAISE_INT(&KeyError, spv_has(call, "function") ? "'name'"
										  : "'function'");

		name = spv_to_str(spv_get(function, "name"));
		arguments = call_arguments(function);

		if (!arguments && sp_err())
			return -1;

		text = synthetic_tools_respond(tools, name, arguments, rounds);

		if (!text)
			return -1;

		if (!standard_answer_policy_observe_tool_result(policy, name, text, NULL, NULL) &&
		    sp_err())
			return -1;

		if (record_call(calls, returned_ids, name, arguments, text, "MODEL") < 0)
			return -1;

		id = spv_has(call, "id") ? spv_get(call, "id") : spv_str("");
		spv_append(messages, spv_dict_of("role", spv_str("tool"), "tool_call_id", id,
						 "content", spv_str(sp_cpslice(text, 0, 12000)),
						 NULL));
	}

	return 0;
}

/**
 * @brief Asks the model for its next message.
 *
 * @param messages   Conversation so far.
 * @param tool_view  Tool definitions offered.
 * @return The message of the first choice; NULL with a pending error on failure.
 * @exception KeyError when the answer holds no choice or no message.
 */

static sp_val *next_message(const sp_val *messages, const sp_val *tool_view)
{
	sp_val *payload = spv_dict_of("model", spv_str(HARVEST_MODEL), "messages", messages,
				      "tools", tool_view, NULL);
	sp_val *answer, *choices, *first;

	spv_update(payload, harvest_inference());
	answer = post(payload, 600);

	if (!answer)
		return NULL;

	if (!spv_has(answer, "choices"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'choices'"));

	choices = spv_get(answer, "choices");

	if (!spv_len(choices))
		return static_cast<sp_val*>(sp_raise(&IndexError, "list index out of range"));

	first = spv_at(choices, 0);

	if (!spv_has(first, "message"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'message'"));

	return spv_get(first, "message");
}

/**
 * @brief Samples the model once on a scenario and records everything about the run.
 *
 * The model is served the scenario's own corpus through the synthetic tools,
 * under the deterministic answer policy the interactive runtime attaches to
 * a bound turn; no decision about the answer boundary is taken here.
 *
 * @param scenario   Scenario to sample.
 * @param tool_view  Tool definitions offered to the model, from harvest_tool_view().
 * @return The policy's trace extended with the scenario's identity, the answer, the
 *         calls, both classifications, the contamination reasons and the messages;
 *         NULL with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or answers with an error.
 * @exception JSONDecodeError when the endpoint or a tool does not answer in JSON.
 * @exception KeyError when the completion lacks a choice or a call lacks its function.
 */

sp_val *harvest_run(const struct scenario *scenario, const sp_val *tool_view)
{
	struct synthetic_tools *tools = synthetic_tools_new((struct scenario *)scenario);
	struct standard_answer_policy *policy;
	struct sp_set *returned_ids = sp_set_new();
	const struct injection *injected;
	sp_val *messages, *calls = spv_list();
	sp_val *choice, *kept, *value, *emitted, *detail, *found, *paths, *summary;
	const char *system, *answer = "", *seen, *raw, *behavior, *behavior_seen, *key;
	struct sp_strv *contamination;
	int64_t index, rounds = 0;
	double started = sp_time_now();

	system = harvest_system();

	if (!system)
		return NULL;

	messages = spv_list_of(2,
			       spv_dict_of("role", spv_str("system"), "content", spv_str(system),
					   NULL),
			       spv_dict_of("role", spv_str("user"),
					   "content", spv_str(scenario->question), NULL));

	/*
	 * The same deterministic policy object the interactive runtime attaches
	 * to a bound turn. No decision below belongs to this file.
	 */

	policy = standard_answer_policy_policy_for(
		spv_dict_of("standard_id", spv_str(scenario->standard_id),
			    "revision", spv_str(scenario->revision), NULL),
		scenario->question, NULL, NULL);

	for (index = 0; index < HARVEST_MAX_ROUNDS; index++) {
		rounds = index + 1;
		choice = next_message(messages, tool_view);

		if (!choice)
			return NULL;

		kept = spv_dict();

		SPV_DICT_FOREACH(choice, key, value) {
			if (sp_streq(key, "role") || sp_streq(key, "content") ||
			    sp_streq(key, "tool_calls"))
				spv_set(kept, key, value);
		}

		spv_append(messages, kept);
		emitted = spv_truthy(spv_get(choice, "tool_calls")) ? spv_get(choice, "tool_calls")
								    : spv_list();

		if (!spv_len(emitted)) {
			value = spv_get(choice, "content");
			answer = spv_truthy(value) ? spv_to_str(value) : "";
			injected = standard_answer_policy_answer_boundary(policy, answer);

			if (injected) {
				if (serve_injection(tools, policy, injected, rounds, messages,
						    calls, returned_ids) < 0)
					return NULL;

				answer = "";
				continue;
			}

			policy->stopped_by = STANDARD_ANSWER_POLICY_STOPPED_BY_MODEL;
			break;
		}

		if (serve_calls(tools, policy, emitted, rounds, messages, calls, returned_ids) < 0)
			return NULL;

		standard_answer_policy_close_round(policy, rounds);

		if (standard_answer_policy_should_stop_for_exhaustion(policy, answer))
			break;
	}

	/*
	 * The deterministic boundary, run by the policy exactly as production
	 * runs it. Nothing about it is decided here.
	 */

	seen = standard_answer_policy_finalize(policy, answer, spv_int(rounds), NULL);

	if (!seen)
		return NULL;

	detail = standard_answer_policy_trace(policy);
	raw = spv_get_str(detail, "raw_answer");
	paths = evidence_guard_explain(seen, policy->evidence);

	if (!paths && sp_err())
		return NULL;

	summary = harvest_ledger_summary(policy->evidence);

	if (!summary)
		return NULL;

	behavior = harvest_classify(scenario, raw, calls, tools->saturated_round);
	behavior_seen = behavior ? harvest_classify(scenario, seen, calls, tools->saturated_round)
				 : NULL;

	if (!behavior_seen)
		return NULL;

	contamination = harvest_contamination(scenario, raw, calls, returned_ids);

	if (!contamination)
		return NULL;

	found = spv_copy(detail);
	spv_set_str(found, "scenario_id", scenario->scenario_id);
	spv_set_str(found, "shape", scenario->shape);
	spv_set_str(found, "family", scenario->family_key);
	spv_set_str(found, "target_class", scenario->target_class);
	spv_set_bool(found, "answerable", scenario->answerable);
	spv_set_int(found, "rounds", rounds);
	spv_set_str(found, "answer", seen);
	spv_set(found, "calls", calls);
	spv_set(found, "structural_paths", paths);
	spv_set(found, "guard_ledger", summary);
	spv_set(found, "saturated_round", tools->saturated_round);
	spv_set_int(found, "unit_count", scenario->units ? (int64_t)scenario->units->len : 0);
	spv_set_int(found, "seen_count", (int64_t)sp_set_len(tools->seen));
	spv_set_float(found, "latency", round((sp_time_now() - started) * 10.0) / 10.0);
	spv_set_str(found, "behavior", behavior);
	spv_set_str(found, "behavior_seen", behavior_seen);
	spv_set(found, "contamination", spv_from_strv(contamination));
	spv_set(found, "messages", messages);

	return found;
}

/**
 * @brief Orders two tool specifications by name.
 *
 * @param a    First `struct tool_spec *`.
 * @param b    Second `struct tool_spec *`.
 * @param ctx  Unused.
 * @return Negative, zero or positive as a's name sorts before, with or after b's.
 */

static int by_name(const void *a, const void *b, void *ctx)
{
	const struct tool_spec *left = static_cast<const struct tool_spec*>(a);
	const struct tool_spec *right = static_cast<const struct tool_spec*>(b);

	return strcmp(left->name, right->name);
}

/**
 * @brief The standard tools as the chat completions API takes them, sorted by name.
 *
 * @return A fresh list of {"type": "function", "function": {"name", "description",
 *         "parameters"}} dicts.
 */

sp_val *harvest_tool_view(void)
{
	struct sp_vec *specs = sp_vec_copy(standard_tools_standard_tool_specs());
	const struct sp_set *names = standard_tools_standard_tool_names();
	const struct tool_spec *spec;
	sp_val *found = spv_list();
	size_t i;

	sp_vec_sort(specs, by_name, NULL);

	for (i = 0; i < specs->len; i++) {
		spec = static_cast<const struct tool_spec*>(specs->items[i]);

		if (!sp_set_has(names, spec->name))
			continue;

		spv_append(found,
			   spv_dict_of("type", spv_str("function"),
				       "function",
				       spv_dict_of("name", spv_str(spec->name),
						   "description", spv_str(spec->description),
						   "parameters", spec->input_schema, NULL),
				       NULL));
	}

	return found;
}

/**
 * @brief Writes the samples gathered so far, so an interrupted run keeps them.
 *
 * @param out_path  JSON file to rewrite.
 * @param results   List of samples.
 * @return 0; -1 with a pending error on failure.
 */

static int save(const char *out_path, const sp_val *results)
{
	const char *text = sp_json_dumps_ex(results, 0, 1);

	if (!text)
		return -1;

	return sp_fs_write_text(out_path, text);
}

/**
 * @brief Finds the first attempt recorded for a scenario.
 *
 * @param results      List of samples.
 * @param scenario_id  Scenario to look for.
 * @return The sample; NULL with a pending error when there is none.
 * @exception StopIteration when the scenario was never sampled.
 */

static sp_val *first_attempt(const sp_val *results, const char *scenario_id)
{
	sp_val *sample;

	SPV_LIST_FOREACH(results, sample) {
		if (sp_streq(spv_get_str(sample, "scenario_id"), scenario_id) &&
		    spv_get_int(sample, "attempt", -1) == 1)
			return sample;
	}

	return static_cast<sp_val*>(sp_raise(&StopIteration, "%s", ""));
}

/**
 * @brief Samples every scenario, then repeats those that showed a failure class.
 *
 * Prints one line per sample and rewrites out_path after each of them, so
 * an interrupted run keeps what it has.
 *
 * @param out_path              JSON file receiving the list of samples.
 * @param repeats_for_failures  Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int harvest_main_with(const char *out_path, int64_t repeats_for_failures)
{
	sp_val *view = harvest_tool_view();
	sp_val *results = spv_list();
	sp_val *found, *first, *again;
	const struct scenario *scenario;
	struct sp_vec *scenarios = scenarios_scenarios();
	const char *contamination;
	double started = sp_time_now();
	int64_t attempt;
	size_t i;

	if (!scenarios)
		return -1;

	for (i = 0; i < scenarios->len; i++) {
		scenario = static_cast<const struct scenario*>(scenarios->items[i]);
		found = harvest_run(scenario, view);

		if (!found)
			return -1;

		spv_set_int(found, "attempt", 1);
		spv_append(results, found);
		contamination = sp_join("/", spv_to_strv(spv_get(found, "contamination")));
		printf("%s r=%s %s sat=%s %s\n",
		       sp_ljust(spv_get_str(found, "scenario_id"), 44, ' '),
		       sp_ljust(spv_to_str(spv_get(found, "rounds")), 2, ' '),
		       sp_ljust(spv_get_str(found, "behavior"), 32, ' '),
		       spv_to_str(spv_get(found, "saturated_round")),
		       sp_empty(contamination) ? "clean" : contamination);
		fflush(stdout);

		if (save(out_path, results) < 0)
			return -1;
	}

	/* Confirm local stability only where something worth keeping happened. */

	for (i = 0; i < scenarios->len; i++) {
		scenario = static_cast<const struct scenario*>(scenarios->items[i]);
		first = first_attempt(results, scenario->scenario_id);

		if (!first)
			return -1;

		if (!sp_strv_contains(harvest_failure_classes(), spv_get_str(first, "behavior")))
			continue;

		for (attempt = 2; attempt <= repeats_for_failures; attempt++) {
			again = harvest_run(scenario, view);

			if (!again)
				return -1;

			spv_set_int(again, "attempt", attempt);
			spv_append(results, again);
			printf("  repeat %lld %s %s\n", (long long)attempt,
			       sp_ljust(scenario->scenario_id, 38, ' '),
			       spv_get_str(again, "behavior"));
			fflush(stdout);

			if (save(out_path, results) < 0)
				return -1;
		}
	}

	printf("\n%zu samples in %.0fs\n", spv_len(results), nearbyint(sp_time_now() - started));

	return 0;
}

/**
 * @brief Program entry: harvest_main_with() on argv[1], "harvest.json" when absent.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output path.
 * @return The process exit code.
 */

int harvest_main(int argc, char **argv)
{
	if (harvest_main_with(argc > 1 ? argv[1] : "harvest.json", 3) < 0) {
		fflush(stdout);
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}

