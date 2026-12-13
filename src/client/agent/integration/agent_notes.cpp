/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the legacy loop tells a turn, and what it lets the turn do.
 *
 * The write gate and the tools a writing round may see, the repeated-read
 * guard, the reading ceiling, the claims an answer makes about changes, the
 * reading of a request as a request to write, and the demands that send a
 * turn back to its work.
 */

#include <client/agent/integration/agent_notes.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>

#include <client/agent/integration/agent_context.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/standard/standard_answer_policy.h>
#include <client/task/classification/request_intent.h>

/**
 * @brief The tools that change a file: edit_file, patch, write_file, append_file.
 *
 * @return The names, in that order; shared, not to be modified.
 */

const struct sp_strv *agent_notes_write_tools(void)
{
	static struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("edit_file", "patch", "write_file", "append_file", NULL);

	return tools;
}

/**
 * @brief The tools a round narrowed to writing may see.
 *
 * @param context  Turn whose work phase decides; it may have none.
 * @return The writing tools, followed by the plan tool while an engaged work
 *         phase still refuses writes.
 */

struct sp_strv *agent_notes_write_round_tools(struct agent_context *context)
{
	struct work_phase_ledger *phase = context ? context->work_phase : NULL;
	struct sp_strv *tools = sp_strv_copy(agent_notes_write_tools());

	if (!phase || !phase->engaged)
		return tools;

	if (!work_phase_ledger_may_write(phase, "")->allowed)
		sp_strv_push(tools, AGENT_NOTES_PLAN_TOOL);

	return tools;
}

/*
 * Refused at the third delivery: two warnings are enough warning.
 */

#define REPEAT_REFUSE 3

/*
 * Below this a result is too small to identify: "0", "" and a one-line
 * count repeat for perfectly good reasons.
 */

#define REPEAT_MIN_CHARS 200

/**
 * @brief The digest that identifies a result text.
 *
 * A byte that is not valid UTF-8 counts as "?", so that two results differing
 * only in undecodable bytes are the same result.
 *
 * @param text  Result text.
 * @return The SHA-256 of the text, in hexadecimal.
 */

static char *result_key(const char *text)
{
	struct sp_buf *buf = sp_buf_new();
	const char *p = text;

	while (*p) {
		const char *start = p;
		uint32_t cp = sp_utf8_next(&p);

		if (cp >= 0xDC80 && cp <= 0xDCFF && p == start + 1)
			sp_buf_addc(buf, '?');
		else
			sp_buf_addn(buf, start, (size_t)(p - start));
	}

	return sp_sha256_hex_bytes(sp_buf_str(buf), buf->len);
}

/**
 * @brief Counts how many times this exact result has come back this turn.
 *
 * Mutations, failures and results too short to identify are exempt and count
 * as 0. Only deliveries the model can still see are counted, and a delivery
 * that reaches the refusal threshold is not recorded, since it delivers
 * nothing.
 *
 * @param seen      Deliveries so far, updated in place: digest of the result
 *                  text -> struct sp_strv * of tool call ids.
 * @param envelope  Result that just came back.
 * @param visible   Filter on earlier deliveries; NULL keeps them all.
 * @param ctx       Context of @p visible.
 * @return The count, this delivery included; 0 for an exempt result.
 */

int64_t agent_notes_repeated_result(struct sp_map *seen,
				    const struct tool_result_envelope *envelope,
				    agent_notes_visible_fn visible, void *ctx)
{
	const char *text = sp_or(envelope->text, "");
	struct sp_strv *delivered = sp_strv_new();
	const struct sp_strv *earlier;
	const char *key;
	int64_t count;
	size_t i;

	if (envelope->mutation || !envelope->success || sp_cplen(text) < REPEAT_MIN_CHARS)
		return 0;

	key = result_key(text);
	earlier = static_cast<const struct sp_strv*>(sp_map_get(seen, key));

	for (i = 0; earlier && i < earlier->len; i++) {
		if (!visible || visible(ctx, earlier->items[i]))
			sp_strv_push(delivered, earlier->items[i]);
	}

	count = (int64_t)delivered->len + 1;

	if (count < REPEAT_REFUSE)
		sp_strv_push(delivered, envelope->tool_call_id);

	sp_map_set(seen, key, delivered);

	return count;
}

/**
 * @brief Copies an envelope with another content for the model.
 *
 * @param envelope       Envelope to copy; left untouched.
 * @param model_content  What the copy shows the model.
 * @return The copy.
 */

static struct tool_result_envelope *
with_model_content(const struct tool_result_envelope *envelope, const char *model_content)
{
	struct tool_result_envelope *copy = SP_NEW(struct tool_result_envelope);

	*copy = *envelope;
	copy->model_content = model_content;

	return copy;
}

/**
 * @brief The same result, carrying the fact that it is the same.
 *
 * Past the refusal threshold the content is replaced by a refusal: handing
 * the same text over again is how a loop is fed.
 *
 * @param envelope  Result that repeats; left untouched.
 * @param count     What agent_notes_repeated_result() returned for it.
 * @return A copy whose model content carries the note or the refusal.
 */

struct tool_result_envelope *
agent_notes_with_repeat_note(const struct tool_result_envelope *envelope, int64_t count)
{
	if (count >= REPEAT_REFUSE)
		return with_model_content(
			envelope,
			sp_fmt("REFUSED: this call returns a result you have already been "
			       "given %lld times. Nothing about it has changed. Use "
			       "what you have, or do something different -- and if the task "
			       "asks you to change the code, change it.",
			       (long long)(count - 1)));

	return with_model_content(
		envelope, sp_fmt("%s\n\n[the same result as "
				 "%lld earlier call(s) this turn: reading it again will "
				 "not add anything]",
				 sp_or(envelope->model_content, ""), (long long)(count - 1)));
}

#define INTENT_PATTERN                                                           \
	"\\b(let me|let's|let us|i'?ll|i will|i'?m going to|going to|"          \
	"first,? (?:let|i|read|check)|now (?:let|i)|here'?s what)\\b"

#define FABRICATION_PATTERN "^\\s*\\[tool\\].*$"

/**
 * @brief Removes the lines in which a model wrote out a tool transcript itself.
 *
 * @param text  Model text.
 * @return The text with every line starting with "[tool]" emptied.
 */

char *agent_notes_strip_fabrications(const char *text)
{
	return sp_re_sub(sp_re_compile(FABRICATION_PATTERN, SP_RE_M), "", text, 0);
}

/**
 * @brief The result statuses that are a refusal by the harness.
 *
 * @return The wire values of the denied, unknown tool and invalid arguments
 *         statuses; shared, not to be modified.
 */

const struct sp_set *agent_notes_refused(void)
{
	static struct sp_set *refused;

	if (!refused)
		refused = sp_set_of(tool_result_status_str(TOOL_RESULT_STATUS_DENIED),
				    tool_result_status_str(TOOL_RESULT_STATUS_UNKNOWN_TOOL),
				    tool_result_status_str(TOOL_RESULT_STATUS_INVALID_ARGUMENTS),
				    NULL);

	return refused;
}

/**
 * @brief A refusal, carrying the fact that it is not the first.
 *
 * A refused command comes back rephrased and is refused again in other
 * words, so what gets counted is the refusal itself.
 *
 * @param envelope  Refused result; left untouched.
 * @param count     Refusals so far this turn, this one included.
 * @return A copy whose model content carries the note.
 */

struct tool_result_envelope *
agent_notes_with_refusal_note(const struct tool_result_envelope *envelope, int64_t count)
{
	return with_model_content(
		envelope,
		sp_fmt("%s\n\n[refusal %lld of this turn. "
		       "Rephrasing the command will not change the answer. "
		       "search_corpus, search_files and read_file reach the same trees "
		       "without a shell: use them, or conclude from what you have read "
		       "and say what could not be checked.]",
		       sp_or(envelope->model_content, ""), (long long)count));
}

/**
 * @brief The cap on the reading rounds a turn gets before it is asked to conclude.
 *
 * Read once from SPEAR_MAX_READING_ROUNDS, 40 when unset. A bigger round
 * budget buys a turn more room to work, not more room to read.
 *
 * @return The cap. A value that is not an integer is fatal.
 */

int64_t agent_notes_reading_rounds_cap(void)
{
	static bool loaded;
	static int64_t cap;

	if (!loaded) {
		cap = sp_to_int(sp_env_get("SPEAR_MAX_READING_ROUNDS", "40"));

		if (sp_err())
			sp_panic("SPEAR_MAX_READING_ROUNDS: %s", sp_err_format());

		loaded = true;
	}

	return cap;
}

/**
 * @brief The status label shown while a tool runs.
 *
 * @param name  Tool name.
 * @return The name followed by an ellipsis.
 */

char *agent_notes_tool_activity(const char *name)
{
	return sp_fmt("%s…", sp_or(name, ""));
}

/**
 * @brief The reading rounds a turn gets before the nudge to conclude.
 *
 * @param round_limit  Round budget of the turn.
 * @return A fifth of the budget, at least 12 and at most the cap.
 */

int64_t agent_notes_investigation_ceiling(int64_t round_limit)
{
	int64_t fifth = round_limit >= 0 ? round_limit / 5 : -((-round_limit + 4) / 5);
	int64_t floor = fifth > 12 ? fifth : 12;
	int64_t cap = AGENT_NOTES_INVESTIGATION_CEILING;

	return cap < floor ? cap : floor;
}

/**
 * @brief Tells whether the turn has spent this much of its wall-clock budget.
 *
 * Read from the budget manager, which updates the elapsed figure on every
 * charge, so it cannot drift from the limit that ends the turn.
 *
 * @param context   Turn to read.
 * @param fraction  Share of the wall-clock limit, between 0 and 1.
 * @return false when there is no manager or no positive wall-clock limit.
 */

bool agent_notes_past_wall_fraction(struct agent_context *context, double fraction)
{
	const char *kind = budget_kind_str(BUDGET_KIND_WALL_TIME_MS);
	struct budget_manager *manager = context ? context->budget_manager : NULL;
	const struct budget_limit *limit;

	if (!manager)
		return false;

	limit = static_cast<const struct budget_limit*>(sp_map_get(manager->limits, kind));

	if (!limit || limit->amount <= 0)
		return false;

	return (double)spv_get_int(manager->consumed, kind, 0) >= (double)limit->amount * fraction;
}

/**
 * @brief Tells whether the harness refused every tool call of a round.
 *
 * @param envelopes  Results of the round (struct tool_result_envelope *).
 * @return false for a round with no call.
 */

bool agent_notes_round_was_all_refused(const struct sp_vec *envelopes)
{
	size_t i;

	if (!envelopes || !envelopes->len)
		return false;

	for (i = 0; i < envelopes->len; i++) {
		const struct tool_result_envelope *envelope =
			SP_VEC_AT(struct tool_result_envelope, envelopes, i);

		if (!sp_set_has(agent_notes_refused(), tool_result_status_str(envelope->status)))
			return false;
	}

	return true;
}

/**
 * @brief The operator's own words for this turn, which the policy routes on.
 *
 * Messages the harness wrote are skipped although they carry the user role:
 * read back as the request, they make the harness answer itself.
 *
 * @param conversation  Messages of the turn (struct conversation_message *);
 *                      may be NULL.
 * @return The text blocks of the last operator message that has any, joined
 *         by newlines; "" when there is none.
 */

const char *agent_notes_asked(const struct sp_vec *conversation)
{
	size_t i, j;

	for (i = conversation ? conversation->len : 0; i-- > 0;) {
		const struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, i);
		struct sp_strv *parts = sp_strv_new();

		if (!sp_streq(message->role, "user"))
			continue;

		if (!sp_streq(sp_or(message->authored_by, "operator"), "operator"))
			continue;

		for (j = 0; message->content && j < message->content->len; j++) {
			const struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);

			if (block->kind == CONTENT_BLOCK_TEXT &&
			    !sp_empty(((const struct text_block *)block)->text))
				sp_strv_push(parts, ((const struct text_block *)block)->text);
		}

		if (parts->len)
			return sp_join("\n", parts);
	}

	return "";
}

/**
 * @brief The deterministic standard-bound policy for this turn, if it is one.
 *
 * Activation is the session's binding, never the user's phrasing and never
 * anything the model says. A turn with no bound standard gets no policy.
 *
 * @param context     Turn to bind.
 * @param repair_ask  The one question the policy may put back to the model
 *                    when its guards reject an answer the evidence could
 *                    still support; NULL means no repair.
 * @param ctx         Context of @p repair_ask.
 * @return The policy, or NULL for a turn that is not bound. NULL is also the
 *         error sentinel: test sp_err().
 */

struct standard_answer_policy *agent_notes_standard_policy_for(struct agent_context *context,
							       agent_notes_repair_ask_fn repair_ask,
							       void *ctx)
{
	if (!spv_truthy(context->standard_binding))
		return NULL;

	return standard_answer_policy_policy_for(context->standard_binding,
						 agent_notes_asked(context->conversation),
						 repair_ask, ctx);
}

/**
 * @brief Tells whether a text only narrates what the model is about to do.
 *
 * @param text  Model text; may be NULL.
 * @return true for a non-empty text of at most 400 characters that
 *         announces an intent.
 */

bool agent_notes_looks_like_preamble(const char *text)
{
	const char *value = sp_strip(sp_or(text, ""));
	size_t length = sp_cplen(value);

	return length > 0 && length <= 400 &&
	       sp_re_search(sp_re_compile(INTENT_PATTERN, SP_RE_I), value) != NULL;
}

/*
 * The verbs a finished write is reported with, for a file and for a task
 * alike. Intent ("I'll create") is deliberately excluded: saying what you are
 * about to do is not a false report.
 */

#define DONE_VERB                                                                \
	"(?:created|written|added|updated|modified|fixed|implemented"            \
	"|completed|applied|done|made)"

/*
 * Three shapes: the first person, a passive with "been" that may carry an
 * adverb, and a past-tense passive without it. The present tense is left
 * out: "is implemented in x.c" describes code that exists.
 */

#define CHANGE_CLAIM_PATTERN                                                     \
	"\\b(?:i (?:have |'ve )?" DONE_VERB                                      \
	"|(?:has|have|had|was|were|is|are)\\s+(?:\\w+\\s+){0,2}been\\s+" DONE_VERB \
	"|(?:was|were)\\s+(?:\\w+\\s+){0,2}" DONE_VERB                           \
	")\\b"

#define FILE_TOKEN_PATTERN "[\\w./-]+\\.[A-Za-z]\\w{0,4}\\b"

/*
 * A passive whose subject is run-time data describes what the code does, not
 * what the turn did.
 */

#define RUNTIME_SUBJECT_PATTERN                                                  \
	"\\b(?:values?|pins?|samples?|data|bytes?|bits?|registers?|frames?"      \
	"|words?|messages?|buffers?|flags?|counters?|packets?|entries|entry"     \
	"|elements?|records?|set-?points?|outputs?|inputs?|signals?)\\W*$"

/*
 * The mirror image of the change claim: not "I updated the file" but "I'll
 * update the file". One reports a write that did not happen; the other
 * promises one and stops.
 */

#define ANNOUNCED_CHANGE_PATTERN                                                 \
	"\\b(?:i'?(?:ll|m going to)|i will|let me|now i'?ll|next,? i'?ll|"       \
	"i can|i'?m about to|going to)\\s+"                                      \
	"(?:\\w+\\s+){0,4}?"                                                     \
	"(?:implement|make|apply|add|create|write|update|modify|change|fix|"     \
	"edit|introduce|refactor|rename|remove|delete)\\b"

/**
 * @brief The tool a log entry is about.
 *
 * @param entry  Log entry, starting with the tool's name.
 * @return The text before the first space, or the whole entry.
 */

static const char *entry_tool(const char *entry)
{
	return sp_strv_at(sp_split_n(entry, " ", 1), 0);
}

/**
 * @brief Tells whether the tool log holds a call to a writing tool.
 *
 * @param tool_log  Tool log of the turn; may be NULL.
 * @return true when one entry names a writing tool.
 */

static bool log_holds_a_write(const struct sp_strv *tool_log)
{
	size_t i;

	for (i = 0; tool_log && i < tool_log->len; i++) {
		if (sp_strv_contains(agent_notes_write_tools(), entry_tool(tool_log->items[i])))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether the answer promised an edit the turn then never made.
 *
 * The write was announced, a file is named and the tool log holds no write:
 * the turn is not finished.
 *
 * @param text        The model's answer.
 * @param tool_log    Tool log of the turn, one entry per call.
 * @param did_modify  Whether the turn changed a file.
 * @return true when an announced change is still unmade.
 */

bool agent_notes_announced_but_unmade_change(const char *text, const struct sp_strv *tool_log,
					     bool did_modify)
{
	if (did_modify || sp_empty(text))
		return false;

	if (log_holds_a_write(tool_log))
		return false;

	return sp_re_search(sp_re_compile(ANNOUNCED_CHANGE_PATTERN, SP_RE_I), text) &&
	       sp_re_search(sp_re_compile(FILE_TOKEN_PATTERN, 0), text);
}

/*
 * A request to write, in the user's own words. Four branches: "do the
 * necessary changes", with up to two adjectives before the noun; a causative
 * "make <something in the tree> ..."; a bare imperative naming an edit; and
 * the same imperatives in French.
 */

#define WRITE_REQUEST_PATTERN                                                    \
	"\\b(?:do|make|apply|carry\\s+out|perform)\\s+(?:the\\s+|these\\s+|those\\s+|" \
	"all\\s+(?:the\\s+)?)?(?:\\w+\\s+){0,2}?(?:modifications?|changes?|edits?|" \
	"task|work|fix(?:es)?)"                                                  \
	"|(?:^|[.!?;:]\\s+)(?:please\\s+)?make\\s+(?:the\\s+|this\\s+|that\\s+|our\\s+)?" \
	"(?:[A-Za-z_]\\w*\\(\\)|[\\w/-]{2,}\\.(?:c|h|cc|cpp|hpp|py|rs|go|js|ts|java|sh)\\b|" \
	"(?:implementation|code|function|method|class|module|script|program|build|" \
	"tests?|driver|firmware|encoder|decoder|parser|header)\\b)"             \
	"|\\b(?:implement|write|edit|patch|refactor|rename|add|create|update|fix|" \
	"modify|remove|delete|adapt|adjust|amend|revise|rework|correct|move|"    \
	"relocate)\\b"                                                           \
	"|\\b(?:fais|faire|applique|implémente|implementer|implémenter|corrige|" \
	"modifie|modifier|adapte|adapter|ajuste|ajuster|ajoute|écris|ecris)\\b"

/**
 * @brief The pattern of a request to write, in the user's own words.
 *
 * Imperatives naming an edit, not a guess about intent.
 *
 * @return The compiled pattern, case-insensitive; shared.
 */

const struct sp_re *agent_notes_write_request_re(void)
{
	return sp_re_compile(WRITE_REQUEST_PATTERN, SP_RE_I);
}

/**
 * @brief The turn's answer to "was I asked to change the code", decided once.
 *
 * An explicit prohibition wins before anything is read. Otherwise the answer
 * comes from the wording and, when the wording is silent and the context
 * allows it, from one auxiliary model call. The decision is cached on the
 * context, since every gate asks and it cannot change inside a turn.
 *
 * @param context   Turn asking; receives the cached decision.
 * @param question  The operator's request.
 * @return true when the turn was asked to write. An error raised by the
 *         observer stays pending: test sp_err().
 */

bool agent_notes_wants_write(struct agent_context *context, const char *question)
{
	const struct sp_re *pattern_re = agent_notes_write_request_re();
	sp_val *model = NULL;
	bool pattern, answer;

	/*
	 * An explicit prohibition is checked first, before the cache and
	 * before any reading of the words, and written through so the cache
	 * and the decision cannot disagree later in the turn.
	 */

	if (context->read_only) {
		context->write_request = spv_bool(false);

		return false;
	}

	if (context->write_request)
		return spv_truthy(context->write_request);

	/*
	 * A question about a change is settled here, before the model is
	 * asked and whatever it would answer.
	 */

	if (request_intent_advisory(question, pattern_re)) {
		context->write_request = spv_bool(false);

		return false;
	}

	/*
	 * Accepting a proposal ("yes, do it") is a write, when there is a
	 * proposal: the previous answer. The question that produced it was not.
	 */

	pattern = agent_notes_is_write_request(question) ||
		  sp_streq(request_intent_mutation_intent(
				   question, pattern_re,
				   request_intent_answered(context->conversation)),
			   "write");

	if (!pattern && context->judge_intent) {
		/*
		 * Only asked when the pattern is silent: a call that cannot
		 * change the answer is a call not worth making.
		 */

		model = request_intent_judge(context->backend, question, context->budget_manager,
					     BUDGET_KIND_AUXILIARY_MODEL_CALLS);

		if (model) {
			context->observer->notice(
				context->observer->self, "intent_judged",
				spv_dict_of("write", model, "asked",
					    spv_str(sp_cpslice(sp_or(question, ""), 0, 80)), NULL));

			if (sp_err())
				return false;
		}
	}

	answer = request_intent_resolve(pattern, model);
	context->write_request = spv_bool(answer);

	return answer;
}

/**
 * @brief Tells whether the user asked for the tree to change, in so many words.
 *
 * Read sentence by sentence: a verb inside a question about a change asks
 * for nothing, and an acceptance of the previous proposal asks for the
 * change it accepted.
 *
 * @param question  The operator's request; may be NULL.
 * @return true for a request to write.
 */

bool agent_notes_is_write_request(const char *question)
{
	const struct sp_re *pattern_re = agent_notes_write_request_re();
	const char *intent = request_intent_mutation_intent(sp_or(question, ""), pattern_re,
							    false);

	if (!sp_streq(intent, "unknown"))
		return sp_streq(intent, "write");

	return sp_re_search(pattern_re, request_intent_without_noun_uses(question)) != NULL;
}

/**
 * @brief Tells whether this turn may be sent back to the code at all.
 *
 * Asked by every gate that would inject a write demand, reopen the write
 * window or narrow the tools to the writing ones.
 *
 * @param context  Turn to read.
 * @return false for a turn the user told not to change anything.
 */

bool agent_notes_may_demand_write(struct agent_context *context)
{
	return !context->read_only;
}

/**
 * @brief The clauses an earlier turn established that this turn owes work on.
 *
 * Carried clauses are evidence, not a checklist: they say what a change has
 * to satisfy, not that a change was asked for. The obligation is decided by
 * this turn's own request.
 *
 * @param context   Turn carrying the session's prior clauses.
 * @param question  The operator's request.
 * @return The prior clauses when the request is a write the turn may be held
 *         to; an empty list otherwise.
 */

struct sp_strv *agent_notes_carried_obligations(struct agent_context *context,
						const char *question)
{
	const struct sp_strv *prior = context->prior_clauses;

	if (!prior || !prior->len)
		return sp_strv_new();

	/*
	 * A turn told not to change anything cannot be sent back to the code,
	 * whatever its words otherwise match.
	 */

	if (!agent_notes_may_demand_write(context))
		return sp_strv_new();

	return agent_notes_is_write_request(question) ? sp_strv_copy(prior) : sp_strv_new();
}

/**
 * @brief The conclude nudge for a write request whose write gate is still shut.
 *
 * An order to edit cannot be obeyed until the gate opens, so the nudge names
 * the one step that opens it instead.
 *
 * @param phase  Work phase of the turn; may be NULL.
 * @return The nudge; NULL when there is no engaged gate or when it is open.
 */

const char *agent_notes_gated_conclude_demand(struct work_phase_ledger *phase)
{
	const struct write_decision *decision;
	const char *step;

	if (!phase || !phase->engaged)
		return NULL;

	decision = work_phase_ledger_may_write(phase, "");

	if (decision->allowed)
		return NULL;

	if (sp_streq(decision->reason, WORK_PHASE_NO_IMPLEMENTATION))
		step = "Read the lines you will change, in the source file itself, "
		       "with read_file. Then record the plan with " WORK_PHASE_PLAN_TOOL
		       ", then make the edit.";
	else if (sp_streq(decision->reason, WORK_PHASE_NO_AUTHORITY))
		step = "Retrieve the requirement the change answers to from the "
		       "authoritative source. Then record the plan with " WORK_PHASE_PLAN_TOOL
		       ", then make the edit.";
	else
		step = "Record the plan now with " WORK_PHASE_PLAN_TOOL ", then make "
		       "the edit.";

	return sp_cat("You have investigated enough. The user asked you to change the "
		      "code, so this turn is not finished until a file changes, but the "
		      "write gate is still shut: ",
		      sp_or(decision->message, ""), " ", step,
		      " Do NOT report the task as done -- nothing has been written yet.", NULL);
}

/**
 * @brief The nudge that ends a turn which has only been reading.
 *
 * A request to change the tree has no question branch: the only way out of
 * the nudge is the edit. A question about a change is told to answer it and
 * to edit nothing.
 *
 * @param question  The operator's request.
 * @param is_write  The turn's resolved answer as a bool; NULL reads it from
 *                  the wording of @p question.
 * @return The nudge.
 */

const char *agent_notes_conclude_demand(const char *question, const sp_val *is_write)
{
	if (is_write ? spv_truthy(is_write) : agent_notes_is_write_request(question))
		return "You have investigated enough. The user asked you to change the "
		       "code, so this turn is not finished until a file changes. Make "
		       "ONE small edit_file change now: the single most important edit, "
		       "with a SHORT old_text (the few exact lines to replace, copied "
		       "verbatim from what you read) and the new_text. Call NO other "
		       "tool first: no shell command and no retrieval of any kind. "
		       "Told only to stop reading files, a turn spent its last seven "
		       "rounds on retrieval instead and wrote nothing. Do NOT rewrite "
		       "whole files, do NOT summarise what you read, and do NOT report "
		       "the task as already done -- nothing has been written yet. You "
		       "can make more small edits after this one.";

	if (request_intent_advisory(sp_or(question, ""), agent_notes_write_request_re()))
		return "You have investigated enough. Conclude now, with no further "
		       "bash/grep/find/cat/read commands. The user asked whether or how "
		       "something could be changed; they did not ask for the change. "
		       "Answer that: say whether it is feasible, what would have to "
		       "change and in which files (cite the exact paths), and the "
		       "trade-offs. Do NOT edit anything -- the change is theirs to ask "
		       "for next.";

	return "You have investigated enough. Conclude now, with no further "
	       "bash/grep/find/cat/read commands. If the user asked a question, "
	       "answer it from what you found, citing the exact paths. If a change "
	       "was requested, make ONE small edit_file change: the single most "
	       "important fix, with a SHORT old_text (the few exact lines to "
	       "replace) and the new_text — do NOT rewrite the whole file, keep it "
	       "under ~15 lines so it completes. You can make more small edits after.";
}

/**
 * @brief The one message that turns an announcement into the edit itself.
 *
 * @param text  The answer that announced the change; not quoted.
 * @return The demand.
 */

const char *agent_notes_make_it_demand(const char *text)
{
	return "You said you would make this change and then stopped, so the turn "
	       "wrote nothing. Make it now: call edit_file with a SHORT old_text "
	       "(the few exact lines to replace, copied verbatim from the file you "
	       "read) and the new_text. Do not re-read, do not restate the plan, do "
	       "not rewrite whole files. If the change spans several files, make the "
	       "single most important edit now; you can make the others after.";
}

/**
 * @brief Tells whether the text reports a write, the first person always counting.
 *
 * A passive counts unless the forty characters before it end on a noun for
 * run-time data.
 *
 * @param text  The model's answer.
 * @return true when a finished write is reported.
 */

static bool reports_a_change(const char *text)
{
	const struct sp_re *subject_re = sp_re_compile(RUNTIME_SUBJECT_PATTERN, SP_RE_I);
	struct sp_vec *matches = sp_re_finditer(sp_re_compile(CHANGE_CLAIM_PATTERN, SP_RE_I),
						text);
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		const struct sp_match *match = SP_VEC_AT(struct sp_match, matches, i);
		size_t start = (size_t)sp_match_start(match, 0);
		size_t from = start;
		int back;

		if (sp_startswith(sp_lower(sp_match_group(match, 0)), "i "))
			return true;

		for (back = 0; back < 40 && from > 0; back++) {
			from--;

			while (from > 0 && ((unsigned char)text[from] & 0xC0) == 0x80)
				from--;
		}

		if (!sp_re_search(subject_re, sp_strndup(text + from, start - from)))
			return true;
	}

	return false;
}

/**
 * @brief A note to append when the answer claims a write the turn never made.
 *
 * The harness cannot stop a model from claiming it; it can refuse to hand
 * the claim over as the turn's result while holding the evidence against it.
 *
 * @param text        The model's answer.
 * @param tool_log    Tool log of the turn, one entry per call.
 * @param did_modify  Whether the turn changed a file.
 * @return The note; "" when nothing is claimed or a write did happen.
 */

const char *agent_notes_unsupported_change_claim(const char *text,
						 const struct sp_strv *tool_log, bool did_modify)
{
	if (did_modify || sp_empty(text))
		return "";

	if (log_holds_a_write(tool_log))
		return "";

	if (!reports_a_change(text) || !sp_re_search(sp_re_compile(FILE_TOKEN_PATTERN, 0), text))
		return "";

	return "\n\n⚠ Nothing was written this turn: no file was created or "
	       "modified, and the tool log holds only reads. Any claim above that "
	       "a file was created or updated describes work that did not happen "
	       "here — treat it as a plan, not a result.";
}

/**
 * @brief The facts of the turn's tool log, for a demand to quote.
 *
 * @param tool_log  Tool log of the turn, one entry per call.
 * @return Commands run, how many failed and the files changed; "" for an
 *         empty log.
 */

const char *agent_notes_turn_evidence(const struct sp_strv *tool_log)
{
	struct sp_strv *modified = sp_strv_new();
	int64_t commands = 0, failures = 0;
	const char *files;
	size_t i;

	if (!tool_log || !tool_log->len)
		return "";

	for (i = 0; i < tool_log->len; i++) {
		const char *name;
		char *head, *output;

		sp_partition(tool_log->items[i], "\n", &head, &output);
		name = entry_tool(head);

		if (sp_set_has(tool_registry_command_tools(), name)) {
			commands++;

			if (sp_startswith(output, "ERROR:") ||
			    sp_re_search_p("\\(exit [1-9]", 0, output))
				failures++;
		} else if (sp_strv_contains(agent_notes_write_tools(), name)) {
			const struct sp_match *match =
				sp_re_search_p("\"path\"\\s*:\\s*\"([^\"]+)\"", 0, head);

			if (match && sp_startswith(output, "OK"))
				sp_strv_push(modified, sp_match_group(match, 1));
		}
	}

	files = modified->len ? sp_join(", ", sp_strv_unique(modified)) : "none";

	return sp_fmt("\n\nFacts from this turn's tool log — %lld command(s) run, "
		      "%lld of them exited non-zero; files changed: %s. "
		      "Base your summary on tool results, not on what you meant to do. "
		      "If you report behaviour as working, name the cases whose output "
		      "you actually saw, and say which cases you did not test. A command "
		      "that printed nothing did not confirm anything.",
		      (long long)commands, (long long)failures, files);
}

/**
 * @brief Checks that a model turn is one the loop can act on.
 *
 * @param turn  Turn the backend returned.
 * @return "tool_use", "end_turn" or "refusal"; NULL with a pending error.
 * @exception RuntimeError when tool calls and stop reason disagree, or when
 *            the backend stopped for any other reason.
 */

const char *agent_notes_validate_agent_turn(const struct model_turn *turn)
{
	bool has_calls = turn->tool_calls && turn->tool_calls->len;

	if (turn->stop_reason == STOP_REASON_TOOL_USE) {
		if (!has_calls)
			return static_cast<const char*>(sp_raise(&RuntimeError,
					"provider returned TOOL_USE without tool_calls"));

		return "tool_use";
	}

	if (has_calls)
		return static_cast<const char*>(sp_raise(&RuntimeError,
				"provider returned tool_calls with terminal stop_reason %s",
				stop_reason_str(turn->stop_reason)));

	if (turn->stop_reason == STOP_REASON_END_TURN)
		return "end_turn";

	if (turn->stop_reason == STOP_REASON_REFUSAL)
		return "refusal";

	if (!sp_empty(turn->error))
		return static_cast<const char*>(sp_raise(&RuntimeError, "%s", turn->error));

	return static_cast<const char*>(sp_raise(&RuntimeError, "model backend stopped with %s",
			stop_reason_str(turn->stop_reason)));
}

/**
 * @brief The one message that sends an empty writing turn back to the code.
 *
 * @param question  The operator's request; not quoted.
 * @return The demand.
 */

const char *agent_notes_write_demand(const char *question)
{
	return "You were asked to change the code and this turn has not changed "
	       "anything: the tool log holds reads only. Make the edit now, with "
	       "edit_file and a SHORT old_text copied verbatim from a file you have "
	       "read. Do not read anything else first -- no shell command and no "
	       "retrieval. If after looking you believe no change is needed, say "
	       "exactly which file and which lines already do what was asked, and "
	       "why; an answer that describes the change instead of making it is "
	       "not an answer to this request.";
}
