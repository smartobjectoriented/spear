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
	ConversationMessage *message;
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
 * @param tools  Every tool of the task, ToolDefinition *.
 * @param names  The only tools allowed; NULL or empty allows them all.
 * @return The tools kept, or all of them when none matches.
 */

static const Vec *narrowed(const Vec *tools, const Strv *names)
{
	Vec *kept;
	size_t i;

	if (!names || names->len == 0)
		return tools;

	kept = Vec::create();

	for (i = 0; tools && i < tools->len; i++) {
		ToolDefinition *tool = SP_VEC_AT(ToolDefinition, tools, i);

		if (names->contains(tool->name))
			kept->push(tool);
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

static char *message_context_content(const ConversationMessage *message,
				     bool *text_only)
{
	Strv *parts = Strv::create();
	size_t i;

	*text_only = true;

	for (i = 0; i < message->content->len; i++) {
		struct content_block *block = SP_VEC_AT(struct content_block, message->content, i);

		if (block->kind == CONTENT_BLOCK_TEXT) {
			parts->push(((TextBlock *)block)->text);
		} else if (block->kind == CONTENT_BLOCK_TOOL_RESULT) {
			*text_only = false;
			parts->push(((ToolResultBlock *)block)->content);
		} else if (block->kind == CONTENT_BLOCK_TOOL_USE) {
			ToolUseBlock *use = (ToolUseBlock *)block;
			sp_val *arguments = use->arguments ? use->arguments : spv_dict();
			char *json;

			*text_only = false;
			json = sp_json_dumps_ex(arguments, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

			if (!json)
				return NULL;

			parts->push(sp_fmt("%s %s", use->name, json));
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
 * @param conversation  Messages, ConversationMessage *.
 * @return The items, ContextItem *; NULL with a pending error.
 */

static Vec *conversation_context_items(const Vec *conversation)
{
	Vec *items = Vec::create();
	Map *call_groups = Map::create();	/* call id -> group (const char *) */
	const char *plain_group = NULL;
	int64_t count = conversation ? (int64_t)conversation->len : 0;
	int64_t index;

	for (index = 0; index < count; index++) {
		ConversationMessage *message =
			SP_VEC_AT(ConversationMessage, conversation, index);
		Strv *call_ids = Strv::create();
		Vec *results = Vec::create();
		struct message_reference *reference;
		ContextItem *item;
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
				call_ids->push(((ToolUseBlock *)block)->id);
			else if (block->kind == CONTENT_BLOCK_TOOL_RESULT)
				results->push(block);
		}

		/*
		 * The eviction group is what keeps a call and its results together:
		 * drop one without the other and the conversation stops being
		 * well-formed.
		 */

		if (call_ids->len) {
			group = sp_cat("tool-exchange:", sp_join(",", call_ids), NULL);

			for (i = 0; i < call_ids->len; i++)
				call_groups->set(call_ids->items[i], (void *)group);
		} else if (results->len) {
			Set *groups = Set::create();

			for (i = 0; i < results->len; i++) {
				ToolResultBlock *block =
					SP_VEC_AT(ToolResultBlock, results, i);
				const char *known = static_cast<const char*>(call_groups->get(block->tool_call_id));

				Set::add(groups, known ? known
							 : sp_fmt("tool-result:%s", block->tool_call_id));
			}

			group = sp_join("+", groups->sorted());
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

		item = ContextItem::create();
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
		items->push(item);
	}

	return items;
}

/**
 * @brief The tool calls whose results these messages carry.
 *
 * A result with no content does not count.
 *
 * @param messages  Messages to read, ConversationMessage *; NULL for none.
 * @return The identifiers of those calls.
 */

Set *agent_model_turn_tool_result_ids(const Vec *messages)
{
	Set *ids = Set::create();
	size_t i, j;

	for (i = 0; messages && i < messages->len; i++) {
		ConversationMessage *message =
			SP_VEC_AT(ConversationMessage, messages, i);

		for (j = 0; message && message->content && j < message->content->len; j++) {
			struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);
			ToolResultBlock *result = (ToolResultBlock *)block;

			if (block->kind == CONTENT_BLOCK_TOOL_RESULT && !sp_empty(result->content))
				Set::add(ids, result->tool_call_id);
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

static bool all_text(const ConversationMessage *message)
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

static char *joined_text(const ConversationMessage *message)
{
	Buf *buf = Buf::create();
	size_t i;

	for (i = 0; i < message->content->len; i++)
		buf->add(SP_VEC_AT(TextBlock, message->content, i)->text);

	return buf->str();
}

/**
 * @brief Renders the engine's selection as a system prompt and messages.
 *
 * @param snapshot      The engine's selection.
 * @param system        Receives the system prompt.
 * @param conversation  Receives the messages, ConversationMessage *.
 * @return 0, or -1 with a pending error.
 */

static int render_context_snapshot(const ContextSnapshot *snapshot, const char **system,
				   Vec **conversation)
{
	Buf *text = Buf::create();
	Vec *messages = Vec::create();
	size_t i;

	for (i = 0; i < snapshot->selected_items->len; i++) {
		ContextItem *item =
			SP_VEC_AT(ContextItem, snapshot->selected_items, i);

		if (system_context_layer(item->layer) && !item->reference)
			text->add(item->content);
	}

	for (i = 0; i < snapshot->selected_items->len; i++) {
		ContextItem *item =
			SP_VEC_AT(ContextItem, snapshot->selected_items, i);
		struct message_reference *reference;
		ConversationMessage *message, *last;

		if (!item->reference)
			continue;

		reference = static_cast<struct message_reference*>(spv_as_ptr(item->reference));
		message = reference->message;

		if (reference->text_only && !sp_streq(item->content, reference->content)) {
			message = ConversationMessage::of(message->role, message->authored_by,
							  TextBlock::create(item->content), NULL);

			if (!message)
				return -1;
		}

		/*
		 * Merged only within one author. Folding a harness nudge into the
		 * operator's question would put the nudge's words back into what
		 * the routing reads as the request, which is the whole thing
		 * authored_by exists to prevent.
		 */

		last = static_cast<ConversationMessage*>(messages->len ? messages->items[messages->len - 1] : NULL);

		if (last && sp_streq(last->role, message->role) &&
		    sp_streq(last->authored_by, message->authored_by) && all_text(last) &&
		    all_text(message)) {
			char *merged = sp_fmt("%s\n\n%s", joined_text(last), joined_text(message));

			last = ConversationMessage::of(message->role, message->authored_by,
						       TextBlock::create(merged), NULL);

			if (!last)
				return -1;

			messages->items[messages->len - 1] = last;
		} else {
			messages->push(message);
		}
	}

	*system = text->str();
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

static void trace_context(AgentContext *context, const ContextSnapshot *snapshot,
			  const char *system, const Vec *conversation, bool use_tools)
{
	sp_val *layer_tokens = spv_dict();
	sp_val *layer_items = spv_dict();
	sp_val *exclusions = spv_dict();
	sp_val *truncations = spv_dict();
	struct trace_fields fields = { 0 };
	LayerStatistics *stats;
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
		ExcludedContextItem *excluded =
			SP_VEC_AT(ExcludedContextItem, snapshot->excluded_items, i);

		spv_set_int(exclusions, excluded->reason,
			    spv_get_int(exclusions, excluded->reason, 0) + 1);
	}

	for (i = 0; i < snapshot->truncation_decisions->len; i++) {
		TruncationDecision *decision =
			SP_VEC_AT(TruncationDecision, snapshot->truncation_decisions, i);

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
	context->trace->emit(EVENT_TYPE_CONTEXT_COMPOSED,
			   context->task_id(), &fields);
}

/**
 * @brief Reports a training capture failure and detaches the recorder.
 *
 * Clears the pending error.
 *
 * @param context  Task whose recorder failed.
 * @param stage    Which capture failed.
 */

static void training_capture_failed(AgentContext *context, const char *stage)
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

ModelTurn *model_turn_mixin_complete_with_retry(
	AgentRuntime *self, AgentContext *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts)
{
	int64_t attempts = 0;

	for (;;) {
		struct trace_fields fields = { 0 };
		RetryDecision *decision;
		struct sp_err_state *error;
		ModelTurn *turn;
		BudgetManager *manager;
		const char *summary;
		bool should_retry;

		if (context->cancellation->raise_if_cancelled() < 0)
			return NULL;

		if (recording_mixin_persist_session(
			    context, SESSION_EVENT_TYPE_MODEL_TURN_STARTED,
			    spv_dict_of("attempt", spv_int(attempts + 1), NULL),
			    InFlightOperation::create("model", tracing_new_action_id("model_call"),
						    "model_complete", false),
			    NULL) < 0)
			return NULL;

		turn = model_turn_mixin_complete_model_turn(self, context, use_tools, opts);

		if (turn && context->cancellation->raise_if_cancelled() == 0 &&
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
		decision = context->retry_policy->decide(
			Failure::create(FAILURE_KIND_MODEL_ERROR, summary, NULL, NULL), attempts);

		if (!decision)
			return NULL;

		should_retry = decision->should_retry();

		fields.session_id = context->session_id();
		fields.status = should_retry ? EVENT_STATUS_DETECTED : EVENT_STATUS_FAILED;
		fields.error_category = Failure::kind_str(FAILURE_KIND_MODEL_ERROR);
		fields.metadata = spv_dict_of(
			"decision", spv_str(retry_action_str(decision->action)),
			"attempt", spv_int(decision->attempt),
			"maximum_attempts", spv_int(decision->maximum_attempts), NULL);
		context->trace->emit(EVENT_TYPE_RETRY_DECISION,
				   context->task_id(), &fields);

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
			manager->refund(BUDGET_KIND_PRIMARY_MODEL_CALLS, 1);
			manager->refund(BUDGET_KIND_MODEL_TURNS, 1);
		}

		if (!context->apply_state_event(STATE_EVENT_TYPE_RETRY_RECORDED, STATE_SOURCE_HARNESS,
			    spv_dict_of("reason", spv_str(Failure::kind_str(FAILURE_KIND_MODEL_ERROR)),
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

static void model_call_raised(AgentContext *context, TrainingRecorder *recorder,
			      TraceSpan *span, const char *action_id)
{
	const struct sp_exc_type *type = sp_err_type();
	const char *message = sp_err_msg();
	struct trace_fields fields = { 0 };
	struct sp_err_state *error = sp_err_fetch();
	const char *summary;

	if (recorder &&
	    recorder->fail_model_turn(message, action_id,
					      context->working_state->mutation_generation) < 0) {
		sp_err_clear();
		context->training_recorder = NULL;
	}

	fields.provider = context->provider;
	fields.model = context->model;
	span->fail(type, message, &fields);

	summary = sp_cpslice(message, 0, 240);

	if (!context->apply_state_event(STATE_EVENT_TYPE_ACTION_FAILED, STATE_SOURCE_HARNESS,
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

ModelTurn *model_turn_mixin_complete_model_turn(
	AgentRuntime *self, AgentContext *context, bool use_tools,
	const struct model_turn_mixin_complete_model_turn_opts *opts)
{
	static const struct model_turn_mixin_complete_model_turn_opts defaults = {};
	const Vec *conversation;
	TrainingRecorder *recorder;
	ContextSnapshot *snapshot;
	struct trace_fields span_fields = { 0 };
	struct trace_fields fields = { 0 };
	Vec *selected;
	TraceSpan *span;
	ModelTurn *turn;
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
		if (context->budget_manager->consume(BUDGET_KIND_PRIMARY_MODEL_CALLS,
					   1, false) < 0 ||
		    context->budget_manager->consume(BUDGET_KIND_MODEL_TURNS, 1,
					   false) < 0 ||
		    context->budget_manager->consume(BUDGET_KIND_INPUT_TOKENS,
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
		Strv *memory = Strv::create();
		bool external = false;
		const char *purpose = opts->purpose;

		if (sp_empty(purpose))
			purpose = sp_streq(context->role, "main") ? "primary_agent" : context->role;

		for (i = 0; i < snapshot->selected_items->len; i++) {
			ContextItem *item =
				SP_VEC_AT(ContextItem, snapshot->selected_items, i);

			if (item->layer == CONTEXT_LAYER_DURABLE_MEMORY)
				memory->push(item->item_id);

			if (sp_streq(item->source, "external_web") ||
			    sp_streq(item->source, "search_internet") || sp_streq(item->source, "web"))
				external = true;
		}

		if (recorder->begin_model_turn(system, selected, context->tools, context->role, purpose,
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
	span = context->trace->start_span(EVENT_TYPE_MODEL_CALL_STARTED,
					EVENT_TYPE_MODEL_CALL_FINISHED,
					EVENT_TYPE_MODEL_CALL_FAILED, context->task_id(),
					&span_fields);

	turn = context->backend->get_complete(system, selected,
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

		if (context->budget_manager->consume(BUDGET_KIND_OUTPUT_TOKENS,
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
		span->fail(NULL, error, &fields);

		if (!context->apply_state_event(STATE_EVENT_TYPE_ACTION_FAILED, STATE_SOURCE_HARNESS,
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
		span->finish(&fields);

		if (!context->apply_state_event(STATE_EVENT_TYPE_ACTION_SUCCEEDED, STATE_SOURCE_HARNESS,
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
			rc = recorder->fail_model_turn(sp_or(turn->error, "model backend returned an error"),
				action_id, context->working_state->mutation_generation);
		else
			rc = recorder->complete_model_turn(turn, action_id,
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

static void end_activity(AgentContext *context, struct runtime_observer_activity *activity)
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

static ContextRequest *compact_context(AgentContext *context,
					       ContextRequest *request)
{
	CompactionArtifact *artifact = context->compaction_artifact;
	CompactionRequest *compaction_request;
	struct runtime_observer_activity *activity;
	ContextRequest *effective;
	CompactionService *service;
	struct compaction_result *result;
	struct trace_fields fields = { 0 };
	const struct sp_exc_type *type;
	int64_t round_now, since, limit, estimate, cooldown;
	double pressure, urgent;
	const char *message;

	service = CompactionService::create(
		context->context_engine,
		ModelBackendSummarizer::as_conversation_summarizer(ModelBackendSummarizer::create(
			context->backend, context->trace, context->provider, context->model,
			context->budget_manager)),
		context->compaction_policy, context->trace);

	effective = artifact ? service->apply_artifact(request, artifact)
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

	estimate = context->context_engine->estimate_request_tokens(effective);

	if (estimate < 0 && sp_err())
		return NULL;

	pressure = (double)estimate / (double)limit;
	cooldown = AGENT_MODEL_TURN_COMPACTION_COOLDOWN_ROUNDS;
	SP_PROPAGATE(NULL);
	urgent = AGENT_MODEL_TURN_COMPACTION_URGENT;
	SP_PROPAGATE(NULL);

	if (since < cooldown && pressure < urgent)
		return effective;

	compaction_request = CompactionRequest::create(context->working_state, effective, artifact,
						    "automatic_context_pressure");

	/*
	 * The cooldown says compaction is allowed now; it does not say the
	 * context needs it. Asked of the service rather than re-derived here:
	 * it is the same question compaction asks of the same numbers, so the
	 * label shown and the work done cannot disagree.
	 */

	if (!service->will_compact(compaction_request)) {
		SP_PROPAGATE(NULL);

		return effective;
	}

	context->last_compaction_round = round_now;

	/* Compaction is a model call, and work the operator waits for has to be visible. */

	activity = context->observer->model_activity(context->observer->self,
						     "Compacting context\xE2\x80\xA6");

	if (activity) {
		result = service->compact(compaction_request);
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
				ContextRequest *applied = service->apply_artifact(request, result->artifact);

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
	context->trace->emit(EVENT_TYPE_COMPACTION_FAILED,
			   context->task_id(), &fields);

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
 * @param conversation  Messages to compose from, ConversationMessage *.
 * @param use_tools     Whether the tool schemas count against the input.
 * @param snapshot      Receives the engine's snapshot.
 * @param system        Receives the system prompt.
 * @param selected      Receives the messages kept, ConversationMessage *.
 * @return 0, or -1 with a pending error.
 */

int model_turn_mixin_compose_context(AgentRuntime *self, AgentContext *context,
				     const Vec *conversation, bool use_tools,
				     ContextSnapshot **snapshot, const char **system,
				     Vec **selected)
{
	ContextItem *projection;
	ContextRequest *request;
	Vec *items = Vec::create();
	Vec *messages;
	ContextSnapshot *composed;
	Set *dropped;
	const char *rendered;
	int64_t output_reserve;
	bool replaced = false;
	size_t i;

	/*
	 * The working-state projection is regenerated every turn, so the stale
	 * copy carried in the context items is swapped out rather than added to.
	 */

	projection = ContextEngine::working_state_context_item(context->working_state);

	if (!projection)
		return -1;

	for (i = 0; context->context_items && i < context->context_items->len; i++) {
		ContextItem *item =
			SP_VEC_AT(ContextItem, context->context_items, i);

		if (item->layer == CONTEXT_LAYER_TASK_WORKING_STATE) {
			items->push(projection);
			replaced = true;
		} else {
			items->push(item);
		}
	}

	if (!replaced)
		items->push(projection);

	messages = conversation_context_items(conversation);

	if (!messages)
		return -1;

	items->extend(messages);

	/* Room the reply will need, which the engine must not spend on input. */

	if (context->output_reserve) {
		output_reserve = spv_as_int(context->output_reserve, 0);
	} else {
		sp_val *value = ModelBackend::get_attr(context->backend, "max_tokens");

		if ((spv_is_int(value) || spv_is_bool(value)) && spv_as_int(value, 0) >= 0)
			output_reserve = spv_as_int(value, 0);
		else
			output_reserve = 8192;
	}

	request = ContextRequest::create();
	request->items = items;
	request->context_limit = context->context_limit;
	request->output_reserve = output_reserve;
	request->safety_margin = context->safety_margin;
	request->fixed_input_tokens = model_turn_mixin_tool_schema_tokens(context->tools,
									  use_tools) + 4;

	request = compact_context(context, request);

	if (!request)
		return -1;

	composed = context->context_engine->compose(request);

	if (!composed)
		return -1;

	if (render_context_snapshot(composed, &rendered, &messages) < 0)
		return -1;

	dropped = agent_model_turn_tool_result_ids(context->conversation)->difference(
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
 * @param tools      Tools offered, ToolDefinition *.
 * @param use_tools  Whether they are sent at all.
 * @return 0 when they are not sent, else a quarter of their characters plus one.
 */

int64_t model_turn_mixin_tool_schema_tokens(const Vec *tools, bool use_tools)
{
	int64_t chars = 0;
	size_t i;

	if (!use_tools)
		return 0;

	for (i = 0; tools && i < tools->len; i++) {
		ToolDefinition *tool = SP_VEC_AT(ToolDefinition, tools, i);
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

void model_turn_mixin_show_intermediate(AgentContext *context,
					Strv *transcript, const char *text)
{
	if (sp_empty(text))
		return;

	context->observer->intermediate_text(context->observer->self, text);
	transcript->push(text);
}
