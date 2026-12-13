/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The coding core's conversation loop, after Hermes Agent's: one user turn,
 * model requests and tool calls until an answer or a bound.
 */

#include <client/agent/loop.h>

#include <client/agent/dispatch.h>
#include <client/agent/hermes/loop_constants.h>
#include <client/agent/hermes/think.h>
#include <client/agent/hermes/tool_guardrails.h>
#include <client/agent/host.h>
#include <client/agent/tools.h>
#include <client/models/model_backend.h>

/**
 * @brief Builds a result for a conversation that has not stopped yet.
 *
 * @param final     The answer so far; NULL reads as "".
 * @param messages  List of the conversation's messages, kept by reference.
 * @return A result with no record, stop "completed", no iteration, no error.
 */

struct core_result *core_result_new(const char *final, sp_val *messages)
{
	struct core_result *self = SP_NEW(struct core_result);

	self->final = final ? final : "";
	self->messages = messages;
	self->records = sp_vec_new();
	self->stop = "completed";
	self->iterations = 0;
	self->error = NULL;

	return self;
}

/**
 * @brief Tool-call arguments as sent: compact, sorted keys, ASCII-escaped.
 *
 * @param raw  Arguments as the model wrote them; NULL or "" reads as "{}".
 * @return The canonical JSON, "{}" when raw is not JSON; NULL with a
 *         pending error other than a decoding one.
 */

static char *canonical_arguments(const char *raw)
{
	sp_val *value = sp_json_loads(raw && *raw ? raw : "{}");

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;
		sp_err_clear();

		return (char*)"{}";
	}

	return sp_json_dumps_ex(value, SP_JSON_COMPACT | SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief The copy of the conversation that is sent: contents stripped,
 *        tool-call arguments canonical.
 *
 * @param messages  List of message dicts.
 * @return The copy; NULL with a pending error.
 */

static sp_val *wire(const sp_val *messages)
{
	sp_val *out = spv_list();
	sp_val *message;

	SPV_LIST_FOREACH(messages, message) {
		sp_val *item = spv_copy(message);
		sp_val *content = spv_get(item, "content");
		sp_val *calls = spv_get(item, "tool_calls");

		if (spv_is_str(content))
			spv_set(item, "content", spv_str(sp_strip(spv_as_str(content))));

		if (spv_truthy(calls)) {
			sp_val *copied = spv_list();
			sp_val *call;

			SPV_LIST_FOREACH(calls, call) {
				sp_val *c = spv_copy(call);
				sp_val *function = spv_copy(spv_get(call, "function"));
				char *args;

				args = canonical_arguments(spv_get_str(function, "arguments"));
				if (!args)
					return NULL;
				spv_set(function, "arguments", spv_str(args));
				spv_set(c, "function", function);
				spv_append(copied, c);
			}
			spv_set(item, "tool_calls", copied);
		}

		spv_append(out, item);
	}

	return out;
}

/**
 * @brief An assistant message, with its tool calls when there are some.
 *
 * @param content  Visible text.
 * @param calls    List of {"id", "name", "arguments"} calls; NULL for none.
 * @return The message dict.
 */

static sp_val *assistant(const char *content, const sp_val *calls)
{
	sp_val *message = spv_dict_of("role", spv_str("assistant"), "content", spv_str(content),
				      NULL);
	sp_val *list, *call;

	if (!spv_truthy(calls))
		return message;

	list = spv_list();
	SPV_LIST_FOREACH(calls, call) {
		const char *arguments = spv_get_str(call, "arguments");

		spv_append(list, spv_dict_of(
			"id", spv_get(call, "id"), "type", spv_str("function"),
			"function", spv_dict_of("name", spv_get(call, "name"),
						"arguments", spv_str(arguments && *arguments
								     ? arguments : "{}"),
						NULL),
			NULL));
	}
	spv_set(message, "tool_calls", list);

	return message;
}

/**
 * @brief A tool message answering one call.
 *
 * @param call     The {"id", "name", "arguments"} call.
 * @param content  What the model reads.
 * @return The message dict.
 */

static sp_val *tool_message(const sp_val *call, const char *content)
{
	return spv_dict_of("role", spv_str("tool"), "name", spv_get(call, "name"),
			   "tool_call_id", spv_get(call, "id"), "content", spv_str(content), NULL);
}

/**
 * @brief Hermes' guardrail observation of one executed call, in its order.
 *
 * @param guard      The turn's guardrail controller.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 * @param call_id    Identifier of the call.
 * @param result     What the tool returned.
 * @param halt       Receives the decision that halts the turn, or NULL.
 * @return The result, with the stub, the guidance and the notice applied.
 */

static const char *guardrails(struct tool_call_guardrail_controller *guard, const char *name,
			      const sp_val *arguments, const char *call_id, const char *result,
			      struct tool_guardrail_decision **halt)
{
	struct tool_guardrail_decision *decision, *streak;
	struct identical_call_observation *observation;
	bool failed;

	failed = tool_guardrails_classify_tool_failure(name, result, NULL);
	decision = tool_call_guardrail_controller_after_call(guard, name, arguments, result,
							     spv_bool(failed));
	observation = tool_call_guardrail_controller_observe_call(guard, name, arguments, result,
								  call_id, failed);
	*halt = NULL;

	if (observation->stub)
		result = observation->stub;

	if (sp_streq(decision->action, "warn") || sp_streq(decision->action, "halt"))
		result = tool_guardrails_append_toolguard_guidance(result, decision);

	if (tool_guardrail_decision_should_halt(decision)) {
		*halt = decision;
	} else {
		streak = tool_call_guardrail_controller_halt_decision(guard);

		if (streak && sp_streq(streak->code, "identical_call_streak_halt")) {
			result = tool_guardrails_append_toolguard_guidance(result, streak);
			*halt = streak;
		}
	}

	if (observation->notice)
		result = sp_cat(result ? result : "", "\n\n", observation->notice, NULL);

	return result;
}

/** @brief The state of one run, shared by its steps. */

struct run {
	const struct loop_run_opts *opts; /**< Arguments of the run. */
	sp_val *messages;                 /**< The conversation. */
	struct core_result *result;       /**< What the run returns. */
	int64_t max_tokens;               /**< Output limit per request. */
};

/**
 * @brief Ends the run.
 *
 * @param run    The run.
 * @param stop   Why it stops.
 * @param final  The answer; NULL reads as "".
 * @param error  The model's error, or NULL.
 * @return The result.
 */

static struct core_result *finish(struct run *run, const char *stop, const char *final,
				  const char *error)
{
	run->result->stop = stop;
	run->result->final = final ? final : "";
	run->result->error = error;

	return run->result;
}

/**
 * @brief Appends a user message.
 *
 * @param messages  The conversation.
 * @param content   Text of the message.
 */

static void user(sp_val *messages, const char *content)
{
	spv_append(messages, spv_dict_of("role", spv_str("user"), "content", spv_str(content),
					 NULL));
}

/**
 * @brief Hermes' last word when a bound is reached: one request, no tools.
 *
 * @param run   The run.
 * @param stop  Why it stops.
 * @return The result; NULL with a pending error.
 */

static struct core_result *summarize(struct run *run, const char *stop)
{
	struct raw_turn *turn;
	sp_val *sent;
	char *final;

	user(run->messages, LOOP_CONSTANTS_MAX_ITERATIONS_SUMMARY_REQUEST);
	sent = wire(run->messages);
	if (!sent)
		return NULL;
	turn = run->opts->model(run->opts->model_ctx, sent, spv_list(), run->max_tokens);
	if (!turn)
		return NULL;

	final = sp_strip(think_strip_think_blocks(turn->text ? turn->text : ""));
	spv_append(run->messages, assistant(final, NULL));

	return finish(run, stop, final, NULL);
}

/**
 * @brief Whether the run is cancelled.
 *
 * @param opts  Arguments of the run.
 * @return true when the callback says so.
 */

static bool is_cancelled(const struct loop_run_opts *opts)
{
	return opts->cancelled && opts->cancelled(opts->cancelled_ctx);
}

/**
 * @brief Runs one batch of valid tool calls and appends their answers.
 *
 * @param run    The run.
 * @param guard  The turn's guardrail controller.
 * @param state  The turn's tool state.
 * @param names  Names of the tools offered.
 * @param calls  List of the calls, duplicates removed.
 * @param halt   Receives the first decision that halts the turn, or NULL.
 * @return 0, or -1 with a pending error.
 */

static int run_calls(struct run *run, struct tool_call_guardrail_controller *guard, sp_val *state,
		     const struct sp_strv *names, const sp_val *calls,
		     struct tool_guardrail_decision **halt)
{
	const struct loop_run_opts *opts = run->opts;
	sp_val *call;

	*halt = NULL;

	SPV_LIST_FOREACH(calls, call) {
		const char *id = spv_get_str(call, "id");
		const char *name = spv_get_str(call, "name");
		const char *raw = spv_get_str(call, "arguments");
		struct tool_guardrail_decision *blocked, *decision;
		struct tool_record *record;
		const char *output, *note;
		sp_val *arguments;

		if (is_cancelled(opts)) {
			spv_append(run->messages, tool_message(call, "[Command interrupted]"));
			continue;
		}

		arguments = sp_json_loads(raw && *raw ? raw : "{}");
		if (sp_err())
			return -1;
		if (!spv_is_dict(arguments))
			arguments = spv_dict();

		blocked = tool_call_guardrail_controller_before_call(guard, name, arguments);
		if (!tool_guardrail_decision_allows_execution(blocked)) {
			output = tool_guardrails_toolguard_synthetic_result(blocked);
			if (!*halt)
				*halt = blocked;
			record = tool_record_new(id, name, arguments, output, false);
			record->refused = true;
			host_after_tool(opts->host, record);
			if (sp_err())
				return -1;
		} else {
			if (opts->on_tool) {
				opts->on_tool(opts->on_tool_ctx, name, arguments);
				if (sp_err())
					return -1;
			}

			output = dispatch_execute(opts->host, state, id, name, arguments, names,
						  &record);
			if (!output)
				return -1;
			output = guardrails(guard, name, arguments, id, output, &decision);
			if (!*halt)
				*halt = decision;
		}

		sp_vec_push(run->result->records, record);

		/*
		 * Advisory is runtime guidance, not a tool observation. The
		 * original record remains unchanged for audit and evidence.
		 */

		note = NULL;
		if (opts->advisory) {
			note = opts->advisory(opts->advisory_ctx, record);
			if (!note && sp_err())
				return -1;
		}
		if (note && *note)
			output = sp_cat(output, "\n\n[Harness advisory] ", note, NULL);
		spv_append(run->messages, tool_message(call, output));
	}

	return 0;
}

/**
 * @brief Runs one user turn to its answer.
 *
 * The tool surface is checked before the first request. Every tool call is
 * recorded, the ones the guardrails block included.
 *
 * @param opts  Arguments of the run; not NULL.
 * @return The result; NULL with a pending error.
 * @exception dispatch_ToolContractError when a tool, or one of its
 *            arguments, would be offered that nothing here executes.
 */

struct core_result *loop_run(const struct loop_run_opts *opts)
{
	int64_t length = 0, truncated_call = 0, dropped = 0, invalid_count = 0, continued = 0;
	bool empty_nudged = false, after_tools = false;
	struct tool_call_guardrail_controller *guard;
	struct sp_strv *names = sp_strv_new();
	struct run run;
	int64_t compress_at;
	sp_val *state, *item;

	if (dispatch_check_contract(opts->tool_definitions) < 0)
		return NULL;

	run.opts = opts;
	run.max_tokens = opts->max_tokens ? opts->max_tokens : LOOP_MAX_TOKENS;
	run.messages = spv_list();
	spv_append(run.messages, spv_dict_of("role", spv_str("system"), "content",
					     spv_str(opts->system), NULL));
	SPV_LIST_FOREACH(opts->history, item)
		spv_append(run.messages, item);
	user(run.messages, opts->request);

	SPV_LIST_FOREACH(opts->tool_definitions, item) {
		sp_val *function = spv_get(item, "function");

		if (!spv_has(item, "function") || !spv_has(function, "name")) {
			sp_raise(&KeyError, "%s",
				 spv_has(item, "function") ? "'name'" : "'function'");

			return NULL;
		}
		sp_strv_push(names, spv_to_str(spv_get(function, "name")));
	}

	guard = tool_call_guardrail_controller_new(
		tool_call_guardrail_config_from_mapping(spv_dict(), "cli"));
	tool_call_guardrail_controller_reset_for_turn(guard);
	state = tools_new_state();
	run.result = core_result_new("", run.messages);
	compress_at = opts->context_window
			      ? (int64_t)((double)(opts->context_window - run.max_tokens) * 0.5)
			      : 0;

	for (;;) {
		struct tool_guardrail_decision *halt;
		struct raw_turn *turn;
		sp_val *sent, *calls, *call;
		const char *content;

		if (is_cancelled(opts))
			return finish(&run, "cancelled", NULL, NULL);
		if (sp_err())
			return NULL;

		if (run.result->iterations >= opts->max_iterations)
			return summarize(&run, "iterations");

		if ((int64_t)run.result->records->len >= opts->max_tool_calls)
			return summarize(&run, "tool_budget");

		run.result->iterations++;

		if (opts->on_model) {
			opts->on_model(opts->on_model_ctx, run.result->iterations);
			if (sp_err())
				return NULL;
		}

		sent = wire(run.messages);
		if (!sent)
			return NULL;
		turn = opts->model(opts->model_ctx, sent, opts->tool_definitions, run.max_tokens);
		if (!turn)
			return NULL;

		if (turn->error)
			return finish(&run, "model_error", NULL, turn->error);

		if (compress_at && spv_truthy(turn->usage) &&
		    spv_get_int(turn->usage, "prompt_tokens", 0) >= compress_at)
			return summarize(&run, "context");

		content = sp_strip(think_strip_think_blocks(turn->text ? turn->text : ""));
		calls = spv_copy(turn->calls);
		if (!calls)
			calls = spv_list();

		if (sp_streq(turn->finish_reason, "length")) {
			if (spv_len(calls)) {
				truncated_call++;

				if (truncated_call > LOOP_TRUNCATED_CALL_RETRIES)
					return finish(&run, "truncated",
						      LOOP_CONSTANTS_TRUNCATED_RESPONSE, NULL);

				continue;
			}

			if (length < LOOP_LENGTH_CONTINUATIONS) {
				length++;
				spv_append(run.messages, assistant(content, NULL));
				user(run.messages, LOOP_CONSTANTS_LENGTH_CONTINUATION_OUTPUT_LIMIT);
				continue;
			}
		}

		if (!spv_len(calls) && sp_streq(turn->finish_reason, "tool_calls")) {
			if (dropped < LOOP_DROPPED_CALL_NUDGES) {
				dropped++;
				spv_append(run.messages, assistant(content, NULL));
				user(run.messages, LOOP_CONSTANTS_DROPPED_TOOLCALL_NUDGE_CONTENT);
				continue;
			}
		}

		if (spv_len(calls)) {
			struct sp_set *seen = sp_set_new();
			sp_val *invalid = spv_dict();
			sp_val *unique = spv_list();

			SPV_LIST_FOREACH(calls, call) {
				const char *raw = spv_get_str(call, "arguments");

				if (raw && *sp_strip(raw)) {
					sp_json_loads(raw);
					if (sp_err()) {
						if (!sp_err_is(&ValueError))
							return NULL;
						spv_set_str(invalid, spv_get_str(call, "id"),
							    sp_err_msg());
						sp_err_clear();
					}
				}
			}

			if (spv_len(invalid)) {
				invalid_count++;

				if (invalid_count <= LOOP_INVALID_JSON_RETRIES)
					continue;

				invalid_count = 0;
				spv_append(run.messages, assistant(content, calls));

				SPV_LIST_FOREACH(calls, call) {
					const char *id = spv_get_str(call, "id");
					const char *body;

					if (spv_has(invalid, id))
						body = sp_fmt(LOOP_CONSTANTS_INVALID_JSON_RESULT,
							      spv_get_str(invalid, id));
					else
						body = LOOP_CONSTANTS_INVALID_JSON_SIBLING_RESULT;
					spv_append(run.messages, tool_message(call, body));
				}

				after_tools = true;
				continue;
			}

			invalid_count = 0;

			/* An exact repeat inside one batch runs once. */

			SPV_LIST_FOREACH(calls, call) {
				char *args = canonical_arguments(spv_get_str(call, "arguments"));
				char *key;

				if (!args)
					return NULL;
				key = sp_cat(sp_repr(spv_get_str(call, "name")), ",", args, NULL);
				if (sp_set_add(seen, key))
					spv_append(unique, call);
			}

			calls = unique;
			spv_append(run.messages, assistant(content, calls));

			if (run_calls(&run, guard, state, names, calls, &halt) < 0)
				return NULL;

			after_tools = true;

			if (halt) {
				const char *tool = halt->tool_name && *halt->tool_name
							   ? halt->tool_name : "a tool";

				return finish(&run, "halted",
					      sp_fmt("I stopped retrying %s because it hit the "
						     "tool-call guardrail (%s) after %lld "
						     "repeated non-progressing attempts. The "
						     "last tool result explains the blocker; "
						     "the next step is to change strategy "
						     "instead of repeating the same call.",
						     tool, halt->code, (long long)halt->count),
					      NULL);
			}

			continue;
		}

		if (!*content && after_tools && !empty_nudged) {
			empty_nudged = true;
			spv_append(run.messages, assistant("(empty)", NULL));
			user(run.messages, LOOP_CONSTANTS_EMPTY_TOOL_RESPONSE_NUDGE);
			continue;
		}

		if (continued < LOOP_CONTINUE_NUDGES && names->len &&
		    loop_constants_trailing_continue_intent(content)) {
			continued++;
			spv_append(run.messages, assistant(content, NULL));
			user(run.messages, LOOP_CONSTANTS_CODEX_ACK_CONTINUATION_NUDGE);
			continue;
		}

		spv_append(run.messages, assistant(content, NULL));

		return finish(&run, "completed", content, NULL);
	}
}
