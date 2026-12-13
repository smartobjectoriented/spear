/* SPDX-License-Identifier: Apache-2.0 */
/*
 * How an agent turn ends: its tool window closing, and the result it hands back.
 *
 * Where a turn is with its tools: INVESTIGATING, the tools offered may run;
 * FINALIZING, none is offered and the model is told so, because a closed
 * window nobody announced was answered with tool calls written out as text;
 * DONE or FAILED, the turn has its answer or has said plainly that it has none.
 */

#include <client/completion/agent_finalization.h>

#include <client/agent/integration/agent_model_turn.h>
#include <client/agent/integration/agent_notes.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/evidence/agent_verification.h>
#include <client/evidence/conformance_guard.h>
#include <client/evidence/line_references.h>
#include <client/evidence/project_build.h>
#include <client/harness/tool_router.h>
#include <client/models/model_backend.h>
#include <client/normative/requirement_set.h>
#include <client/standard/standard_answer_policy.h>
#include <client/task/task_contract_integration.h>
#include <client/task/work_order.h>
#include <client/task/work_phase.h>

/**
 * @brief Words what a turn that did work and said nothing hands back.
 *
 * One wording, used by the loop's own fallback and by the exit-point
 * guarantee behind it, so the two cannot drift apart.
 *
 * @param tool_log  The turn's tool log; its last three entries are quoted.
 * @return The note.
 */

char *agent_finalization_no_conclusion_note(const struct sp_strv *tool_log)
{
	size_t n = tool_log ? tool_log->len : 0;
	struct sp_strv *tail = sp_strv_slice(tool_log ? tool_log : sp_strv_new(), -3, SP_END);

	return sp_cat("I stopped after ", sp_int_str((int64_t)n), " tool call(s) without "
		      "reaching a conclusion. What was observed:\n\n",
		      sp_cpslice(sp_join("\n\n", tail), 0, 1500),
		      "\n\nTell me which part to dig into, or narrow the request.", NULL);
}

/**
 * @brief Allocates a window that is investigating, with no reason and no retry.
 *
 * @return The window.
 */

struct finalization *finalization_new(void)
{
	struct finalization *self = SP_NEW(struct finalization);

	self->state = AGENT_FINALIZATION_INVESTIGATING;
	self->reason = "";
	self->retries = 0;

	return self;
}

/**
 * @brief Words what a turn hands back when it never produced an answer.
 *
 * @param context  The turn; a standard-bound one is named as a normative answer.
 * @return The note.
 */

char *agent_finalization_finalization_failed_note(const struct agent_context *context)
{
	const char *subject = spv_truthy(context->standard_binding) ? "NORMATIVE ANSWER" : "ANSWER";

	return sp_fmt("%s NOT COMPLETED: with no tool available, the model kept "
		      "writing tool calls instead of an answer, after being told once more "
		      "that none could run. Nothing it wrote was executed, and nothing it "
		      "wrote is presented as an answer.", subject);
}

/**
 * @brief Reports a harness event to the turn's observer, when it has one.
 *
 * @param context   The turn.
 * @param kind      The event's kind.
 * @param metadata  The event's metadata, a dict.
 */

static void notice(struct agent_context *context, const char *kind, const sp_val *metadata)
{
	if (context->observer && context->observer->notice)
		context->observer->notice(context->observer->self, kind, metadata);
}

/**
 * @brief Appends one message of a single block to the turn's conversation.
 *
 * @param context      The turn.
 * @param role         "user" or "assistant".
 * @param authored_by  "harness", or NULL for the operator.
 * @param block        The content block.
 * @return 0, or -1 with a pending error when the message is not valid.
 */

static int append_message(struct agent_context *context, const char *role,
			  const char *authored_by, void *block)
{
	struct conversation_message *message = conversation_message_of(role, authored_by, block,
								       NULL);

	if (!message)
		return -1;

	sp_vec_push(context->conversation, message);

	return 0;
}

/**
 * @brief Runs one policy-issued evidence call and hands the result back.
 *
 * Appended to the conversation the way any tool result is, so the model
 * resumes from a turn that looks exactly like one it made itself. The model
 * is not told this happened; the user is, through the observer.
 *
 * @param self      The runtime.
 * @param context   The turn.
 * @param policy    The standard answer policy that issued the call.
 * @param injected  The call to make.
 * @param cache     The turn's execution cache.
 * @param tool_log  The turn's tool log, which numbers the call.
 * @return true when the call ran and its result was appended; false when the
 *         tool executor failed, which is reported to the observer and not
 *         left pending. Test sp_err() for a failure of the policy or the trace.
 */

bool finalization_mixin_inject_evidence_call(struct agent_runtime *self,
					     struct agent_context *context,
					     struct standard_answer_policy *policy,
					     const struct injection *injected, sp_val *cache,
					     const struct sp_strv *tool_log)
{
	char *call_id = sp_fmt("policy-%s-%zu", sp_lower(injected->origin),
			       tool_log ? tool_log->len : 0);
	struct tool_result_envelope *envelope;
	struct trace_fields fields = { 0 };

	envelope = context->tool_executor(context->tool_executor_ctx, context, call_id,
					  injected->tool, spv_copy(injected->arguments), cache);

	if (!envelope) {
		if (!sp_err_is(&Exception))
			return false;

		notice(context, "standard_policy_call_failed",
		       spv_dict_of("tool_name", spv_str(injected->tool), "error_summary",
				   spv_str(sp_cpslice(sp_err_msg(), 0, 240)), NULL));
		sp_err_clear();

		return false;
	}

	standard_answer_policy_observe_tool_result(policy, injected->tool, envelope->model_content,
						   injected->origin, envelope->text);
	SP_PROPAGATE(false);

	if (append_message(context, "assistant", NULL,
			   tool_use_block_new(call_id, injected->tool,
					      spv_copy(injected->arguments))) < 0)
		return false;

	if (append_message(context, "user", NULL,
			   tool_result_block_new(call_id, envelope->model_content,
						 !envelope->success)) < 0)
		return false;

	fields.session_id = agent_context_session_id(context);
	fields.status = EVENT_STATUS_OK;
	fields.metadata = spv_dict_of("component", spv_str("standard_answer_policy"), "origin",
				      spv_str(injected->origin), "tool_name",
				      spv_str(injected->tool), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_TOOL_CALL_FINISHED,
			   agent_context_task_id(context), &fields);

	/*
	 * The model is not told this happened: that is the design. The user
	 * is: the answer about to be given cited the standard having consulted
	 * nothing, and whether the citation that finally appears is grounded or
	 * invented is the one thing a reader of the transcript cannot otherwise
	 * tell.
	 */

	notice(context, "standard_evidence_injected",
	       spv_dict_of("tool_name", spv_str(injected->tool), "origin",
			   spv_str(injected->origin), NULL));

	return true;
}

/**
 * @brief Emits a normative trace event, on a standard-bound turn only.
 *
 * @param self        The runtime.
 * @param context     The turn.
 * @param event_type  The event to emit, with the status "detected".
 * @param metadata    The event's metadata, a dict.
 */

void finalization_mixin_normative_event(struct agent_runtime *self, struct agent_context *context,
					enum event_type event_type, const sp_val *metadata)
{
	struct trace_fields fields = { 0 };

	if (!spv_truthy(context->standard_binding))
		return;

	fields.status = EVENT_STATUS_DETECTED;
	fields.metadata = metadata ? spv_copy(metadata) : spv_dict();
	trace_emitter_emit(context->trace, event_type, agent_context_task_id(context), &fields);
}

/**
 * @brief Closes the tool window, and says so when it closes.
 *
 * Does nothing when the window is already closed. Leaves a pending error
 * when the announcement could not be added to the conversation.
 *
 * @param self      The runtime.
 * @param context   The turn.
 * @param reason    Why the window closes.
 * @param announce  Whether the model is told that no further tool is available.
 */

void finalization_mixin_enter_finalizing(struct agent_runtime *self, struct agent_context *context,
					 const char *reason, bool announce)
{
	struct finalization *window = context->finalization;

	if (sp_streq(window->state, AGENT_FINALIZATION_FINALIZING))
		return;

	window->state = AGENT_FINALIZATION_FINALIZING;
	window->reason = reason;

	if (announce &&
	    append_message(context, "user", "harness",
			   text_block_new(AGENT_FINALIZATION_FINALIZATION_DEMAND)) < 0)
		return;

	finalization_mixin_normative_event(self, context, EVENT_TYPE_NORMATIVE_FINALIZATION_STARTED,
					   spv_dict_of("reason", spv_str(reason), NULL));
}

/**
 * @brief Asks for the one more answer a finalizing turn may have.
 *
 * The reply that wrote a tool call stays in the conversation as text (it was
 * never a call, so it gets no result) and the next request offers no tool
 * either.
 *
 * @param self     The runtime.
 * @param context  The turn.
 * @param turn     The reply that wrote a tool call.
 * @return The new turn; NULL once the retry is spent, or with a pending error
 *         when the model call failed.
 */

static struct model_turn *retry_finalization(struct agent_runtime *self,
					     struct agent_context *context,
					     struct model_turn *turn)
{
	struct finalization *window = context->finalization;
	struct model_turn_mixin_complete_model_turn_opts opts = { 0 };
	struct runtime_observer_activity *activity;
	struct trace_fields fields = { 0 };
	struct model_turn *retried;

	if (window->retries >= AGENT_FINALIZATION_FINALIZATION_RETRY_LIMIT)
		return NULL;

	window->retries++;

	if (!sp_empty(sp_strip(turn->text)) &&
	    append_message(context, "assistant", NULL, text_block_new(turn->text)) < 0)
		return NULL;

	if (append_message(context, "user", "harness",
			   text_block_new(AGENT_FINALIZATION_FINALIZATION_RETRY)) < 0)
		return NULL;

	fields.status = EVENT_STATUS_DETECTED;
	fields.metadata = spv_dict_of("reason", spv_str("tool_call_while_finalizing"), "retry",
				      spv_int(window->retries), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_RETRY, agent_context_task_id(context),
			   &fields);
	finalization_mixin_normative_event(
		self, context, EVENT_TYPE_NORMATIVE_FINALIZATION_RETRY,
		spv_dict_of("retry", spv_int(window->retries), "structured_calls",
			    spv_int((int64_t)(turn->tool_calls ? turn->tool_calls->len : 0)),
			    "written_call", spv_bool(model_backend_textual_tool_call(turn->text)),
			    NULL));

	activity = context->observer->model_activity(context->observer->self,
						     "Concluding\xE2\x80\xA6");

	if (!activity)
		return NULL;

	opts.on_token = activity->tick;
	opts.on_token_ctx = activity->tick_ctx;
	retried = model_turn_mixin_complete_with_retry(self, context, false, &opts);
	context->observer->model_activity_end(context->observer->self, activity);

	return retried;
}

/**
 * @brief Returns the turn's answer once the window is closed.
 *
 * A turn that wrote a tool call instead of answering is asked once more, with
 * no tool offered. A second tool call marks the window as failed.
 *
 * @param self     The runtime.
 * @param context  The turn.
 * @param turn     The model's reply to the closed window; may be NULL.
 * @return turn itself, the retried turn, or NULL when no answer was obtained.
 *         Test sp_err() to tell a failed model call from that.
 */

struct model_turn *finalization_mixin_finalized(struct agent_runtime *self,
						struct agent_context *context,
						struct model_turn *turn)
{
	while (turn && ((turn->tool_calls && turn->tool_calls->len) ||
			model_backend_textual_tool_call(turn->text))) {
		turn = retry_finalization(self, context, turn);

		if (!turn && sp_err())
			return NULL;
	}

	if (!turn) {
		context->finalization->state = AGENT_FINALIZATION_FAILED;
		context->finalization->reason = "a tool call written instead of an answer, twice";
	}

	return turn;
}

/**
 * @brief Asks the model one tool-less question, for the normative repair path.
 *
 * Deliberately the narrowest call the runtime can make: no tools, one
 * message, the composed system context the turn already had. A repair that
 * could reach a tool would be a second turn, which is the constraint the
 * repair contract is built on.
 *
 * @param self     The runtime.
 * @param context  The turn.
 * @param text     The question.
 * @return The model's text; "" when the call failed, reached for a tool or
 *         ran out of tokens. NULL only with a pending interrupt.
 */

const char *finalization_mixin_repair_ask(struct agent_runtime *self,
					  struct agent_context *context, const char *text)
{
	struct model_turn_mixin_complete_model_turn_opts opts = { 0 };
	struct conversation_message *message;
	struct sp_vec *conversation;
	struct model_turn *turn;

	message = conversation_message_of("user", NULL, text_block_new(text), NULL);

	if (message) {
		conversation = sp_vec_new();
		sp_vec_push(conversation, message);
		opts.conversation = conversation;
		opts.grace = true;
		opts.purpose = "normative_repair";
		turn = model_turn_mixin_complete_model_turn(self, context, false, &opts);
	} else {
		turn = NULL;
	}

	/* A failed repair withholds, exactly as before. */

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();

		return "";
	}

	if (!turn)
		return "";

	/*
	 * A draft that reached for a tool, or ran out of tokens, stops where the
	 * call or the limit began: what is left is a fragment, not a repair.
	 */

	if ((turn->tool_calls && turn->tool_calls->len) ||
	    model_backend_textual_tool_call(turn->text) ||
	    turn->stop_reason == STOP_REASON_MAX_TOKENS)
		return "";

	return sp_or(turn->text, "");
}

/**
 * @brief Gives the failure kind a terminal reason stands for.
 *
 * @param reason  Why the turn ended.
 * @param kind    Receives the failure kind.
 * @return false for a reason that is no failure.
 */

static bool failure_kind_for(enum runtime_terminal_reason reason, enum failure_kind *kind)
{
	switch (reason) {
	case RUNTIME_TERMINAL_REASON_MODEL_FAILURE:
		*kind = FAILURE_KIND_MODEL_ERROR;
		return true;
	case RUNTIME_TERMINAL_REASON_INVALID_TURN:
		*kind = FAILURE_KIND_INVALID_MODEL_TURN;
		return true;
	case RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED:
	case RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED:
		*kind = FAILURE_KIND_BUDGET_EXHAUSTED;
		return true;
	case RUNTIME_TERMINAL_REASON_INTERRUPTED:
		*kind = FAILURE_KIND_INTERRUPTED;
		return true;
	case RUNTIME_TERMINAL_REASON_STALLED:
		*kind = FAILURE_KIND_STALLED;
		return true;
	case RUNTIME_TERMINAL_REASON_RUNTIME_FAILURE:
		*kind = FAILURE_KIND_RUNTIME_ERROR;
		return true;
	default:
		return false;
	}
}

/**
 * @brief Copies the entries of a dict whose key is one of those given.
 *
 * @param into  The dict to extend.
 * @param from  The dict to read; NULL reads as empty.
 * @param keys  The keys kept, ended by NULL.
 */

static void copy_keys(sp_val *into, const sp_val *from, const char *const *keys)
{
	const char *key;
	sp_val *value;
	size_t i;

	SPV_DICT_FOREACH(from, key, value) {
		for (i = 0; keys[i]; i++) {
			if (sp_streq(key, keys[i])) {
				spv_set(into, key, value);
				break;
			}
		}
	}
}

/**
 * @brief Runs the lifecycle's last two moves and adds what it owes the reader.
 *
 * A plan item that nothing validated is reported rather than enforced, and a
 * turn that inherited requirements owes a line per requirement, because
 * silence reads exactly like success.
 *
 * @param context   The turn.
 * @param phase     The engaged lifecycle ledger.
 * @param response  The answer so far.
 * @return The answer with the lifecycle's notes; NULL with a pending error.
 */

static const char *review_phase(struct agent_context *context, struct work_phase_ledger *phase,
				const char *response)
{
	static const char *const phase_keys[] = { "phase", "first_write_phase", "writes",
						  "write_refusals", "syntheses_forced", NULL };
	struct trace_fields fields = { 0 };
	const struct gap_item *item;
	struct sp_vec *unresolved;
	struct sp_buf *lines;
	const char *matrix;
	sp_val *metadata;
	size_t i;

	work_phase_ledger_begin_review(phase);
	unresolved = work_phase_ledger_unresolved_items(phase);

	if (unresolved && unresolved->len) {
		lines = sp_buf_new();

		for (i = 0; i < unresolved->len; i++) {
			item = static_cast<const struct gap_item*>(unresolved->items[i]);
			sp_buf_addf(lines, "%s- %s", i ? "\n" : "", item->requirement);
		}

		response = sp_cat(response, "\n\nPLANNED, NOT VALIDATED \xE2\x80\x94 no validation "
			      "action this turn claims to cover:\n", sp_buf_str(lines), NULL);
	}

	matrix = agent_verification_requirement_matrix_note(phase, response);

	if (!matrix)
		return NULL;

	response = sp_cat(response, matrix, NULL);

	metadata = spv_dict_of("component", spv_str("work_phase"), NULL);
	copy_keys(metadata, work_phase_ledger_to_val(phase), phase_keys);
	spv_set_int(metadata, "plan_items", (int64_t)(phase->items ? phase->items->len : 0));
	spv_set_int(metadata, "rejected_items",
		    (int64_t)(phase->rejected ? phase->rejected->len : 0));
	spv_set_int(metadata, "replans", (int64_t)(phase->replans ? phase->replans->len : 0));
	spv_set_int(metadata, "unresolved_items", (int64_t)(unresolved ? unresolved->len : 0));
	spv_set_int(metadata, "requirements_carried",
		    phase->requirements ? (int64_t)requirement_set_len(phase->requirements) : 0);
	spv_set_int(metadata, "requirements_open",
		    phase->requirements
			    ? (int64_t)requirement_set_open_items(phase->requirements)->len : 0);

	fields.session_id = agent_context_session_id(context);
	fields.status = EVENT_STATUS_OK;
	fields.metadata = metadata;
	trace_emitter_emit(context->trace, EVENT_TYPE_TOOL_CALL_FINISHED,
			   agent_context_task_id(context), &fields);
	work_phase_ledger_finish(phase);

	return response;
}

/**
 * @brief Lets the standard answer policy finalize the answer, and traces it.
 *
 * The deterministic normative boundary, on the way out and on every return
 * path: an answer the evidence does not support must not reach history.
 *
 * @param context   The turn.
 * @param policy    The turn's standard answer policy.
 * @param reason    Why the turn ended.
 * @param response  The answer so far.
 * @return The finalized answer; NULL with a pending error.
 */

static const char *finalize_by_policy(struct agent_context *context,
				      struct standard_answer_policy *policy,
				      enum runtime_terminal_reason reason, const char *response)
{
	static const char *const trace_keys[] = {
		"bootstrap_triggered", "empty_structure_recovery_triggered",
		"exhaustion_triggered", "guard_replaced", "provenance_guard_triggered",
		"normative_precedence_triggered", "conformance_guard_triggered",
		"claims_guard_triggered", "model_tool_calls", "stopped_by", NULL,
	};
	struct trace_fields fields = { 0 };
	const char *stopped = NULL;
	sp_val *metadata;
	char *final;

	if (reason == RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED ||
	    reason == RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED ||
	    reason == RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED)
		stopped = STANDARD_ANSWER_POLICY_STOPPED_BY_BUDGET;

	final = standard_answer_policy_finalize(policy, response,
						spv_int(context->working_state->current_round),
						stopped);

	if (!final)
		return NULL;

	metadata = spv_dict_of("component", spv_str("standard_answer_policy"), NULL);
	copy_keys(metadata, standard_answer_policy_trace(policy), trace_keys);
	fields.session_id = agent_context_session_id(context);
	fields.status = EVENT_STATUS_OK;
	fields.metadata = metadata;
	trace_emitter_emit(context->trace, EVENT_TYPE_TOOL_CALL_FINISHED,
			   agent_context_task_id(context), &fields);

	return final;
}

/**
 * @brief Builds the result a turn hands back, on every exit path.
 *
 * The single exit every path goes through: a turn that worked and said
 * nothing gets its note, the standard answer policy finalizes the answer, the
 * window is marked done, and what the evidence does not support is said in
 * the answer itself (unsupported change claims, unverified mutations,
 * drifted line references, unverified writes, a broken project build,
 * unvalidated plan items, the requirement matrix, the work order's tally and
 * the task contract's record).
 *
 * @param context                 The turn.
 * @param reason                  Why the turn ended.
 * @param response                The answer so far; NULL reads as "".
 * @param transcript              The turn's transcript.
 * @param tool_log                The turn's tool log.
 * @param trajectory              The turn's trajectory, a list of dicts.
 * @param did_modify              Whether the turn changed anything.
 * @param budget_exhausted        Whether a budget ended the turn.
 * @param verification_action_id  The verifying action, or NULL.
 * @param cache                   The turn's execution cache, kept in the result.
 * @param opts                    Optional arguments; NULL for the defaults.
 * @return The result; NULL with a pending error when a collaborator failed.
 */

struct agent_result *finalization_mixin_result(struct agent_context *context,
					       enum runtime_terminal_reason reason,
					       const char *response,
					       const struct sp_strv *transcript,
					       const struct sp_strv *tool_log,
					       const sp_val *trajectory, bool did_modify,
					       bool budget_exhausted,
					       const char *verification_action_id, sp_val *cache,
					       const struct finalization_mixin_result_opts *opts)
{
	static const struct finalization_mixin_result_opts defaults = {};
	struct standard_answer_policy *policy = context->standard_policy;
	struct work_phase_ledger *phase = context->work_phase;
	struct finalization *window = context->finalization;
	struct project_commands *commands = context->project_commands;
	const struct agent_verification_project_run *run;
	const char *claim_note, *write_note, *broken = "", *output = "", *order;
	struct sp_strv *failed, *changed;
	struct agent_result *result;
	struct sp_vec *runs;
	sp_val *missing = NULL, *build_ok;
	bool unjudged = false;
	size_t i;

	if (!opts)
		opts = &defaults;

	if (!tool_log)
		tool_log = sp_strv_new();

	/*
	 * A turn that did work and says nothing. This is the single exit every
	 * path goes through, so it is the one place the guarantee can be made:
	 * the reader must not have to guess whether the model said nothing or
	 * the harness lost it.
	 */

	if (sp_empty(sp_strip(response)) && tool_log->len) {
		response = agent_finalization_no_conclusion_note(tool_log);
		notice(context, "empty_final_synthesis",
		       spv_dict_of("tool_call_count", spv_int((int64_t)tool_log->len), NULL));
	}

	if (policy) {
		response = finalize_by_policy(context, policy, reason, response);

		if (!response)
			return NULL;
	}

	if (window && !sp_streq(window->state, AGENT_FINALIZATION_FAILED))
		window->state = AGENT_FINALIZATION_DONE;

	/*
	 * Checked here rather than at the rendering layer: the evidence lives
	 * here, and a claim contradicted by it must not reach history either. A
	 * coding turn's verdict is the agent core's, already written into the
	 * answer.
	 */

	claim_note = context->core_verdict
			     ? "" : agent_notes_unsupported_change_claim(sp_or(response, ""), tool_log,
									 did_modify);

	if (!sp_empty(claim_note))
		response = sp_cat(sp_or(response, ""), claim_note, NULL);

	/*
	 * A mutation whose effect was not verified names itself in the answer
	 * too: the reader has to see which verdict failed, not a summary that
	 * claims the change.
	 */

	failed = context->failed_effects;

	if (failed && failed->len)
		response = sp_cat(sp_or(response, ""),
				  "\n\n\xE2\x9A\xA0 NOT A VERIFIED COMPLETION: a mutation this turn could "
				  "not be verified (", sp_join(", ", failed), "). What landed on "
				  "disk is not shown to be the intended change; observed "
				  "effects stay recorded for rollback, but none of them may be "
				  "reported as a completed change.", NULL);

	/* A counted line number that drifted by a line or two is corrected. */

	response = line_references_check(sp_or(response, ""), context->project_root, tool_log,
					 NULL);

	/*
	 * The last word on a turn that wrote, deterministic and on every exit
	 * path. The project's own verification first, because the note below
	 * has to know whether it ran; it is cached per generation.
	 */

	runs = agent_verification_project_build_runs(context, tool_log);

	if (!runs)
		return NULL;

	write_note = agent_verification_unverified_write_note(tool_log, runs, commands);

	if (!sp_empty(write_note) && !context->core_verdict)
		response = sp_cat(sp_or(response, ""), write_note, NULL);

	for (i = 0; i < runs->len; i++) {
		run = static_cast<const struct agent_verification_project_run*>(runs->items[i]);

		if (!sp_streq(run->status, "passed")) {
			broken = sp_or(run->command, "");
			output = sp_or(run->output, "");
			break;
		}
	}

	for (i = 0; i < runs->len; i++) {
		run = static_cast<const struct agent_verification_project_run*>(runs->items[i]);

		if (sp_streq(run->status, "not_run"))
			unjudged = true;
	}

	/*
	 * A verification that could not be performed leaves the turn unjudged,
	 * not failed: "not judged" and "judged and wrong" are different facts.
	 */

	changed = agent_verification_turn_changed_files(context, tool_log);

	if (!changed)
		return NULL;

	build_ok = !commands || !changed->len || unjudged ? NULL : spv_bool(sp_empty(broken));

	if (context->contract_integration && !runs->len)
		build_ok = NULL;

	/*
	 * The harness just ran the project's own build and tests against this
	 * turn's code: that is a verification of this generation, and recording
	 * it stops the turn from demanding the model run the same suite again.
	 */

	if (agent_verification_record_project_verification(context, commands, runs) < 0)
		return NULL;

	if (!sp_empty(broken))
		response = sp_cat(sp_or(response, ""), project_build_note(broken, output), NULL);

	/* What this turn read, so the next one starts from it. */

	if (policy)
		context->clauses_read = sp_set_sorted(policy->clauses->sections);

	if (phase && phase->engaged) {
		response = review_phase(context, phase, sp_or(response, ""));

		if (!response)
			return NULL;
	}

	/* The tally of the work order's own sections, from the diff. */

	if (agent_verification_work_order_gap(context, tool_log, cache, &order, &missing) < 0)
		return NULL;

	if (!sp_empty(order)) {
		changed = agent_verification_turn_changed_files(context, tool_log);

		if (!changed)
			return NULL;

		response = sp_cat(sp_or(response, ""), work_order_record(order, changed, missing),
				  NULL);
	}

	/*
	 * The task contract's record: one line per scoped check, and a passed
	 * contract never upgrades the verdict beyond its own scope.
	 */

	if (context->contract_integration) {
		response = sp_cat(sp_or(response, ""),
				  task_contract_integration_contract_note(context->contract_evaluation),
				  NULL);
		response = sp_cat(sp_or(response, ""),
				  task_contract_integration_contract_blocks_finalization(context),
				  NULL);
	}

	changed = agent_verification_turn_changed_files(context, tool_log);

	if (!changed)
		return NULL;

	result = agent_result_new();
	result->task_id = agent_context_task_id(context);
	result->terminal_status = context->working_state->terminal_status;
	result->terminal_reason = reason;
	result->final_response = response;
	result->working_state = context->working_state;
	result->rounds_consumed = context->working_state->current_round;
	result->model_calls = context->working_state->model_rounds;
	result->tool_actions = context->working_state->tool_actions;
	result->verification_outcome = working_state_verification_outcome(context->working_state);
	result->conversation = sp_vec_copy(context->conversation);
	result->transcript = transcript ? sp_strv_copy(transcript) : sp_strv_new();
	result->tool_log = sp_strv_copy(tool_log);
	result->trajectory = trajectory ? spv_copy(trajectory) : spv_list();
	result->did_modify = did_modify;
	result->budget_exhausted = budget_exhausted;
	result->verification_action_id = verification_action_id;
	result->error_category = opts->error_category;
	result->error_summary = opts->error_summary;
	result->has_failure_kind = failure_kind_for(reason, &result->failure_kind);
	result->execution_cache = cache;
	result->completion_deferred = opts->completion_deferred;
	result->project_build_ok = build_ok;
	result->changed_paths = changed;

	return result;
}
