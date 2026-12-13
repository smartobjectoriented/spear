/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A change that has to satisfy a bound standard: the normative pass, the
 * implementation from a brief, and the check of the final source, with at
 * most one repair for an established violation.
 */

#include <client/normative/mixed/mixed_orchestration.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_notes.h>
#include <client/agent/integration/agent_roles.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/completion/agent_finalization.h>
#include <client/completion/verdict.h>
#include <client/context/context_engine.h>
#include <client/context/context_selection.h>
#include <client/context/workspace_context.h>
#include <client/evidence/agent_recording.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/tool_exposure.h>
#include <client/harness/tool_router.h>
#include <client/harness/tool_selection.h>
#include <client/models/model_backend.h>
#include <client/normative/normative_claims.h>
#include <client/normative/normative_constraints.h>
#include <client/normative/normative_coverage.h>
#include <client/normative/normative_evidence.h>
#include <client/normative/normative_predicates.h>
#include <client/normative/provision_identity.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <client/standard/standard_answer_policy.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/state/tracing.h>
#include <client/task/classification/answer_scope.h>
#include <client/task/task_controller.h>
#include <client/task/working_state.h>

/**
 * @brief The backend of a mixed turn, counting the prompt tokens each phase spends.
 *
 * Its model_backend entries wrap those of the backend it meters; every other
 * question goes to that backend unchanged.
 */

struct metered {
	ModelBackend face;    /**< What the passes are given. */
	ModelBackend *inner;  /**< The backend being metered. */
	sp_val *tokens;               /**< The record's token dict. */
	const char *phase;            /**< Bucket the next request is counted in. */
};

/**
 * @brief Creates the record of an orchestration that has not started.
 *
 * @return A record without packet, with empty vectors and dicts,
 *         implementation "NO_CHANGE" and normative status "NOT_DEMONSTRATED".
 */

MixedRecord *MixedRecord::create()
{
	MixedRecord *self = SP_NEW(MixedRecord);

	self->packet = NULL;
	self->prepass = "";
	self->statuses = Vec::create();
	self->checks = Vec::create();
	self->implementation = "NO_CHANGE";
	self->normative = NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED;
	self->verdict = "";
	self->repaired = false;
	self->tokens = spv_dict();
	self->excluded = 0;
	self->report = spv_dict();
	self->check_runs = Vec::create();

	return self;
}

/**
 * @brief Fills a template's "{name}" fields in one pass.
 *
 * A value is never read again for fields, as with a format call.
 *
 * @param template  Template text.
 * @param names     Field names, NULL-terminated.
 * @param values    Their values, in the same order.
 * @return The text.
 */

static char *fill(const char *template_, const char *const *names, const char *const *values)
{
	Buf *buf = Buf::create();
	const char *p = template_;

	while (*p) {
		bool done = false;

		if (*p == '{') {
			for (size_t i = 0; names[i]; i++) {
				size_t len = strlen(names[i]);

				if (strncmp(p + 1, names[i], len) == 0 && p[1 + len] == '}') {
					buf->add(values[i]);
					p += len + 2;
					done = true;
					break;
				}
			}
		}

		if (!done)
			buf->addc(*p++);
	}

	return buf->str();
}

/**
 * @brief Tells how the normative pass ended.
 *
 * FAILED when its finalization window failed, when it gave no answer, or when
 * it stopped on a model failure, a runtime failure, an invalid turn or an
 * interruption. WITHHELD when the packet is empty and one of the evidence
 * guards of its answer policy fired. ANSWERED otherwise.
 *
 * @param normative  Context the normative pass ran in.
 * @param prepass    What the pass returned.
 * @param packet     Constraint packet built from it.
 * @param reason     Receives why, or "" when the packet's own coverage reason
 *                   already says it; may be NULL.
 * @return MIXED_ORCHESTRATION_PREPASS_ANSWERED, _WITHHELD or _FAILED.
 */

const char *mixed_orchestration_prepass_outcome(const AgentContext *normative,
						const AgentResult *prepass,
						const NormativeConstraintSet *packet,
						const char **reason)
{
	const Finalization *window = normative->finalization;
	const StandardAnswerPolicy *policy = normative->standard_policy;
	enum runtime_terminal_reason ended = prepass->terminal_reason;
	const char *why = "";
	const char *outcome = MIXED_ORCHESTRATION_PREPASS_ANSWERED;

	if (window && sp_streq(window->state, AGENT_FINALIZATION_FAILED)) {
		outcome = MIXED_ORCHESTRATION_PREPASS_FAILED;
		why = sp_fmt("the normative pass did not complete: %s", sp_or(window->reason, ""));
	} else if (sp_empty(sp_strip(prepass->final_response)) ||
		   ended == RUNTIME_TERMINAL_REASON_MODEL_FAILURE ||
		   ended == RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE ||
		   ended == RUNTIME_TERMINAL_REASON_INVALID_TURN ||
		   ended == RUNTIME_TERMINAL_REASON_INTERRUPTED) {
		outcome = MIXED_ORCHESTRATION_PREPASS_FAILED;
		why = sp_fmt("the normative pass did not complete: it ended %s",
			     runtime_terminal_reason_str(ended));
	} else if (!packet->constraints->len && policy &&
		   (policy->guard_fired || policy->claims_fired || policy->precedence_fired ||
		    policy->conformance_fired)) {
		outcome = MIXED_ORCHESTRATION_PREPASS_WITHHELD;
		why = "the normative pass's answer was withheld: the retrieved evidence does not "
		      "support it";
	}

	if (reason)
		*reason = why;

	return outcome;
}

/**
 * @brief Counts the prompt tokens of one request in the current phase.
 *
 * @param self   Metered backend.
 * @param usage  The request's token counts, or NULL.
 */

static void metered_count(struct metered *self, const sp_val *usage)
{
	int64_t prompt = spv_as_int(spv_get(usage, "prompt_tokens"), 0);
	sp_val *bucket = spv_get(self->tokens, self->phase);

	if (!bucket) {
		bucket = spv_dict_of("requests", spv_int(0), "first", spv_int(0), "max", spv_int(0),
				     "total", spv_int(0), NULL);
		spv_set(self->tokens, self->phase, bucket);
	}

	spv_set_int(bucket, "requests", spv_get_int(bucket, "requests", 0) + 1);

	if (!spv_get_int(bucket, "first", 0))
		spv_set_int(bucket, "first", prompt);

	if (prompt > spv_get_int(bucket, "max", 0))
		spv_set_int(bucket, "max", prompt);

	spv_set_int(bucket, "total", spv_get_int(bucket, "total", 0) + prompt);
}

/**
 * @brief Completes a canonical turn on the metered backend, counting it.
 *
 * @param self          Metered backend.
 * @param system        System text.
 * @param conversation  Conversation.
 * @param tools         Tools offered.
 * @param use_tools     Whether tools are offered on this turn.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @return The turn; NULL with a pending error.
 */

static ModelTurn *metered_complete(void *self, const char *system,
					   const Vec *conversation,
					   const Vec *tools, bool use_tools,
					   model_backend_token_fn on_token, void *on_token_ctx)
{
	struct metered *metered = static_cast<struct metered*>(self);
	ModelTurn *turn = metered->inner->get_complete(system, conversation,
							 tools, use_tools, on_token, on_token_ctx);

	if (turn)
		metered_count(metered, turn->usage);

	return turn;
}

/**
 * @brief Completes a call on raw messages on the metered backend, counting it.
 *
 * @param self          Metered backend.
 * @param messages      Message dicts.
 * @param tools         Tool declarations.
 * @param max_tokens    Reply cap.
 * @param on_token      Liveness tick.
 * @param on_token_ctx  Its context.
 * @param stop          Cancellation poll.
 * @param stop_ctx      Its context.
 * @return The raw turn; NULL with a pending error.
 */

static RawTurn *metered_complete_messages(void *self, const sp_val *messages,
						  const sp_val *tools, int64_t max_tokens,
						  model_backend_token_fn on_token,
						  void *on_token_ctx, model_backend_stop_fn stop,
						  void *stop_ctx)
{
	struct metered *metered = static_cast<struct metered*>(self);
	RawTurn *turn = metered->inner->get_complete_messages(messages, tools,
								max_tokens, on_token, on_token_ctx,
								stop, stop_ctx);

	if (turn)
		metered_count(metered, turn->usage);

	return turn;
}

/**
 * @brief Gives the model name of the metered backend.
 *
 * @param self  Metered backend.
 * @return What the backend it meters says.
 */

static const char *metered_model_name(void *self)
{
	struct metered *metered = static_cast<struct metered*>(self);

	return metered->inner->discover_model_name(metered->inner->self);
}

/**
 * @brief Reads a named attribute of the metered backend.
 *
 * @param self  Metered backend.
 * @param name  Attribute.
 * @return What the backend it meters says.
 */

static sp_val *metered_attr(void *self, const char *name)
{
	struct metered *metered = static_cast<struct metered*>(self);

	return metered->inner->attr(metered->inner->self, name);
}

/**
 * @brief Wraps a backend so that every request is counted against a phase.
 *
 * @param inner   Backend to meter.
 * @param tokens  Dict the counts go in.
 * @return The metered backend, in the "prepass" phase.
 */

static struct metered *metered_new(ModelBackend *inner, sp_val *tokens)
{
	struct metered *self = SP_NEW(struct metered);

	self->inner = inner;
	self->tokens = tokens;
	self->phase = "prepass";
	self->face = *inner;
	self->face.self = self;
	self->face.kind = "metered";
	self->face.complete = inner->complete ? metered_complete : NULL;
	self->face.complete_messages = inner->complete_messages ? metered_complete_messages : NULL;
	self->face.discover_model_name = inner->discover_model_name ? metered_model_name : NULL;
	self->face.attr = inner->attr ? metered_attr : NULL;

	return self;
}

/**
 * @brief Tells whether a turn is mixed: bound, about both sides, and asking for a change.
 *
 * @param controller  Task controller handling the turn.
 * @param request     The task; it must select the coding core.
 * @param context     Context of the turn; it must carry a standard binding.
 * @param view        Tools selected for the turn; a read-only view never applies.
 * @return true when the three passes should run instead of one loop.
 */

bool mixed_orchestration_applies(const TaskController *controller,
				 const TaskRequest *request,
				 const AgentContext *context,
				 const ToolView *view)
{
	const char *scope;

	if (spv_is_none(context->standard_binding) || !request->coding_core || view->read_only)
		return false;

	scope = answer_scope_of(request->objective,
				answer_scope_prior_scope(context->conversation, true, false), true,
				false);

	return sp_streq(scope, ANSWER_SCOPE_MIXED) &&
	       agent_notes_wants_write((AgentContext *)context, request->objective);
}

/**
 * @brief Creates the orchestrator of a controller.
 *
 * @param controller  Task controller whose runtime, registry, tool exposure
 *                    policy and standard store the passes use.
 * @return The orchestrator.
 */

MixedOrchestrator *MixedOrchestrator::create(TaskController *controller)
{
	MixedOrchestrator *self = SP_NEW(MixedOrchestrator);

	self->controller = controller;
	self->bindings = NULL;
	self->bound_instances = NULL;

	return self;
}

/**
 * @brief Records one event of the orchestration on the trace and with the observer.
 *
 * @param context     Context of the turn.
 * @param event_type  What happened.
 * @param metadata    Details, a dict.
 */

static void event(AgentContext *context, enum event_type event_type, sp_val *metadata)
{
	struct trace_fields fields = { 0 };

	fields.session_id = context->session_id();
	fields.status = EVENT_STATUS_OK;
	fields.metadata = metadata;

	if (context->trace)
		context->trace->emit(event_type, context->task_id(),
				   &fields);

	if (context->observer && context->observer->notice)
		context->observer->notice(context->observer->self, event_type_str(event_type),
					  metadata);
}

/**
 * @brief Gives the value a phase's context holds under a key.
 *
 * @param context  Context of the turn.
 * @param phase    Phase name.
 * @param key      Key in the phase's dict.
 * @return The value, or NULL when the phase or the key is absent.
 */

static sp_val *phase_value(const AgentContext *context, const char *phase,
			   const char *key)
{
	return spv_get(spv_get(context->phase_contexts, phase), key);
}

/**
 * @brief Names the tools of a vector of definitions.
 *
 * @param definitions  Vector of ToolDefinition *.
 * @return Their names, in order.
 */

static Strv *names_of(const Vec *definitions)
{
	Strv *names = Strv::create();

	for (size_t i = 0; definitions && i < definitions->len; i++)
		names->push(((const ToolDefinition *)definitions->items[i])->name);

	return names;
}

/**
 * @brief Names the family a pass is offered, holds it to the tool contract, and records it.
 *
 * For the audit trail, never for the model.
 *
 * @param self         Orchestrator.
 * @param context      Context of the pass.
 * @param phase        Selection phase.
 * @param definitions  Tools the pass is offered.
 * @param coding       Whether the pass runs on the coding core.
 * @return 0; -1 with a pending error when the view breaks the contract.
 */

static int toolset(MixedOrchestrator *self, AgentContext *context,
		   const char *phase, const Vec *definitions, bool coding)
{
	const Gateway *gateway = context->capability_gateway;
	const Strv *external = NULL;
	ToolSelection *selection;

	if (gateway && Map::get_len(gateway->items))
		external = gateway->providers;

	selection = deterministic_tool_selector_select(DeterministicToolSelector::create(), phase,
						       names_of(definitions), coding, external);

	if (!selection)
		return -1;

	if (ToolSelection::check_contract(definitions, self->controller->registry, coding) < 0)
		return -1;

	event(context, EVENT_TYPE_TOOLSET_SELECTED, selection->to_val());

	return 0;
}

/**
 * @brief Sets the tools a pass sees and the boundary it runs under.
 *
 * The normative pass reads the standard and nothing else; the implementation
 * sees the coding view.
 *
 * @param self       Orchestrator.
 * @param context    Context of the pass.
 * @param objective  What the pass is asked.
 * @param coding     Whether the pass is the implementation.
 * @return The view; NULL with a pending error.
 */

static ToolView *view_for(MixedOrchestrator *self, AgentContext *context,
				  const char *objective, bool coding)
{
	struct tool_exposure_policy_select_opts opts = { 0 };
	Vec *definitions;
	ToolView *view;

	opts.objective = objective;
	opts.standard_bound = !coding;
	opts.toolset = coding ? "coding" : NULL;
	opts.retrieval_unavailable = true;
	view = self->controller->tool_exposure_policy->select(
					   self->controller->registry, AGENT_ROLE_MAIN, NULL, &opts);

	if (!view)
		return NULL;

	definitions = view->definitions;

	if (!coding) {
		definitions = Vec::create();

		for (size_t i = 0; i < view->definitions->len; i++) {
			ToolDefinition *item = static_cast<ToolDefinition*>(view->definitions->items[i]);

			if (sp_startswith(item->name, "standard."))
				definitions->push(item);
		}
	}

	context->tools = definitions;
	context->execution_core = coding ? "coding" : "legacy";
	context->read_only = !coding;
	context->advisory = !coding;

	return view;
}

/**
 * @brief What the normative pass's executor needs to tell offered calls from others.
 */

struct standard_only {
	Set *offered;                 /**< Names of the tools offered. */
	agent_context_tool_executor_fn execute; /**< The turn's own executor. */
	void *execute_ctx;                      /**< Its context. */
};

/**
 * @brief Builds the answer to a call the normative pass does not run.
 *
 * @param call_id  Id of the call.
 * @param name     Tool the model asked for.
 * @return A denied result, as the model reads it.
 */

static ToolResultEnvelope *refusal(const char *call_id, const char *name)
{
	ToolResultEnvelope *envelope = ToolResultEnvelope::create();
	char *text = sp_fmt("ERROR: '%s' is not available here: this pass answers from the "
			    "bound standard alone, with the standard's own tools.", name);

	envelope->tool_call_id = call_id;
	envelope->action_id = tracing_new_action_id(name);
	envelope->tool_name = name;
	envelope->success = false;
	envelope->status = TOOL_RESULT_STATUS_DENIED;
	envelope->text = text;
	envelope->model_content = text;
	envelope->category = "other";
	envelope->duration_seconds = 0.0;
	envelope->output_bytes = (int64_t)sp_cplen(text);
	envelope->error_category = "not_offered";
	envelope->error_summary = text;

	return envelope;
}

/**
 * @brief Runs a call of the normative pass when it is one of the tools offered.
 *
 * @param ctx        struct standard_only *.
 * @param context    Context of the pass.
 * @param call_id    Id of the call.
 * @param name       Tool the model asked for.
 * @param arguments  Its arguments.
 * @param cache      The turn's execution cache.
 * @return The result, or a refusal for a tool that was not offered.
 */

static ToolResultEnvelope *standard_only_execute(void *ctx,
							  AgentContext *context,
							  const char *call_id, const char *name,
							  const sp_val *arguments, sp_val *cache)
{
	struct standard_only *self = static_cast<struct standard_only*>(ctx);

	if (!Set::has(self->offered, name))
		return refusal(call_id, name);

	return self->execute(self->execute_ctx, context, call_id, name, arguments, cache);
}

/**
 * @brief Gives the conversation of a pass: the turn without its last message, then more.
 *
 * @param turn  The turn's conversation.
 * @return A new vector of ConversationMessage *.
 */

static Vec *turn_head(const Vec *turn)
{
	return Vec::slice(turn, 0, -1);
}

/**
 * @brief Builds the normative pass's own context.
 *
 * The same session, its own working state, and the standard's tools as the
 * only tools that run: the pass ends as a turn ends, and the implementation
 * after it must start from a live state.
 *
 * @param self      Orchestrator.
 * @param context   Context of the turn.
 * @param question  The pass's question.
 * @param turn      The turn's conversation.
 * @return The context; NULL with a pending error.
 */

static AgentContext *normative_context(MixedOrchestrator *self,
					       AgentContext *context,
					       const char *question, const Vec *turn)
{
	AgentContext *normative = SP_NEW(AgentContext);
	struct standard_only *executor;
	ConversationMessage *message;
	Vec *items;

	*normative = *context;
	normative->working_state = WorkingState::start(context->task_id(), question,
						       spv_int(context->max_model_rounds),
						       spv_int(context->max_tool_actions));

	if (!normative->working_state)
		return NULL;

	message = ConversationMessage::of("user", NULL, TextBlock::create(question), NULL);

	if (!message)
		return NULL;

	normative->conversation = turn_head(turn);
	normative->conversation->push(message);
	normative->work_phase = NULL;
	normative->capability_gateway = NULL;
	normative->knowledge_door = NULL;

	if (!view_for(self, normative, question, false))
		return NULL;

	items = static_cast<Vec*>(spv_as_ptr(phase_value(context, CONTEXT_SELECTION_MIXED_PREPASS, "context_items")));

	if (items && items->len) {
		Buf *prompt = Buf::create();

		/*
		 * The pre-pass reads the standard: it is given the normative
		 * selection, with no coding rule, memory, procedure or code corpus.
		 */

		normative->context_items = items;

		for (size_t i = 0; i < items->len; i++)
			prompt->add(((const ContextItem *)items->items[i])->content);

		normative->system_prompt = prompt->str();
	}

	if (toolset(self, normative, CONTEXT_SELECTION_MIXED_PREPASS, normative->tools, false) < 0)
		return NULL;

	executor = SP_NEW(struct standard_only);
	executor->offered = Set::from_strv(names_of(normative->tools));
	executor->execute = context->tool_executor;
	executor->execute_ctx = context->tool_executor_ctx;
	normative->tool_executor = standard_only_execute;
	normative->tool_executor_ctx = executor;

	return normative;
}

/**
 * @brief Reads every provision record of the bound revision, once per store.
 *
 * Without a readable store, the records the pass itself observed.
 *
 * @param self     Orchestrator.
 * @param binding  The bound standard.
 * @param records  Map from a printed key to the records the pass observed.
 * @return The universe.
 */

static Universe *universe_of(MixedOrchestrator *self,
				    const StandardBinding *binding,
				    const Map *records)
{
	TaskController *controller = self->controller;
	Map *cache = controller->_provision_universe;
	const char *key = sp_json_dumps(spv_list_of(2, spv_str(binding->standard_id),
						    spv_str(binding->revision)));
	Universe *universe;
	Vec *loaded, *found;
	sp_val *units;

	if (!cache)
		cache = Map::create();

	if (cache->has(key))
		return static_cast<Universe*>(cache->get(key));

	loaded = controller->standard_store
			 ? controller->standard_store->load_units(
						     binding->standard_id, binding->revision)
			 : NULL;
	units = spv_list();

	for (size_t i = 0; loaded && i < loaded->len; i++)
		spv_append(units, (static_cast<const StandardDocumentUnit*>(loaded->items[i]))->to_val());

	found = loaded ? provision_identity_records_for_units(units, NULL) : NULL;

	if (!found) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return Universe::create(Map::values(records), spv_list());
	}

	universe = Universe::create(found, units);
	cache->set(key, universe);
	controller->_provision_universe = cache;

	return universe;
}

/**
 * @brief Reads from the bound store the sources the answer cites and the ledger never recorded.
 *
 * The answer's citations name their sources exactly; the ledger holds only
 * the units it observed in certain shapes.
 *
 * @param self     Orchestrator.
 * @param binding  The bound standard.
 * @param answer   Answer of the normative pass.
 * @param records  Map from a printed key to the records the ledger holds.
 * @return Map from a printed key to the records read from the store.
 */

static Map *cited_sources(MixedOrchestrator *self,
				    const StandardBinding *binding, const char *answer,
				    const Map *records)
{
	StandardStore *store = self->controller->standard_store;
	Map *found = Map::create();
	Set *known = Set::create();
	Strv *cited;

	if (!store)
		return found;

	for (size_t i = 0; i < records->len; i++)
		Set::add(known, sp_or(((const ProvisionRecord *)
					 records->entries[i].value)->source_id, ""));

	cited = Strv::unique(Re::findall_p("std-[0-9a-f]{32}", 0, answer));

	for (size_t i = 0; i < cited->len; i++) {
		StandardDocumentUnit *unit;
		Vec *derived;

		if (Set::has(known, cited->items[i]))
			continue;

		unit = store->resolve_source(binding->standard_id, binding->revision,
						     cited->items[i]);

		if (!unit) {
			if (sp_err_is(&Exception))
				sp_err_clear();

			continue;
		}

		derived = provision_identity_records_for_units(
			spv_list_of(1, unit->to_val()), NULL);

		if (!derived) {
			if (sp_err_is(&Exception))
				sp_err_clear();

			continue;
		}

		for (size_t j = 0; j < derived->len; j++) {
			const ProvisionRecord *item = static_cast<const ProvisionRecord*>(derived->items[j]);

			found->set(ProvisionIdentityKey::str(item->key), (void *)item);
		}
	}

	return found;
}

/**
 * @brief Builds the constraint packet.
 *
 * The cited provisions, closed over the structure the store records, each
 * with its applicability decided from deterministic facts: the request's
 * words, the project's declarations and the checks it binds.
 *
 * @param self     Orchestrator.
 * @param context  Context of the turn.
 * @param request  The task.
 * @param binding  The bound standard.
 * @param records  Map from a printed key to its record.
 * @param answer   Answer of the normative pass.
 * @return The packet; NULL with a pending error.
 */

static NormativeConstraintSet *packet_of(MixedOrchestrator *self,
						  AgentContext *context,
						  TaskRequest *request,
						  const StandardBinding *binding,
						  const Map *records, const char *answer)
{
	Universe *universe = universe_of(self, binding, records);
	Strv *retrieved = Strv::create();
	Set *known = Set::create();
	Vec *cited, *quoted, *bindings, *declarations, *cited_entries, *added_entries;
	Strv *problems;
	Map *declared = Map::create(), *bound = Map::create(), *decisions = Map::create();
	Coverage *coverage;
	sp_val *added = spv_list(), *cited_ids = spv_list();
	int64_t excluded = 0;

	for (size_t i = 0; i < records->len; i++)
		retrieved->push(normative_coverage_instance_of(static_cast<const ProvisionRecord*>(records->entries[i].value)));

	cited = normative_constraints_cited(records, answer);

	if (!cited)
		return NULL;

	for (size_t i = 0; i < cited->len; i++)
		Set::add(known, normative_coverage_instance_of(static_cast<const ProvisionRecord*>(cited->items[i])));

	quoted = normative_coverage_quoted(answer, universe);

	for (size_t i = 0; quoted && i < quoted->len; i++) {
		if (!Set::has(known, normative_coverage_instance_of(static_cast<const ProvisionRecord*>(quoted->items[i]))))
			cited->push(quoted->items[i]);
	}

	coverage = normative_coverage_close(cited, universe, retrieved);

	if (!coverage)
		return NULL;

	cited_entries = coverage->cited();
	added_entries = coverage->added();

	for (size_t i = 0; i < cited_entries->len; i++)
		spv_append(cited_ids, spv_str((static_cast<const CoverageEntry*>(cited_entries->items[i]))->instance()));

	for (size_t i = 0; i < added_entries->len; i++) {
		const CoverageEntry *item = static_cast<const CoverageEntry*>(added_entries->items[i]);

		spv_append(added, spv_dict_of(
			"instance", spv_str(item->instance()),
			"reason", spv_str(item->coverage_reason),
			"relation", spv_str(item->source_relation),
			"originating", spv_str(item->originating),
			"parent", spv_str(item->parent), NULL));
	}

	event(context, EVENT_TYPE_CONSTRAINT_COVERAGE_EXPANDED, spv_dict_of(
		"retrieved", spv_int((int64_t)retrieved->len), "cited", cited_ids, "added", added,
		"ungrouped", spv_from_strv(coverage->ungrouped),
		"complete", spv_bool(coverage->complete),
		"incomplete_reason", spv_str(coverage->incomplete_reason), NULL));

	if (normative_evidence_load(spv_truthy(context->normative_project)
					    ? context->normative_project : spv_dict(),
				    binding->standard_id, binding->revision,
				    sp_empty(context->normative_authority)
					    ? "projects.json" : context->normative_authority,
				    &bindings, &declarations, &problems) < 0)
		return NULL;

	for (size_t i = 0; i < declarations->len; i++) {
		const ApplicabilityDeclaration *item = static_cast<const ApplicabilityDeclaration*>(declarations->items[i]);
		Vec *found = universe->resolve(item->provision);

		if (!found || !found->len)
			problems->push(sp_fmt("normative_applicability: %s names no single "
						      "provision of the bound revision",
						      item->provision));

		for (size_t j = 0; found && j < found->len; j++) {
			const char *instance = normative_coverage_instance_of(static_cast<const ProvisionRecord*>(found->items[j]));
			struct normative_coverage_statement *statement =
				SP_NEW(struct normative_coverage_statement);
			Vec *list = static_cast<Vec*>(declared->get(instance));

			if (!list) {
				list = Vec::create();
				declared->set(instance, list);
			}

			statement->status = item->status;
			statement->reason = item->reason;
			statement->authority = item->authority;
			list->push(statement);
		}
	}

	self->bindings = bindings;
	self->bound_instances = Map::create();

	for (size_t i = 0; i < bindings->len; i++) {
		const ConstraintCheckBinding *item = static_cast<const ConstraintCheckBinding*>(bindings->items[i]);
		Set *instances = Set::create();
		Strv *members;

		for (size_t j = 0; j < item->provisions->len; j++) {
			const char *identity = item->provisions->items[j];
			Vec *found = universe->resolve(identity);

			if (!found || !found->len)
				problems->push(sp_fmt("normative_checks %s: %s names no single "
							      "provision of the bound revision",
							      item->binding_id, identity));

			for (size_t k = 0; found && k < found->len; k++)
				Set::add(instances, normative_coverage_instance_of(static_cast<const ProvisionRecord*>(found->items[k])));
		}

		self->bound_instances->set(item->binding_id, instances);
		members = Set::items(instances);

		for (size_t j = 0; j < members->len; j++) {
			Set *ids = static_cast<Set*>(bound->get(members->items[j]));

			if (!ids) {
				ids = Set::create();
				bound->set(members->items[j], ids);
			}

			Set::add(ids, item->binding_id);
		}

		event(context, EVENT_TYPE_NORMATIVE_CHECK_BINDING_LOADED, spv_dict_of(
			"binding_id", spv_str(item->binding_id),
			"provisions", spv_from_strv(item->provisions),
			"instances", spv_from_strv(instances->sorted()),
			"command", spv_str(item->command), "semantics", spv_str(item->semantics),
			"authority", spv_str(item->authority), "enabled", spv_bool(item->enabled),
			NULL));
	}

	if (problems->len)
		event(context, EVENT_TYPE_NORMATIVE_CHECK_BINDING_LOADED, spv_dict_of(
			"problems", spv_from_strv(Strv::slice(problems, 0, 20)), NULL));

	for (size_t i = 0; i < coverage->entries->len; i++) {
		const CoverageEntry *entry = static_cast<const CoverageEntry*>(coverage->entries->items[i]);
		Applicability *decision = normative_coverage_decide(entry, request->objective,
									   declared, bound);

		if (!decision)
			return NULL;

		decisions->set(entry->instance(), decision);
		event(context, EVENT_TYPE_CONSTRAINT_APPLICABILITY_DECIDED, spv_dict_of(
			"instance", spv_str(entry->instance()),
			"provision", spv_str(ProvisionIdentityKey::str(entry->record->key)),
			"origin", spv_str(entry->origin), "applicability", spv_str(decision->status),
			"basis", spv_str(decision->basis), "advisory", spv_str(decision->advisory),
			NULL));
	}

	for (size_t i = 0; i < decisions->len; i++) {
		const Applicability *decision = static_cast<const Applicability*>(decisions->entries[i].value);

		if (sp_streq(decision->status, NORMATIVE_COVERAGE_NOT_APPLICABLE))
			excluded++;
	}

	context->mixed_record->excluded = excluded;

	return normative_constraints_from_coverage(coverage, decisions, binding->standard_id,
						   binding->revision, request->objective,
						   NORMATIVE_CONSTRAINTS_CARRY_LIMIT);
}

/**
 * @brief Runs the frozen coding core from a brief.
 *
 * Only the implementation may reach the external capabilities its workspace
 * admits, and it never runs under the legacy write gate: the host's envelope
 * is its boundary, as for any implementation turn.
 *
 * @param self     Orchestrator.
 * @param context  Context of the turn.
 * @param request  The task.
 * @param turn     The turn's conversation.
 * @param text     The brief.
 * @param history  Earlier messages of the core, as [role, content] lists;
 *                 empty for the first brief.
 * @return The core's result; NULL with a pending error.
 */

static AgentResult *implement(MixedOrchestrator *self,
				      AgentContext *context,
				      TaskRequest *request, const Vec *turn,
				      const char *text, const sp_val *history)
{
	sp_val *implementation = spv_get(context->phase_contexts,
					 CONTEXT_SELECTION_MIXED_IMPLEMENTATION);
	const MixedRecord *record = context->mixed_record;
	ConversationMessage *message;
	AgentResult *result;
	Verdict *verdict;
	sp_val *pair, *changed = spv_list();

	event(context, EVENT_TYPE_IMPLEMENTATION_STARTED, spv_dict_of(
		"brief_chars", spv_int((int64_t)sp_cplen(text)),
		"repair", spv_bool(spv_len(history) > 0), NULL));

	if (!view_for(self, context, request->objective, true))
		return NULL;

	if (implementation) {
		context->coding_context = spv_str_or(spv_get(implementation, "coding_context"), "");
		context->coding_retrieval = spv_str_or(spv_get(implementation, "retrieval"), "");
	}

	context->capability_gateway = static_cast<Gateway*>(spv_as_ptr(spv_get(implementation, "gateway")));
	context->knowledge_door = static_cast<WorkspaceKnowledgeDoor*>(spv_as_ptr(spv_get(implementation, "knowledge_door")));

	if (toolset(self, context, CONTEXT_SELECTION_MIXED_IMPLEMENTATION, context->tools,
		    true) < 0)
		return NULL;

	event(context, EVENT_TYPE_CONTEXT_SELECTED, spv_dict_of(
		"phase", spv_str(CONTEXT_SELECTION_MIXED_IMPLEMENTATION),
		"id", spv_str("normative:constraint-set"),
		"type", spv_str("NORMATIVE_CONSTRAINT_SET"),
		"source", record && record->packet ? spv_str(record->packet->set_id) : NULL,
		"reason", spv_str("the compact constraint packet, as the brief carries it"),
		"chars", spv_int((int64_t)sp_cplen(text)),
		"workspace", spv_str(context->workspace_context
					     ? sp_or(context->workspace_context->workspace_id, "")
					     : ""),
		NULL));

	context->work_phase = NULL;
	context->conversation = turn_head(turn);

	SPV_LIST_FOREACH(history, pair) {
		message = ConversationMessage::of(spv_as_str(spv_at(pair, 0)), NULL,
						  TextBlock::create(spv_as_str(spv_at(pair, 1))), NULL);

		if (!message)
			return NULL;

		context->conversation->push(message);
	}

	message = ConversationMessage::of("user", NULL, TextBlock::create(text), NULL);

	if (!message)
		return NULL;

	context->conversation->push(message);
	result = AgentRuntime::run(self->controller->runtime, context, true);

	if (!result)
		return NULL;

	verdict = context->core_verdict;

	for (size_t i = 0; verdict && verdict->changed && i < verdict->changed->len && i < 20; i++)
		spv_append(changed, spv_str(verdict->changed->items[i]));

	event(context, EVENT_TYPE_IMPLEMENTATION_FINISHED, spv_dict_of(
		"terminal_reason", spv_str(runtime_terminal_reason_str(result->terminal_reason)),
		"implementation", verdict ? spv_str(verdict->state) : NULL,
		"changed", changed, NULL));

	return result;
}

/**
 * @brief What the project check provider's callbacks of one check need.
 */

struct check_scope {
	MixedOrchestrator *self;        /**< For the bound instances. */
	AgentContext *context;          /**< For the audit and the runner. */
	const NormativeConstraintSet *packet;
	const char *root;                       /**< Project root, for the fingerprint. */
};

/**
 * @brief Names the packet's constraints a project check binding covers.
 *
 * @param ctx      struct check_scope *.
 * @param binding  The binding.
 * @return Vector of Constraint *.
 */

static Vec *check_bound(void *ctx, const ConstraintCheckBinding *binding)
{
	struct check_scope *scope = static_cast<struct check_scope*>(ctx);
	Set *instances = static_cast<Set*>(scope->self->bound_instances->get(binding->binding_id));
	Vec *found = Vec::create();

	for (size_t i = 0; i < scope->packet->constraints->len; i++) {
		Constraint *constraint = static_cast<Constraint*>(scope->packet->constraints->items[i]);

		if (instances && Set::has(instances, constraint->instance_id))
			found->push(constraint);
	}

	return found;
}

/**
 * @brief Runs a bound project check through the turn's confined runner.
 *
 * @param ctx        struct check_scope *.
 * @param command    Command of the binding.
 * @param status     Receives the run outcome.
 * @param exit_code  Receives the exit code, or NULL.
 * @param output     Receives what the command printed.
 * @return 0; -1 with a pending error.
 */

static int check_runner(void *ctx, const char *command, const char **status, sp_val **exit_code,
			const char **output)
{
	struct check_scope *scope = static_cast<struct check_scope*>(ctx);
	AgentContext *context = scope->context;
	const char *outcome;

	*exit_code = NULL;
	*output = "";
	outcome = context->normative_check_runner(context->normative_check_runner_ctx, command,
						  exit_code, output);

	if (!outcome)
		return -1;

	*status = outcome;

	return 0;
}

/**
 * @brief Reads the source fingerprint of the project.
 *
 * @param ctx  struct check_scope *.
 * @return The fingerprint.
 */

static const char *check_fingerprint(void *ctx)
{
	struct check_scope *scope = static_cast<struct check_scope*>(ctx);

	return normative_constraints_source_fingerprint(scope->root);
}

/**
 * @brief Records a step of a project check as an event of the turn.
 *
 * @param ctx       struct check_scope *.
 * @param name      Event type, by its wire value.
 * @param metadata  Details.
 */

static void check_notice(void *ctx, const char *name, sp_val *metadata)
{
	struct check_scope *scope = static_cast<struct check_scope*>(ctx);
	enum event_type type;

	if (event_type_parse(name, &type))
		event(scope->context, type, metadata);
}

/**
 * @brief Asks for a second reading of a possible violation, kept as advice.
 *
 * It decides nothing: the same model confirms a false finding as readily as
 * a true one.
 *
 * @param context    Context of the turn.
 * @param packet     The packet.
 * @param candidate  The candidate finding.
 * @param files      Final files.
 * @return The candidate, with the second reading's word as its advisory.
 */

static CandidateFinding *advised(AgentContext *context,
					 const NormativeConstraintSet *packet,
					 CandidateFinding *candidate,
					 const Map *files)
{
	CandidateFinding *copy;
	Buf *claim;
	const char *verdict = "";
	sp_val *messages;

	if (!sp_streq(candidate->candidate, NORMATIVE_CONSTRAINTS_POSSIBLE_VIOLATION) ||
	    !candidate->facts || !candidate->facts->len)
		return candidate;

	claim = Buf::create();
	claim->add(candidate->interpretation);

	for (size_t i = 0; i < candidate->facts->len; i++) {
		const SourceFact *fact = static_cast<const SourceFact*>(candidate->facts->items[i]);

		claim->addf("\n%s:%s: %s", fact->path, spv_to_str(fact->line),
			    fact->excerpt);
	}

	messages = normative_constraints_confirmation_messages(
		packet->get(candidate->constraint_id), claim->str(),
		files);

	if (messages) {
		RawTurn *turn = context->backend->get_complete_messages(messages, spv_list(),
			MIXED_ORCHESTRATION_VERIFIER_MAX_TOKENS, NULL, NULL, NULL, NULL);

		if (turn) {
			sp_val *found = spv_get(normative_constraints_json_of(sp_or(turn->text, "")),
						"verdict");

			verdict = sp_upper(spv_truthy(found) ? spv_to_str(found) : "");
		}
	}

	if (sp_err_is(&Exception)) {
		sp_err_clear();
		verdict = "";
	}

	copy = SP_NEW(CandidateFinding);
	*copy = *candidate;
	copy->advisory = sp_streq(verdict, "CONFIRMED") || sp_streq(verdict, "REFUTED")
				 ? verdict : "NO_ANSWER";

	return copy;
}

/**
 * @brief Gives every constraint's status against the final files.
 *
 * @param self         Orchestrator.
 * @param context      Context of the turn.
 * @param packet       The packet.
 * @param root         Project root.
 * @param fingerprint  Receives the source fingerprint the files were read at.
 * @return Vector of ConstraintStatus *; NULL with a pending error.
 */

static Vec *check(MixedOrchestrator *self, AgentContext *context,
			    const NormativeConstraintSet *packet, const char *root,
			    const char **fingerprint)
{
	struct check_scope *scope = SP_NEW(struct check_scope);
	ProjectCheckProvider *checks;
	Map *files, *candidates, *by_constraint = Map::create();
	Vec *evidence, *more, *statuses;
	const char *answer = "";
	sp_val *messages;

	context->capability_gateway = NULL;
	context->knowledge_door = NULL;

	if (toolset(self, context, CONTEXT_SELECTION_MIXED_POSTCHECK, Vec::create(), false) < 0)
		return NULL;

	event(context, EVENT_TYPE_NORMATIVE_POSTCHECK_STARTED, spv_dict_of(
		"set_id", spv_str(packet->set_id),
		"constraints", spv_int((int64_t)packet->constraints->len), NULL));
	*fingerprint = normative_constraints_source_fingerprint(root);
	files = mixed_orchestration_final_files(root);

	if (!packet->constraints->len)
		return Vec::create();

	messages = normative_constraints_verifier_messages(packet, files);

	if (messages) {
		RawTurn *turn = context->backend->get_complete_messages(messages, spv_list(),
			MIXED_ORCHESTRATION_VERIFIER_MAX_TOKENS, NULL, NULL, NULL, NULL);

		if (turn)
			answer = sp_or(turn->text, "");
	}

	if (sp_err_is(&Exception)) {
		answer = sp_json_dumps(spv_dict_of(
			"constraints", spv_list(),
			"error", spv_str(sp_cpslice(sp_err_msg(), 0, 200)), NULL));
		sp_err_clear();
	}

	candidates = normative_constraints_read_candidates(packet, answer, files);

	if (!candidates)
		return NULL;

	for (size_t i = 0; i < candidates->len; i++)
		candidates->entries[i].value = advised(context, packet, static_cast<CandidateFinding*>(candidates->entries[i].value),
						       files);

	evidence = (SourcePredicateProvider::create())->evidence(packet,
						      files, *fingerprint);

	if (!evidence)
		return NULL;

	scope->self = self;
	scope->context = context;
	scope->packet = packet;
	scope->root = root;
	checks = ProjectCheckProvider::create(self->bindings ? self->bindings : Vec::create(),
					    check_bound, scope,
					    context->normative_check_runner ? check_runner : NULL,
					    scope, check_fingerprint, scope, check_notice, scope);
	more = checks->evidence(packet, files, *fingerprint);

	if (!more)
		return NULL;

	evidence->extend(more);
	context->mixed_record->check_runs->extend(checks->runs);
	statuses = normative_constraints_adjudicate(packet, candidates, files, evidence,
						    *fingerprint);

	if (!statuses)
		return NULL;

	for (size_t i = 0; i < evidence->len; i++) {
		NormativeEvidenceEvidence *item = static_cast<NormativeEvidenceEvidence*>(evidence->items[i]);
		Vec *list = static_cast<Vec*>(by_constraint->get(item->constraint_id));

		if (!list) {
			list = Vec::create();
			by_constraint->set(item->constraint_id, list);
		}

		list->push(item);
	}

	for (size_t i = 0; i < statuses->len; i++) {
		const ConstraintStatus *item = static_cast<const ConstraintStatus*>(statuses->items[i]);
		const Constraint *constraint = packet->get(
										   item->constraint_id);
		CandidateFinding *candidate = item->candidate;
		Vec *found = static_cast<Vec*>(by_constraint->get(item->constraint_id));
		sp_val *facts = spv_list(), *listed = spv_list();

		if (!candidate) {
			candidate = CandidateFinding::create();
			candidate->constraint_id = item->constraint_id;
		}

		if (sp_streq(item->status, NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT))
			event(context, EVENT_TYPE_NORMATIVE_EVIDENCE_CONFLICT, spv_dict_of(
				"set_id", spv_str(packet->set_id),
				"constraint", spv_str(item->constraint_id),
				"authority", spv_str(item->authority),
				"reason", spv_str(sp_cpslice(item->reason, 0, 400)), NULL));

		for (size_t j = 0; candidate->facts && j < candidate->facts->len && j < 5; j++)
			spv_append(facts, (static_cast<const SourceFact*>(candidate->facts->items[j]))->to_val());

		for (size_t j = 0; found && j < found->len; j++) {
			const NormativeEvidenceEvidence *piece = static_cast<const NormativeEvidenceEvidence*>(found->items[j]);

			spv_append(listed, spv_dict_of(
				"provider", spv_str(piece->provider), "kind", spv_str(piece->kind),
				"status", spv_str(piece->status), "decisive", spv_bool(piece->decisive),
				"fresh", spv_bool(sp_streq(piece->source_epoch, *fingerprint)),
				"reason", spv_str(sp_cpslice(piece->reason, 0, 200)), NULL));
		}

		event(context, EVENT_TYPE_NORMATIVE_CONSTRAINT_STATUS, spv_dict_of(
			"set_id", spv_str(packet->set_id), "constraint", spv_str(item->constraint_id),
			"provision", spv_str(constraint->provision),
			"instance_id", spv_str(constraint->instance_id),
			"applicability", spv_str(constraint->applicability),
			"status", spv_str(item->status), "authority", spv_str(item->authority),
			"candidate", spv_str(candidate->candidate),
			"advisory", spv_str(candidate->advisory),
			"interpretation", spv_str(sp_cpslice(candidate->interpretation, 0, 300)),
			"candidate_facts", facts, "ungrounded_quotes", spv_int(candidate->ungrounded),
			"evidence", listed, NULL));
	}

	return statuses;
}

/**
 * @brief Records one check of the final source on the record.
 *
 * @param record       The record.
 * @param statuses     What the check found.
 * @param fingerprint  Source fingerprint it read.
 */

static void record_check(MixedRecord *record, Vec *statuses,
			 const char *fingerprint)
{
	struct mixed_record_check *entry = SP_NEW(struct mixed_record_check);

	entry->statuses = statuses;
	entry->fingerprint = fingerprint;
	record->statuses = statuses;
	record->checks->push(entry);
}

/**
 * @brief Writes the brief that asks the core to repair established violations.
 *
 * @param packet    The packet.
 * @param violated  Vector of ConstraintStatus *.
 * @param binding   The bound standard.
 * @return The brief.
 */

static char *repair_brief(const NormativeConstraintSet *packet,
			  const Vec *violated, const StandardBinding *binding)
{
	static const char *const names[] = { "items", "set_id", "standard", "revision", NULL };
	Strv *items = Strv::create();
	const char *values[4];

	for (size_t i = 0; i < violated->len; i++) {
		const ConstraintStatus *item = static_cast<const ConstraintStatus*>(violated->items[i]);
		const Constraint *constraint = packet->get(
										   item->constraint_id);

		items->push(sp_fmt("%s [%s, %s] %s\n   Contradiction: %s", item->constraint_id,
					   constraint->provision, constraint->modality,
					   constraint->requirement, item->reason));
	}

	values[0] = sp_join("\n", items);
	values[1] = packet->set_id;
	values[2] = binding->standard_id;
	values[3] = binding->revision;

	return fill(MIXED_ORCHESTRATION_REPAIR, names, values);
}

/**
 * @brief Runs a mixed turn: normative pass, implementation, check, at most one repair.
 *
 * The context's backend is metered for the duration and the record is left
 * on the context. The final answer is headed by the verdict and qualified by
 * the normative status; a check of an earlier tree is never carried forward.
 *
 * @param request  The task: objective and project scope.
 * @param context  Context of the turn, already bound to a standard.
 * @return The task result, completed or blocked when completion was deferred,
 *         with the warning "mixed:<verdict>"; NULL with a pending error when a
 *         pass fails.
 */

TaskResult *MixedOrchestrator::run(TaskRequest *request,
					   AgentContext *context)
{
	static const char *const objective_name[] = { "objective", NULL };
	const char *objective_value[1];
	StandardBinding *binding = StandardBinding::from_val(context->standard_binding);
	MixedRecord *record = MixedRecord::create();
	AgentContext *normative;
	AgentResult *prepass, *result;
	NormativeConstraintSet *packet;
	Vec *turn, *violated;
	Map *records;
	const StandardAnswerPolicy *policy;
	struct metered *metered;
	Strv *provisions, *instances, *unresolved;
	const char *root, *question, *why, *brief, *before, *checked, *now, *answer;
	Verdict *verdict;
	sp_val *instance_list, *provision_list, *unresolved_list;

	if (!binding)
		return NULL;

	root = sp_path_realpath(Strv::at(request->project_scope, 0));

	if (!root)
		return NULL;

	turn = context->conversation->copy();
	metered = metered_new(context->backend, record->tokens);
	context->backend = &metered->face;
	context->mixed_record = record;

	/* 1. The normative pass: the established runtime, read-only. */

	event(context, EVENT_TYPE_NORMATIVE_PREPASS_STARTED, spv_dict_of(
		"standard_id", spv_str(binding->standard_id),
		"revision", spv_str(binding->revision), NULL));
	objective_value[0] = sp_or(request->objective, "");
	question = fill(MIXED_ORCHESTRATION_PREPASS, objective_name, objective_value);
	normative = normative_context(this, context, question, turn);

	if (!normative)
		return NULL;

	prepass = AgentRuntime::run(this->controller->runtime, normative, true);

	if (!prepass)
		return NULL;

	spv_set_str(record->tokens, "prepass_status", terminal_status_str(prepass->terminal_status));
	policy = normative->standard_policy;
	records = Map::create();

	if (policy && policy->claim_evidence && policy->claim_evidence->provisions)
		records = policy->claim_evidence->provisions->records();

	answer = sp_or(prepass->final_response, "");
	records->update(cited_sources(this, binding, answer, records));
	record->packet = packet_of(this, context, request, binding, records, answer);

	if (!record->packet)
		return NULL;

	record->prepass = mixed_orchestration_prepass_outcome(normative, prepass, record->packet,
							      &why);

	if (!sp_empty(why) && !record->packet->constraints->len) {
		packet = SP_NEW(NormativeConstraintSet);
		*packet = *record->packet;
		packet->coverage_reason = why;
		record->packet = packet;
	}

	packet = record->packet;

	if (sp_streq(record->prepass, MIXED_ORCHESTRATION_PREPASS_FAILED))
		event(context, EVENT_TYPE_NORMATIVE_PREPASS_FAILED, spv_dict_of(
			"reason", spv_str(why),
			"terminal_reason", spv_str(runtime_terminal_reason_str(prepass->terminal_reason)),
			"finalization_retries",
			spv_int(normative->finalization ? normative->finalization->retries : 0), NULL));

	brief = normative_constraints_brief(packet);

	if (!brief)
		return NULL;

	spv_set_int(record->tokens, "packet_chars", (int64_t)sp_cplen(brief));
	provisions = Strv::create();
	instances = Strv::create();
	unresolved = Strv::create();

	for (size_t i = 0; i < packet->constraints->len; i++) {
		const Constraint *item = static_cast<const Constraint*>(packet->constraints->items[i]);

		provisions->push(item->provision);
		instances->push(item->instance_id);

		if (!item->resolved)
			unresolved->push(item->constraint_id);
	}

	provision_list = spv_from_strv(provisions);
	instance_list = spv_from_strv(instances);
	unresolved_list = spv_from_strv(unresolved);
	event(context, EVENT_TYPE_NORMATIVE_CONSTRAINT_SET_CREATED, spv_dict_of(
		"set_id", spv_str(packet->set_id),
		"constraints", spv_int((int64_t)packet->constraints->len),
		"prepass", spv_str(record->prepass), "provisions", provision_list,
		"instance_ids", instance_list, "unresolved", unresolved_list,
		"coverage_complete", spv_bool(packet->coverage_complete),
		"coverage_reason", spv_str(packet->coverage_reason), NULL));

	/* 2. The frozen coding core, from the brief alone. */

	metered->phase = "implementation";
	context->core_evidence = NULL;
	result = implement(this, context, request, turn, brief, spv_list());

	if (!result)
		return NULL;

	before = normative_constraints_source_fingerprint(root);

	/* 3. The check of the final source. */

	metered->phase = "postcheck";
	record->statuses = check(this, context, packet, root, &checked);

	if (!record->statuses)
		return NULL;

	record_check(record, record->statuses, checked);

	/*
	 * Only a contradiction the source itself shows earns the one repair: a
	 * model's finding, an ambiguity or a MAY is reported, never acted on.
	 */

	violated = normative_constraints_repairable(packet, record->statuses);

	if (!violated)
		return NULL;

	if (violated->len) {
		Vec *statuses;
		sp_val *ids = spv_list(), *history;

		record->repaired = true;

		for (size_t i = 0; i < violated->len; i++)
			spv_append(ids, spv_str(((const ConstraintStatus *)
						 violated->items[i])->constraint_id));

		event(context, EVENT_TYPE_REPAIR_STARTED, spv_dict_of(
			"set_id", spv_str(packet->set_id), "violated", ids, NULL));
		metered->phase = "repair";
		history = spv_list_of(2, spv_list_of(2, spv_str("user"), spv_str(brief)),
				      spv_list_of(2, spv_str("assistant"),
						  spv_str(sp_or(result->final_response, ""))));
		result = implement(this, context, request, turn,
				   repair_brief(packet, violated, binding), history);

		if (!result)
			return NULL;

		metered->phase = "postcheck-after-repair";
		statuses = check(this, context, packet, root, &checked);

		if (!statuses)
			return NULL;

		record_check(record, statuses, checked);
	}

	/* The verdict, on the final source only: a check of an earlier tree is stale. */

	verdict = context->core_verdict;
	record->implementation = verdict ? verdict->state : "NO_CHANGE";
	record->normative = normative_constraints_normative_status(packet, record->statuses);
	now = normative_constraints_source_fingerprint(root);

	if (!sp_streq(checked, now))
		record->normative = NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED;

	record->verdict = normative_constraints_composite(record->implementation,
							  record->normative);
	record->report = normative_constraints_coverage_report(packet, record->statuses,
							       record->excluded);
	event(context, EVENT_TYPE_FINAL_MIXED_VERDICT, spv_dict_of(
		"set_id", spv_str(packet->set_id), "verdict", spv_str(record->verdict),
		"implementation", spv_str(record->implementation),
		"normative", spv_str(record->normative), "repaired", spv_bool(record->repaired),
		"source_changed_by_check", spv_bool(!sp_streq(before, checked)),
		"report", record->report, NULL));

	result->final_response = MixedOrchestrator::render(record, binding,
							   sp_or(result->final_response, ""));
	context->backend = metered->inner;
	result = recording_mixin_complete(this->controller->runtime, context, result);

	if (!result)
		return NULL;

	return TaskController::result(request,
				      result->completion_deferred ? TASK_STATUS_BLOCKED
								  : TASK_STATUS_COMPLETED,
				      result, NULL, NULL, NULL,
				      Strv::of(sp_cat("mixed:", record->verdict, NULL), NULL));
}

/**
 * @brief Reads a field of the coverage report as text.
 *
 * @param report  The report.
 * @param key     Field.
 * @return Its text form.
 */

static const char *field_of(const sp_val *report, const char *key)
{
	return spv_to_str(spv_get(report, key));
}

/**
 * @brief Writes the final answer of a mixed turn.
 *
 * A verdict line, the coverage and the requirement counts, one line per
 * constraint with its status, reason and up to two source locations, the two
 * dimensions of the verdict, then the implementation's own answer qualified
 * by the normative status.
 *
 * @param record   What the orchestration did.
 * @param binding  The bound standard.
 * @param answer   Final answer of the implementation.
 * @return The answer to give.
 */

char *MixedOrchestrator::render(const MixedRecord *record,
				const StandardBinding *binding, const char *answer)
{
	const NormativeConstraintSet *packet = record->packet;
	const sp_val *report = record->report;
	Strv *lines = Strv::create();
	Map *by_id = Map::create();

	if (!spv_truthy(report))
		report = normative_constraints_coverage_report(packet, record->statuses,
							       record->excluded);

	lines->push(sp_fmt("**MIXED VERDICT: %s** — %s %s, constraint set %s (%zu "
				   "constraint(s); compliance is judged against these only).",
				   record->verdict, binding->standard_id, binding->revision,
				   packet->set_id, packet->constraints->len));
	lines->push(sp_fmt("Coverage: %s — %s cited, %s added by the document's "
				   "structure, %s excluded as not applicable%s.",
				   field_of(report, "coverage"), field_of(report, "cited"),
				   field_of(report, "closure_added"),
				   field_of(report, "not_applicable_excluded"),
				   sp_empty(packet->coverage_reason)
					   ? "" : sp_fmt(" (%s)", packet->coverage_reason)));
	lines->push(sp_fmt("Required: %s — applicable %s (satisfied %s, violated %s, not "
				   "demonstrated %s), applicability unresolved %s, evidence "
				   "conflicts %s.",
				   field_of(report, "required"),
				   field_of(report, "required_applicable"),
				   field_of(report, "satisfied"), field_of(report, "violated"),
				   field_of(report, "not_demonstrated"),
				   field_of(report, "unresolved_applicability"),
				   field_of(report, "conflicts")));

	for (size_t i = 0; record->statuses && i < record->statuses->len; i++) {
		const ConstraintStatus *status = static_cast<const ConstraintStatus*>(record->statuses->items[i]);

		by_id->set(status->constraint_id, (void *)status);
	}

	for (size_t i = 0; i < packet->constraints->len; i++) {
		const Constraint *item = static_cast<const Constraint*>(packet->constraints->items[i]);
		const ConstraintStatus *status = static_cast<const ConstraintStatus*>(by_id->get(item->constraint_id));
		Strv *where = Strv::create();
		Buf *line = Buf::create();
		sp_val *located;

		if (status) {
			SPV_LIST_FOREACH(status->evidence, located) {
				if (where->len == 2)
					break;

				where->push(sp_fmt("%s:%s", spv_to_str(spv_at(located, 0)),
							   spv_to_str(spv_at(located, 1))));
			}
		}

		line->addf("- %s %s (%s", item->constraint_id, item->provision,
			    item->modality);

		if (!sp_empty(item->condition))
			line->addf(", %s", item->condition);

		line->addf("; applicability %s", item->applicability);

		if (sp_streq(item->origin, "CLOSURE"))
			line->addf("; added: %s", item->source_relation);

		line->addf("): %s",
			    status ? status->status : NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED);

		if (status && !sp_empty(status->reason))
			line->addf(" — %s", status->reason);

		if (where->len)
			line->addf(" [%s]", sp_join(", ", where));

		lines->push(line->str());
	}

	lines->push(sp_fmt("Implementation evidence: %s. Normative: %s.%s",
				   record->implementation, record->normative,
				   record->repaired ? " One repair cycle ran." : ""));

	return sp_cat(sp_join("\n", lines), "\n\n",
		      normative_constraints_qualify(answer, record->normative), NULL);
}

/**
 * @brief Reads the final text of every file the change touched.
 *
 * Tracked changes against HEAD and new untracked files, as the working tree
 * holds them now. Generated paths, files over
 * MIXED_ORCHESTRATION_MAX_FILE_BYTES, files that are not UTF-8 and files that
 * cannot be read are left out, as is everything when git cannot be run.
 *
 * @param root  Project root, a git working tree.
 * @return Map from a path relative to root to its content (const char *), each
 *         path once, in the order git lists them.
 */

Map *mixed_orchestration_final_files(const char *root)
{
	Strv *names = Strv::create();
	Map *files = Map::create();
	Strv *commands[2];

	commands[0] = Strv::of("git", "-C", root, "diff", "--name-only", "HEAD", NULL);
	commands[1] = Strv::of("git", "-C", root, "ls-files", "-o", "--exclude-standard", NULL);

	for (size_t i = 0; i < SP_ARRAY_LEN(commands); i++) {
		struct sp_proc_opts opts = { 0 };
		struct sp_proc_result *done;
		Strv *lines;

		opts.capture_output = true;
		opts.text = true;
		opts.timeout = 60;
		done = sp_proc_run(commands[i], &opts);

		/* A git that cannot run, times out or prints undecodable names gives nothing. */

		if (!done || done->timed_out) {
			if (sp_err_is(&Exception))
				sp_err_clear();

			continue;
		}

		lines = sp_splitlines(done->out, false);

		for (size_t j = 0; j < lines->len; j++) {
			if (!sp_empty(sp_strip(lines->items[j])))
				names->push(lines->items[j]);
		}
	}

	names = Strv::unique(names);

	for (size_t i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		const char *path, *text;
		int64_t size;

		if (Verdict::generated_path(name))
			continue;

		path = sp_path_join(root, name, NULL);

		if (!sp_fs_is_file(path))
			continue;

		size = sp_fs_getsize(path);

		if (size < 0 || sp_err()) {
			sp_err_clear();
			continue;
		}

		if (size > MIXED_ORCHESTRATION_MAX_FILE_BYTES)
			continue;

		text = sp_fs_read_text(path);

		if (!text) {
			sp_err_clear();
			continue;
		}

		files->set(name, (void *)text);
	}

	return files;
}
