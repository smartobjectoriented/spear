/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One model call of an agent turn: its context, its compaction, its retries.
 */

#include <client/agent/integration/agent_model_turn.h>

#include <common/sp_fs.h>

#include <client/context/context_engine.h>
#include <client/evidence/agent_recording.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <client/runtime/failure_policy.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>
#include <client/training/training_data.h>

/** Tag of the pointer value a conversation item keeps as its reference. */

#define MESSAGE_REFERENCE_TAG "agent_model_turn_message_reference"

/**
 * @brief What a conversation item refers back to: its message, the content
 *        it was given and whether that message holds text alone.
 */

struct message_reference {
	struct conversation_message *message;
	const char *content;
	bool text_only;
};

/**
 * @brief Tells whether a layer belongs to the system prompt.
 *
 * @param layer  Layer to test.
 * @return true for the rules, memory, working state, summary and retrieved layers.
 */

static bool system_context_layer(enum context_layer layer)
{
	switch (layer) {
	case CONTEXT_LAYER_SYSTEM_RULES:
	case CONTEXT_LAYER_PROJECT_RULES:
	case CONTEXT_LAYER_DURABLE_MEMORY:
	case CONTEXT_LAYER_TASK_WORKING_STATE:
	case CONTEXT_LAYER_CONVERSATION_SUMMARY:
	case CONTEXT_LAYER_RETRIEVED_CONTEXT:
		return true;
	default:
		return false;
	}
}

/**
 * @brief The tools offered this round, when the round is only allowed one thing.
 *
 * Telling a model "fix it now, do not read anything else first" is a
 * request, and requests are ineffective. What the harness controls is what
 * it offers: for the one round after a failed build, the only tools on the
 * table are the ones that change a file. Reading is not forbidden by
 * instruction -- it is simply not available for that round, and it comes
 * back immediately afterwards.
 *
 * @param tools  Every tool of the task, struct tool_definition *.
 * @param names  The only tools allowed; NULL or empty allows them all.
 * @return The tools kept, or all of them when none matches.
 */

static const struct sp_vec *narrowed(const struct sp_vec *tools, const struct sp_strv *names)
{
	struct sp_vec *kept;
	size_t i;

	if (!names || names->len == 0)
		return tools;

	kept = sp_vec_new();

	for (i = 0; tools && i < tools->len; i++) {
		struct tool_definition *tool = SP_VEC_AT(struct tool_definition, tools, i);

		if (sp_strv_contains(names, tool->name))
			sp_vec_push(kept, tool);
	}

	return kept->len ? kept : tools;
}

/**
 * @brief Rounds between two compactions.
 *
 * Read once from SPEAR_COMPACTION_COOLDOWN, 4 when unset.
 *
 * @return The number of rounds.
 * @exception ValueError when the variable is not an integer; test with sp_err().
 */

int64_t agent_model_turn_compaction_cooldown_rounds(void)
{
	static int64_t value;
	static bool loaded;
	int64_t parsed;

	if (loaded)
		return value;

	parsed = sp_to_int(sp_env_get("SPEAR_COMPACTION_COOLDOWN", "4"));

	if (sp_err())
		return 0;

	value = parsed;
	loaded = true;

	return value;
}

/**
 * @brief The context pressure that overrides the cooldown.
 *
 * Read once from SPEAR_COMPACTION_URGENT, 0.92 when unset.
 *
 * @return The fraction of the window in use past which compaction cannot wait.
 * @exception ValueError when the variable is not a number; test with sp_err().
 */

double agent_model_turn_compaction_urgent(void)
{
	static double value;
	static bool loaded;
	double parsed;

	if (loaded)
		return value;

	parsed = sp_to_float(sp_env_get("SPEAR_COMPACTION_URGENT", "0.92"));

	if (sp_err())
		return 0;

	value = parsed;
	loaded = true;

	return value;
}

/**
 * @brief The text a message contributes to the context, and whether it is text alone.
 *
 * @param message    Message to read.
 * @param text_only  Receives false when the message holds a tool call or result.
 * @return The blocks' texts, one per line; NULL with a pending error when
 *         arguments cannot be written as JSON.
 */

static char *message_context_content(const struct conversation_message *message,
				     bool *text_only)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	*text_only = true;

	for (i = 0; i < message->content->len; i++) {
		struct content_block *block = SP_VEC_AT(struct content_block, message->content, i);

		if (block->kind == CONTENT_BLOCK_TEXT) {
			sp_strv_push(parts, ((struct text_block *)block)->text);
		} else if (block->kind == CONTENT_BLOCK_TOOL_RESULT) {
			*text_only = false;
			sp_strv_push(parts, ((struct tool_result_block *)block)->content);
		} else if (block->kind == CONTENT_BLOCK_TOOL_USE) {
			struct tool_use_block *use = (struct tool_use_block *)block;
			sp_val *arguments = use->arguments ? use->arguments : spv_dict();
			char *json;

			*text_only = false;
			json = sp_json_dumps_ex(arguments, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

			if (!json)
				return NULL;

			sp_strv_push(parts, sp_fmt("%s %s", use->name, json));
		}
	}

	return sp_join("\n", parts);
}

/**
 * @brief The conversation as context items the engine can select from.
 *
 * Each item refers back to its message, so the selection can be rendered as
 * messages again.
 *
 * @param conversation  Messages, struct conversation_message *.
 * @return The items, struct context_item *; NULL with a pending error.
 */

static struct sp_vec *conversation_context_items(const struct sp_vec *conversation)
{
	struct sp_vec *items = sp_vec_new();
	struct sp_map *call_groups = sp_map_new();	/* call id -> group (const char *) */
	const char *plain_group = NULL;
	int64_t count = conversation ? (int64_t)conversation->len : 0;
	int64_t index;

	for (index = 0; index < count; index++) {
		struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, index);
		struct sp_strv *call_ids = sp_strv_new();
		struct sp_vec *results = sp_vec_new();
		struct message_reference *reference;
		struct context_item *item;
		const char *group;
		int64_t distance;
		bool text_only, is_tool;
		char *content;
		size_t i;

		content = message_context_content(message, &text_only);

		if (!content)
			return NULL;

		for (i = 0; i < message->content->len; i++) {
			struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, i);

			if (block->kind == CONTENT_BLOCK_TOOL_USE)
				sp_strv_push(call_ids, ((struct tool_use_block *)block)->id);
			else if (block->kind == CONTENT_BLOCK_TOOL_RESULT)
				sp_vec_push(results, block);
		}

		/*
		 * The eviction group is what keeps a call and its results together:
		 * drop one without the other and the conversation stops being
		 * well-formed.
		 */

		if (call_ids->len) {
			group = sp_cat("tool-exchange:", sp_join(",", call_ids), NULL);

			for (i = 0; i < call_ids->len; i++)
				sp_map_set(call_groups, call_ids->items[i], (void *)group);
		} else if (results->len) {
			struct sp_set *groups = sp_set_new();

			for (i = 0; i < results->len; i++) {
				struct tool_result_block *block =
					SP_VEC_AT(struct tool_result_block, results, i);
				const char *known = static_cast<const char*>(sp_map_get(call_groups, block->tool_call_id));

				sp_set_add(groups, known ? known
							 : sp_fmt("tool-result:%s", block->tool_call_id));
			}

			group = sp_join("+", sp_set_sorted(groups));
		} else {
			/*
			 * A plain exchange is grouped from its user message through
			 * to the assistant reply that closes it.
			 */

			if (sp_streq(message->role, "user"))
				plain_group = sp_fmt("conversation-exchange:%lld", (long long)index);

			group = plain_group ? plain_group
					    : sp_fmt("conversation-message:%lld", (long long)index);

			if (sp_streq(message->role, "assistant"))
				plain_group = NULL;
		}

		distance = count - index;
		is_tool = call_ids->len || results->len;

		reference = SP_NEW(struct message_reference);
		reference->message = message;
		reference->content = content;
		reference->text_only = text_only;

		item = context_item_new();
		item->item_id = sp_fmt("conversation:%lld", (long long)index);
		item->layer = is_tool ? CONTEXT_LAYER_TOOL_EVIDENCE
				      : CONTEXT_LAYER_RECENT_CONVERSATION;
		item->source = is_tool ? "tool_protocol" : "conversation_history";
		item->content = content;
		item->priority = index == count - 1 ? 100 : (35 + index < 85 ? 35 + index : 85);
		item->freshness = distance <= 3 ? FRESHNESS_CURRENT
				  : index >= count / 2 ? FRESHNESS_RECENT : FRESHNESS_STALE;
		item->protected_ = distance <= 3;
		item->token_overhead = 4;
		item->inclusion_reason = is_tool ? "preserve tool exchange"
						 : "recent conversational continuity";
		item->reference = spv_ptr(reference, MESSAGE_REFERENCE_TAG);
		item->eviction_group = group;
		item->truncatable = text_only;
		sp_vec_push(items, item);
	}

	return items;
}

/**
 * @brief The tool calls whose results these messages carry.
 *
 * A result with no content does not count.
 *
 * @param messages  Messages to read, struct conversation_message *; NULL for none.
 * @return The identifiers of those calls.
 */

struct sp_set *agent_model_turn_tool_result_ids(const struct sp_vec *messages)
{
	struct sp_set *ids = sp_set_new();
	size_t i, j;

	for (i = 0; messages && i < messages->len; i++) {
		struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, messages, i);

		for (j = 0; message && message->content && j < message->content->len; j++) {
			struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);
			struct tool_result_block *result = (struct tool_result_block *)block;

			if (block->kind == CONTENT_BLOCK_TOOL_RESULT && !sp_empty(result->content))
				sp_set_add(ids, result->tool_call_id);
		}
	}

	return ids;
}

/**
 * @brief Tells whether every block of a message is text.
 *
 * @param message  Message to test.
 * @return true for a message of text blocks only, an empty one included.
 */

static bool all_text(const struct conversation_message *message)
{
	size_t i;

	for (i = 0; i < message->content->len; i++) {
		if (SP_VEC_AT(struct content_block, message->content, i)->kind != CONTENT_BLOCK_TEXT)
			return false;
	}

	return true;
}

/**
 * @brief The concatenated text of a message made of text blocks.
 *
 * @param message  Message to read.
 * @return The texts, joined without separator.
 */

static char *joined_text(const struct conversation_message *message)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; i < message->content->len; i++)
		sp_buf_add(buf, SP_VEC_AT(struct text_block, message->content, i)->text);

	return sp_buf_str(buf);
}

/**
 * @brief Renders the engine's selection as a system prompt and messages.
 *
 * @param snapshot      The engine's selection.
 * @param system        Receives the system prompt.
 * @param conversation  Receives the messages, struct conversation_message *.
 * @return 0, or -1 with a pending error.
 */

static int render_context_snapshot(const struct context_snapshot *snapshot, const char **system,
				   struct sp_vec **conversation)
{
	struct sp_buf *text = sp_buf_new();
	struct sp_vec *messages = sp_vec_new();
	size_t i;

	for (i = 0; i < snapshot->selected_items->len; i++) {
		struct context_item *item =
			SP_VEC_AT(struct context_item, snapshot->selected_items, i);

		if (system_context_layer(item->layer) && !item->reference)
			sp_buf_add(text, item->content);
	}

	for (i = 0; i < snapshot->selected_items->len; i++) {
		struct context_item *item =
			SP_VEC_AT(struct context_item, snapshot->selected_items, i);
		struct message_reference *reference;
		struct conversation_message *message, *last;

		if (!item->reference)
			continue;

		reference = static_cast<struct message_reference*>(spv_as_ptr(item->reference));
		message = reference->message;

		if (reference->text_only && !sp_streq(item->content, reference->content)) {
			message = conversation_message_of(message->role, message->authored_by,
							  text_block_new(item->content), NULL);

			if (!message)
				return -1;
		}

		/*
		 * Merged only within one author. Folding a harness nudge into the
		 * operator's question would put the nudge's words back into what
		 * the routing reads as the request, which is the whole thing
		 * authored_by exists to prevent.
		 */

		last = static_cast<struct conversation_message*>(messages->len ? messages->items[messages->len - 1] : NULL);

		if (last && sp_streq(last->role, message->role) &&
		    sp_streq(last->authored_by, message->authored_by) && all_text(last) &&
		    all_text(message)) {
			char *merged = sp_fmt("%s\n\n%s", joined_text(last), joined_text(message));

			last = conversation_message_of(message->role, message->authored_by,
						       text_block_new(merged), NULL);

			if (!last)
				return -1;

			messages->items[messages->len - 1] = last;
		} else {
			sp_vec_push(messages, message);
		}
	}

	*system = sp_buf_str(text);
	*conversation = messages;

	return 0;
}

/**
 * @brief The first of the names the provider reported, since each spells it its own way.
 *
 * @param usage   The turn's usage dict; NULL reads as empty.
 * @param first   Preferred name.
 * @param second  Alternative name.
 * @return An int value, or NULL when neither is an integer.
 */

static sp_val *usage_token(const sp_val *usage, const char *first, const char *second)
{
	const char *names[] = { first, second };
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		sp_val *value = spv_get(usage, names[i]);

		if (spv_is_int(value))
			return value;
	}

	return NULL;
}

/**
 * @brief Traces what one composed request carries, by count and reason only.
 *
 * @param context       Task the request belongs to.
 * @param snapshot      The engine's selection.
 * @param system        The system prompt rendered from it.
 * @param conversation  The messages rendered from it.
 * @param use_tools     Whether the tools are offered.
 */

static void trace_context(struct agent_context *context, const struct context_snapshot *snapshot,
			  const char *system, const struct sp_vec *conversation, bool use_tools)
{
	sp_val *layer_tokens = spv_dict();
	sp_val *layer_items = spv_dict();
	sp_val *exclusions = spv_dict();
	sp_val *truncations = spv_dict();
	struct trace_fields fields = { 0 };
	struct layer_statistics *stats;
	const char *layer;
	size_t i;

	SP_MAP_FOREACH(snapshot->layer_statistics, layer, stats) {
		spv_set_int(layer_tokens, layer, stats->estimated_tokens);
		spv_set_int(layer_items, layer, stats->included_items);
	}

	/*
	 * What was dropped and what was cut is traced by reason and count, not
	 * by item: the content itself never goes into a trace.
	 */

	for (i = 0; i < snapshot->excluded_items->len; i++) {
		struct excluded_context_item *excluded =
			SP_VEC_AT(struct excluded_context_item, snapshot->excluded_items, i);

		spv_set_int(exclusions, excluded->reason,
			    spv_get_int(exclusions, excluded->reason, 0) + 1);
	}

	for (i = 0; i < snapshot->truncation_decisions->len; i++) {
		struct truncation_decision *decision =
			SP_VEC_AT(struct truncation_decision, snapshot->truncation_decisions, i);

		spv_set_int(truncations, decision->reason,
			    spv_get_int(truncations, decision->reason, 0) + 1);
	}

	fields.provider = context->provider;
	fields.model = context->model;
	fields.context_tokens_estimate = spv_int(snapshot->estimated_input_tokens);
	fields.metadata = spv_dict_of(
		"composition_stage", spv_str("model_request"),
		"system_prompt_chars", spv_int((int64_t)sp_cplen(system)),
		"conversation_message_count", spv_int((int64_t)conversation->len),
		"tool_schema_count",
		spv_int(use_tools && context->tools ? (int64_t)context->tools->len : 0),
		"configured_context_limit", spv_int(snapshot->context_limit),
		"configured_output_reserve", spv_int(snapshot->output_reserve),
		"safety_margin_tokens", spv_int(snapshot->safety_margin),
		"available_input_tokens", spv_int(snapshot->available_input_tokens),
		"fixed_input_tokens", spv_int(snapshot->fixed_input_tokens),
		"tokens_by_layer", layer_tokens,
		"items_by_layer", layer_items,
		"included_item_count", spv_int((int64_t)snapshot->selected_items->len),
		"excluded_item_count", spv_int((int64_t)snapshot->excluded_items->len),
		"exclusion_reasons", exclusions,
		"truncation_count", spv_int((int64_t)snapshot->truncation_decisions->len),
		"truncation_reasons", truncations,
		"overflow_tokens", spv_int(snapshot->overflow_tokens),
		"token_estimate_approximate", spv_bool(snapshot->estimate_is_approximate),
		"raw_content_recorded", spv_bool(false), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_CONTEXT_COMPOSED,
			   agent_context_task_id(context), &fields);
}

/**
 * @brief Reports a training capture failure and detaches the recorder.
 *
 * Clears the pending error.
 *
 * @param context  Task whose recorder failed.
 * @param stage    Which capture failed.
 */

static void training_capture_failed(struct agent_context *context, const char *stage)
{
	const char *category = sp_err_type()->name;

	sp_err_clear();
	context->observer->notice(context->observer->self, "training_capture_error",
				  spv_dict_of("stage", spv_str(stage), "error_category",
					      spv_str(category), NULL));
	context->training_recorder = NULL;
}

/**
 * @brief One model call, repeated as long as the retry policy allows.
 *
 * A cancellation and a spent budget are never retried. A failed attempt is
 * refunded to the budget, since it gave the turn nothing to build on.
 *
 * @param self       Runtime the call runs on.
 * @param context    Task the call belongs to.
 * @param use_tools  Whether the tools are offered.
 * @param opts       Optional parts; NULL for the defaults.
 * @return The model's turn; NULL with a pending error on failure.
 * @exception OperationCancelled when the task was cancelled.
 * @exception BudgetExceeded when a budget is spent.
 */

struct model_turn *model_turn_mixin_complete_with_retry(
	struct agent_runtime *self, struct agent_context *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts)
{
	int64_t attempts = 0;

	for (;;) {
		struct trace_fields fields = { 0 };
		struct retry_decision *decision;
		struct sp_err_state *error;
		struct model_turn *turn;
		struct budget_manager *manager;
		const char *summary;
		bool should_retry;

		if (cancellation_token_raise_if_cancelled(context->cancellation) < 0)
			return NULL;

		if (recording_mixin_persist_session(
			    context, SESSION_EVENT_TYPE_MODEL_TURN_STARTED,
			    spv_dict_of("attempt", spv_int(attempts + 1), NULL),
			    in_flight_operation_new("model", tracing_new_action_id("model_call"),
						    "model_complete", false),
			    NULL) < 0)
			return NULL;

		turn = model_turn_mixin_complete_model_turn(self, context, use_tools, opts);

		if (turn && cancellation_token_raise_if_cancelled(context->cancellation) == 0 &&
		    recording_mixin_persist_session(
			    context, SESSION_EVENT_TYPE_MODEL_TURN_COMPLETED,
			    spv_dict_of("stop_reason", spv_str(stop_reason_str(turn->stop_reason)),
					NULL),
			    NULL, NULL) == 0)
			return turn;

		/*
		 * A cancellation is the user's decision, not a model failure, and
		 * a spent budget says stop: neither is ever retried. Retrying a
		 * spent budget would also refund it on every attempt, and the turn
		 * would run past its limit.
		 */

		if (sp_err_is(&OperationCancelled) || sp_err_is(&BudgetExceeded) ||
		    !sp_err_is(&Exception))
			return NULL;

		summary = sp_cpslice(sp_err_msg(), 0, 240);
		error = sp_err_fetch();
		decision = retry_policy_decide(
			context->retry_policy,
			failure_new(FAILURE_KIND_MODEL_ERROR, summary, NULL, NULL), attempts);

		if (!decision)
			return NULL;

		should_retry = retry_decision_should_retry(decision);

		fields.session_id = agent_context_session_id(context);
		fields.status = should_retry ? EVENT_STATUS_DETECTED : EVENT_STATUS_FAILED;
		fields.error_category = failure_kind_str(FAILURE_KIND_MODEL_ERROR);
		fields.metadata = spv_dict_of(
			"decision", spv_str(retry_action_str(decision->action)),
			"attempt", spv_int(decision->attempt),
			"maximum_attempts", spv_int(decision->maximum_attempts), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_RETRY_DECISION,
				   agent_context_task_id(context), &fields);

		if (!should_retry) {
			sp_err_restore(error);

			return NULL;
		}

		attempts++;

		/*
		 * The attempt that just failed was charged to the turn's budget and
		 * gave it nothing: no assistant message, no tool call, nothing the
		 * next round can build on. Refunded here, where the caller is the
		 * only one that knows the attempt produced nothing.
		 */

		manager = context->budget_manager;

		if (manager) {
			budget_manager_refund(manager, BUDGET_KIND_PRIMARY_MODEL_CALLS, 1);
			budget_manager_refund(manager, BUDGET_KIND_MODEL_TURNS, 1);
		}

		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_RETRY_RECORDED, STATE_SOURCE_HARNESS,
			    spv_dict_of("reason", spv_str(failure_kind_str(FAILURE_KIND_MODEL_ERROR)),
					NULL)))
			return NULL;
	}
}

/**
 * @brief Closes the model span and the state of a call the backend raised on.
 *
 * Leaves the backend's error pending, unless recording the failed action
 * itself fails, whose error then replaces it.
 *
 * @param context    Task the call belongs to.
 * @param recorder   The training recorder still attached, or NULL.
 * @param span       The call's span.
 * @param action_id  The call's action identifier.
 */

static void model_call_raised(struct agent_context *context, struct training_recorder *recorder,
			      struct trace_span *span, const char *action_id)
{
	const struct sp_exc_type *type = sp_err_type();
	const char *message = sp_err_msg();
	struct trace_fields fields = { 0 };
	struct sp_err_state *error = sp_err_fetch();
	const char *summary;

	if (recorder &&
	    training_recorder_fail_model_turn(recorder, message, action_id,
					      context->working_state->mutation_generation) < 0) {
		sp_err_clear();
		context->training_recorder = NULL;
	}

	fields.provider = context->provider;
	fields.model = context->model;
	trace_span_fail(span, type, message, &fields);

	summary = sp_cpslice(message, 0, 240);

	if (!agent_context_apply_state_event(
		    context, STATE_EVENT_TYPE_ACTION_FAILED, STATE_SOURCE_HARNESS,
		    spv_dict_of("action_id", spv_str(action_id),
				"kind", spv_str(action_kind_str(ACTION_KIND_MODEL)),
				"name", spv_str("model_complete"),
				"observed_status", spv_str("failed"),
				"category", spv_str(type->name),
				"summary", spv_str(sp_empty(summary) ? type->name : summary),
				"round_number", spv_int(context->working_state->current_round),
				NULL)))
		return;

	sp_err_restore(error);
}

/**
 * @brief One model call: composed, charged, traced and recorded.
 *
 * Input tokens are charged from the composed snapshot. A backend that
 * reports an error in the turn instead of failing is still recorded as a
 * failed action, and the turn is returned.
 *
 * @param self       Runtime the call runs on.
 * @param context    Task the call belongs to.
 * @param use_tools  Whether the tools are offered.
 * @param opts       Optional parts; NULL for the defaults.
 * @return The model's turn; NULL with a pending error on failure.
 * @exception BudgetExceeded when a budget is spent.
 */

struct model_turn *model_turn_mixin_complete_model_turn(
	struct agent_runtime *self, struct agent_context *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts)
{
	static const struct model_turn_mixin_complete_model_turn_opts defaults = {};
	const struct sp_vec *conversation;
	struct training_recorder *recorder;
	struct context_snapshot *snapshot;
	struct trace_fields span_fields = { 0 };
	struct trace_fields fields = { 0 };
	struct sp_vec *selected;
	struct trace_span *span;
	struct model_turn *turn;
	const char *system, *action_id;
	sp_val *usage, *output_tokens;
	size_t i;

	if (!opts)
		opts = &defaults;

	conversation = opts->conversation && opts->conversation->len ? opts->conversation
								     : context->conversation;

	if (model_turn_mixin_compose_context(self, context, conversation, use_tools, &snapshot,
					     &system, &selected) < 0)
		return NULL;

	/*
	 * Input tokens are charged from the composed snapshot rather than from
	 * the provider's own count, which only arrives after the call.
	 *
	 * `grace` is the one call a spent budget still allows: the tool-less
	 * question "what did you just do", asked so a turn that ran out of room
	 * hands back its work instead of a blank. Charging it would be charging
	 * the budget for reporting that the budget ended.
	 */

	if (context->budget_manager && !opts->grace) {
		if (budget_manager_consume(context->budget_manager, BUDGET_KIND_PRIMARY_MODEL_CALLS,
					   1, false) < 0 ||
		    budget_manager_consume(context->budget_manager, BUDGET_KIND_MODEL_TURNS, 1,
					   false) < 0 ||
		    budget_manager_consume(context->budget_manager, BUDGET_KIND_INPUT_TOKENS,
					   snapshot->estimated_input_tokens, true) < 0)
			return NULL;
	}

	trace_context(context, snapshot, system, selected, use_tools);

	action_id = tracing_new_action_id("model");

	/*
	 * Held in a local as well: a capture failure detaches the recorder from
	 * the context, and the rest of this call must then skip it too.
	 */

	recorder = context->training_recorder;

	if (recorder) {
		struct sp_strv *memory = sp_strv_new();
		bool external = false;
		const char *purpose = opts->purpose;

		if (sp_empty(purpose))
			purpose = sp_streq(context->role, "main") ? "primary_agent" : context->role;

		for (i = 0; i < snapshot->selected_items->len; i++) {
			struct context_item *item =
				SP_VEC_AT(struct context_item, snapshot->selected_items, i);

			if (item->layer == CONTEXT_LAYER_DURABLE_MEMORY)
				sp_strv_push(memory, item->item_id);

			if (sp_streq(item->source, "external_web") ||
			    sp_streq(item->source, "search_internet") || sp_streq(item->source, "web"))
				external = true;
		}

		if (training_recorder_begin_model_turn(
			    recorder, system, selected, context->tools, context->role, purpose,
			    context->working_state->mutation_generation, memory, external,
			    use_tools) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			training_capture_failed(context, "model_input");
			recorder = NULL;
		}
	}

	span_fields.provider = context->provider;
	span_fields.model = context->model;
	span_fields.context_tokens_estimate = spv_int(snapshot->estimated_input_tokens);
	span_fields.metadata = spv_dict_of(
		"purpose", spv_str("primary_agent"),
		"conversation_message_count", spv_int((int64_t)selected->len),
		"tool_schema_count",
		spv_int(use_tools && context->tools ? (int64_t)context->tools->len : 0),
		"use_tools", spv_bool(use_tools), NULL);
	span = trace_emitter_start_span(context->trace, EVENT_TYPE_MODEL_CALL_STARTED,
					EVENT_TYPE_MODEL_CALL_FINISHED,
					EVENT_TYPE_MODEL_CALL_FAILED, agent_context_task_id(context),
					&span_fields);

	turn = model_backend_complete(context->backend, system, selected,
				      narrowed(context->tools, opts->only_tools), use_tools,
				      opts->on_token, opts->on_token_ctx);

	if (!turn) {
		if (sp_err_is(&Exception))
			model_call_raised(context, recorder, span, action_id);

		return NULL;
	}

	usage = turn->usage ? turn->usage : spv_dict();

	/*
	 * The provider's own output count is preferred; without it the text is
	 * charged at a rough four characters per token, flagged as approximate.
	 */

	if (context->budget_manager) {
		output_tokens = usage_token(usage, "output_tokens", "completion_tokens");

		if (budget_manager_consume(context->budget_manager, BUDGET_KIND_OUTPUT_TOKENS,
					   output_tokens ? spv_as_int(output_tokens, 0)
							 : (int64_t)sp_cplen(turn->text) / 4 + 1,
					   !output_tokens) < 0)
			return NULL;
	}

	fields.provider = context->provider;
	fields.model = context->model;
	fields.input_tokens = usage_token(usage, "input_tokens", "prompt_tokens");
	fields.output_tokens = usage_token(usage, "output_tokens", "completion_tokens");
	fields.context_tokens_estimate = spv_int(snapshot->estimated_input_tokens);
	fields.metadata = spv_dict_of(
		"purpose", spv_str("primary_agent"),
		"stop_reason", spv_str(stop_reason_str(turn->stop_reason)),
		"tool_call_count", spv_int((int64_t)turn->tool_calls->len),
		"response_chars", spv_int((int64_t)sp_cplen(turn->text)), NULL);

	/*
	 * A backend that reports an error in the turn rather than raising is
	 * still a failed action, and is recorded as one.
	 */

	if (turn->stop_reason == STOP_REASON_ERROR) {
		const char *error = sp_or(turn->error, "model backend returned an error");

		fields.error_category = "model_error";
		trace_span_fail(span, NULL, error, &fields);

		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_ACTION_FAILED, STATE_SOURCE_HARNESS,
			    spv_dict_of("action_id", spv_str(action_id),
					"kind", spv_str(action_kind_str(ACTION_KIND_MODEL)),
					"name", spv_str("model_complete"),
					"observed_status", spv_str("failed"),
					"category", spv_str("model_error"),
					"summary", spv_str(sp_cpslice(error, 0, 240)),
					"round_number",
					spv_int(context->working_state->current_round), NULL)))
			return NULL;
	} else {
		trace_span_finish(span, &fields);

		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_ACTION_SUCCEEDED, STATE_SOURCE_HARNESS,
			    spv_dict_of("action_id", spv_str(action_id),
					"kind", spv_str(action_kind_str(ACTION_KIND_MODEL)),
					"name", spv_str("model_complete"),
					"observed_status", spv_str("ok"),
					"summary", NULL,
					"round_number",
					spv_int(context->working_state->current_round), NULL)))
			return NULL;
	}

	if (recorder) {
		int rc;

		if (turn->stop_reason == STOP_REASON_ERROR)
			rc = training_recorder_fail_model_turn(
				recorder, sp_or(turn->error, "model backend returned an error"),
				action_id, context->working_state->mutation_generation);
		else
			rc = training_recorder_complete_model_turn(
				recorder, turn, action_id,
				context->working_state->mutation_generation);

		if (rc < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			training_capture_failed(context, "model_output");
		}
	}

	return turn;
}

/**
 * @brief Closes an observer activity without losing a pending error.
 *
 * @param context   Task whose observer opened it.
 * @param activity  The activity to close.
 */

static void end_activity(struct agent_context *context, struct runtime_observer_activity *activity)
{
	struct sp_err_state *saved = sp_err_fetch();

	context->observer->model_activity_end(context->observer->self, activity);
	sp_err_restore(saved);
}

/**
 * @brief Runs the compaction the cooldown allows and the context needs.
 *
 * Returns the request with the new summary folded in when compaction
 * succeeded, else the request with the existing summary, so a failure costs
 * nothing gained.
 *
 * @param context  Task the request belongs to.
 * @param request  The composed request, before any summary.
 * @return The request to compose; NULL with a pending error.
 */

static struct context_request *compact_context(struct agent_context *context,
					       struct context_request *request)
{
	struct compaction_artifact *artifact = context->compaction_artifact;
	struct compaction_request *compaction_request;
	struct runtime_observer_activity *activity;
	struct context_request *effective;
	struct compaction_service *service;
	struct compaction_result *result;
	struct trace_fields fields = { 0 };
	const struct sp_exc_type *type;
	int64_t round_now, since, limit, estimate, cooldown;
	double pressure, urgent;
	const char *message;

	service = compaction_service_new(
		context->context_engine,
		model_backend_summarizer_as_conversation_summarizer(model_backend_summarizer_new(
			context->backend, context->trace, context->provider, context->model,
			context->budget_manager)),
		context->compaction_policy, context->trace);

	effective = artifact ? compaction_service_apply_artifact(service, request, artifact)
			     : request;

	if (!effective)
		return NULL;

	/*
	 * A cooldown, because compaction has no hysteresis of its own. It fires
	 * above a fraction of the window, and one round after a successful
	 * compaction the context is back above it, so a turn that crosses the
	 * threshold once would pay for a compaction every round for the rest
	 * of its life.
	 *
	 * Skipped only while there is room to skip it. Past the urgent mark the
	 * call would be at risk of overflowing, and a slow compaction is
	 * cheaper than a turn that cannot continue.
	 */

	round_now = context->working_state->current_round;
	since = round_now - context->last_compaction_round;
	limit = effective->context_limit ? effective->context_limit : 1;

	if (limit < 1)
		limit = 1;

	estimate = context_engine_estimate_request_tokens(context->context_engine, effective);

	if (estimate < 0 && sp_err())
		return NULL;

	pressure = (double)estimate / (double)limit;
	cooldown = AGENT_MODEL_TURN_COMPACTION_COOLDOWN_ROUNDS;
	SP_PROPAGATE(NULL);
	urgent = AGENT_MODEL_TURN_COMPACTION_URGENT;
	SP_PROPAGATE(NULL);

	if (since < cooldown && pressure < urgent)
		return effective;

	compaction_request = compaction_request_new(context->working_state, effective, artifact,
						    "automatic_context_pressure");

	/*
	 * The cooldown says compaction is allowed now; it does not say the
	 * context needs it. Asked of the service rather than re-derived here:
	 * it is the same question compaction asks of the same numbers, so the
	 * label shown and the work done cannot disagree.
	 */

	if (!compaction_service_will_compact(service, compaction_request)) {
		SP_PROPAGATE(NULL);

		return effective;
	}

	context->last_compaction_round = round_now;

	/* Compaction is a model call, and work the operator waits for has to be visible. */

	activity = context->observer->model_activity(context->observer->self,
						     "Compacting context\xE2\x80\xA6");

	if (activity) {
		result = compaction_service_compact(service, compaction_request);
		end_activity(context, activity);

		if (result && result->succeeded) {
			context->compaction_artifact = result->artifact;

			if (recording_mixin_persist_session(
				    context, SESSION_EVENT_TYPE_COMPACTION_COMPLETED,
				    spv_dict_of("generation",
						spv_int(result->artifact->conversation_summary
								->generation),
						"messages_compacted",
						spv_int(result->artifact->messages_compacted), NULL),
				    NULL, NULL) == 0) {
				struct context_request *applied = compaction_service_apply_artifact(
					service, request, result->artifact);

				if (applied)
					return applied;
			}
		} else if (result) {
			return effective;
		}
	}

	if (!sp_err_is(&Exception))
		return NULL;

	type = sp_err_type();
	message = sp_err_msg();
	sp_err_clear();

	fields.status = EVENT_STATUS_FAILED;
	fields.error_category = type->name;
	fields.error_summary = sp_cpslice(message, 0, 240);
	fields.metadata = spv_dict_of("trigger_reason", spv_str("automatic_context_pressure"),
				      "validation_result", spv_str("not_committed"),
				      "raw_content_recorded", spv_bool(false), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_COMPACTION_FAILED,
			   agent_context_task_id(context), &fields);

	/*
	 * Said once per turn, not once per round. A summarizer that cannot
	 * meet its bound fails on every attempt for the rest of the turn;
	 * announcing each one would drown the turn, never announcing it would
	 * hide that every later round pays for it.
	 */

	if (!context->compaction_failure_reported) {
		context->compaction_failure_reported = true;
		context->observer->notice(context->observer->self, "compaction_failed",
					  spv_dict_of("reason", spv_str(sp_cpslice(message, 0, 160)),
						      "trigger", spv_str("context_pressure"),
						      NULL));
	}

	return effective;
}

/**
 * @brief Composes what one model request carries, compacting when it must.
 *
 * The working-state projection is regenerated and replaces the stale one in
 * the context items. Records in the context which tool results the request
 * left out.
 *
 * @param self          Runtime the call runs on.
 * @param context       Task the request belongs to.
 * @param conversation  Messages to compose from, struct conversation_message *.
 * @param use_tools     Whether the tool schemas count against the input.
 * @param snapshot      Receives the engine's snapshot.
 * @param system        Receives the system prompt.
 * @param selected      Receives the messages kept, struct conversation_message *.
 * @return 0, or -1 with a pending error.
 */

int model_turn_mixin_compose_context(struct agent_runtime *self, struct agent_context *context,
				     const struct sp_vec *conversation, bool use_tools,
				     struct context_snapshot **snapshot, const char **system,
				     struct sp_vec **selected)
{
	struct context_item *projection;
	struct context_request *request;
	struct sp_vec *items = sp_vec_new();
	struct sp_vec *messages;
	struct context_snapshot *composed;
	struct sp_set *dropped;
	const char *rendered;
	int64_t output_reserve;
	bool replaced = false;
	size_t i;

	/*
	 * The working-state projection is regenerated every turn, so the stale
	 * copy carried in the context items is swapped out rather than added to.
	 */

	projection = context_engine_working_state_context_item(context->working_state);

	if (!projection)
		return -1;

	for (i = 0; context->context_items && i < context->context_items->len; i++) {
		struct context_item *item =
			SP_VEC_AT(struct context_item, context->context_items, i);

		if (item->layer == CONTEXT_LAYER_TASK_WORKING_STATE) {
			sp_vec_push(items, projection);
			replaced = true;
		} else {
			sp_vec_push(items, item);
		}
	}

	if (!replaced)
		sp_vec_push(items, projection);

	messages = conversation_context_items(conversation);

	if (!messages)
		return -1;

	sp_vec_extend(items, messages);

	/* Room the reply will need, which the engine must not spend on input. */

	if (context->output_reserve) {
		output_reserve = spv_as_int(context->output_reserve, 0);
	} else {
		sp_val *value = model_backend_attr(context->backend, "max_tokens");

		if ((spv_is_int(value) || spv_is_bool(value)) && spv_as_int(value, 0) >= 0)
			output_reserve = spv_as_int(value, 0);
		else
			output_reserve = 8192;
	}

	request = context_request_new();
	request->items = items;
	request->context_limit = context->context_limit;
	request->output_reserve = output_reserve;
	request->safety_margin = context->safety_margin;
	request->fixed_input_tokens = model_turn_mixin_tool_schema_tokens(context->tools,
									  use_tools) + 4;

	request = compact_context(context, request);

	if (!request)
		return -1;

	composed = context_engine_compose(context->context_engine, request);

	if (!composed)
		return -1;

	if (render_context_snapshot(composed, &rendered, &messages) < 0)
		return -1;

	dropped = sp_set_difference(agent_model_turn_tool_result_ids(context->conversation),
				    agent_model_turn_tool_result_ids(messages));
	context->dropped_tool_results = dropped;

	*snapshot = composed;
	*system = rendered;
	*selected = messages;

	return 0;
}

/**
 * @brief A rough token count of the tool schemas one request carries.
 *
 * @param tools      Tools offered, struct tool_definition *.
 * @param use_tools  Whether they are sent at all.
 * @return 0 when they are not sent, else a quarter of their characters plus one.
 */

int64_t model_turn_mixin_tool_schema_tokens(const struct sp_vec *tools, bool use_tools)
{
	int64_t chars = 0;
	size_t i;

	if (!use_tools)
		return 0;

	for (i = 0; tools && i < tools->len; i++) {
		struct tool_definition *tool = SP_VEC_AT(struct tool_definition, tools, i);
		char *schema = sp_json_dumps_ex(tool->input_schema,
						SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

		chars += (int64_t)sp_cplen(tool->name) + (int64_t)sp_cplen(tool->description) +
			 (int64_t)sp_cplen(schema ? schema : "");

		if (!schema)
			sp_err_clear();
	}

	return chars / 4 + 1;
}

/**
 * @brief Shows text the model wrote before its final answer, and keeps it.
 *
 * Does nothing for an empty text.
 *
 * @param context     Task whose observer is told.
 * @param transcript  Receives the text.
 * @param text        What the model wrote; NULL reads as empty.
 */

void model_turn_mixin_show_intermediate(struct agent_context *context,
					struct sp_strv *transcript, const char *text)
{
	if (sp_empty(text))
		return;

	context->observer->intermediate_text(context->observer->self, text);
	sp_strv_push(transcript, text);
}
