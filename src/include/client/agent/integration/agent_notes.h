/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the legacy loop tells a turn, and what it lets the turn do.
 *
 * The write gate and the tools a writing round may see, the repeated-read
 * guard, the reading ceiling, the claims an answer makes about changes, the
 * reading of a request as a request to write, and the demands that send a
 * turn back to its work.
 */

#ifndef AGENT_INTEGRATION_AGENT_NOTES_H
#define AGENT_INTEGRATION_AGENT_NOTES_H

#include <common/sp.h>
#include <client/task/work_phase.h>

struct agent_context;
struct model_turn;
struct sp_re;
struct standard_answer_policy;
struct tool_result_envelope;
struct work_phase_ledger;

/**
 * @brief The tools that change a file: edit_file, patch, write_file, append_file.
 *
 * @return The names, in that order; shared, not to be modified.
 */

const struct sp_strv *agent_notes_write_tools(void);

/**
 * @brief The tool that opens the write gate.
 *
 * It belongs with the writing tools wherever a round is narrowed to them: a
 * round offered nothing but edits while the gate is shut can only be refused.
 */

#define AGENT_NOTES_PLAN_TOOL WORK_PHASE_PLAN_TOOL

/**
 * @brief The tools a round narrowed to writing may see.
 *
 * @param context  Turn whose work phase decides; it may have none.
 * @return The writing tools, followed by the plan tool while an engaged work
 *         phase still refuses writes.
 */

struct sp_strv *agent_notes_write_round_tools(struct agent_context *context);

/** @brief Deliveries of one result in a turn from which the result says it is a repeat. */

#define AGENT_NOTES_REPEAT_NOTICE 2

/**
 * @brief Tells whether the model can still see the result of a tool call.
 *
 * @param ctx      Caller's context.
 * @param call_id  Identifier of the tool call that delivered the result.
 * @return true when that delivery is still in front of the model.
 */

typedef bool (*agent_notes_visible_fn)(void *ctx, const char *call_id);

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
				    agent_notes_visible_fn visible, void *ctx);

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
agent_notes_with_repeat_note(const struct tool_result_envelope *envelope, int64_t count);

/**
 * @brief Removes the lines in which a model wrote out a tool transcript itself.
 *
 * @param text  Model text.
 * @return The text with every line starting with "[tool]" emptied.
 */

char *agent_notes_strip_fabrications(const char *text);

/**
 * @brief The result statuses that are a refusal by the harness.
 *
 * @return The wire values of the denied, unknown tool and invalid arguments
 *         statuses; shared, not to be modified.
 */

const struct sp_set *agent_notes_refused(void);

/** @brief Refusals in one turn before the result says the shell is not the way. */

#define AGENT_NOTES_REFUSAL_NOTICE 3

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
agent_notes_with_refusal_note(const struct tool_result_envelope *envelope, int64_t count);

/**
 * @brief The cap on the reading rounds a turn gets before it is asked to conclude.
 *
 * Read once from SPEAR_MAX_READING_ROUNDS, 40 when unset. A bigger round
 * budget buys a turn more room to work, not more room to read.
 *
 * @return The cap. A value that is not an integer is fatal.
 */

int64_t agent_notes_reading_rounds_cap(void);

/** @brief The same value, under the name of the constant. */

#define AGENT_NOTES_INVESTIGATION_CEILING (agent_notes_reading_rounds_cap())

/**
 * @brief The status label shown while a tool runs.
 *
 * @param name  Tool name.
 * @return The name followed by an ellipsis.
 */

char *agent_notes_tool_activity(const char *name);

/**
 * @brief The reading rounds a turn gets before the nudge to conclude.
 *
 * @param round_limit  Round budget of the turn.
 * @return A fifth of the budget, at least 12 and at most the cap.
 */

int64_t agent_notes_investigation_ceiling(int64_t round_limit);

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

bool agent_notes_past_wall_fraction(struct agent_context *context, double fraction);

/**
 * @brief Tells whether the harness refused every tool call of a round.
 *
 * @param envelopes  Results of the round (struct tool_result_envelope *).
 * @return false for a round with no call.
 */

bool agent_notes_round_was_all_refused(const struct sp_vec *envelopes);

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

const char *agent_notes_asked(const struct sp_vec *conversation);

/**
 * @brief Puts one tool-less question to the model.
 *
 * @param ctx   Caller's context.
 * @param text  The question.
 * @return The model's answer; "" when the repair is withheld.
 */

typedef const char *(*agent_notes_repair_ask_fn)(void *ctx, const char *text);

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
							       void *ctx);

/**
 * @brief Tells whether a text only narrates what the model is about to do.
 *
 * @param text  Model text; may be NULL.
 * @return true for a non-empty text of at most 400 characters that
 *         announces an intent.
 */

bool agent_notes_looks_like_preamble(const char *text);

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
					     bool did_modify);

/**
 * @brief The pattern of a request to write, in the user's own words.
 *
 * Imperatives naming an edit, not a guess about intent.
 *
 * @return The compiled pattern, case-insensitive; shared.
 */

const struct sp_re *agent_notes_write_request_re(void);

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

bool agent_notes_wants_write(struct agent_context *context, const char *question);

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

bool agent_notes_is_write_request(const char *question);

/**
 * @brief Tells whether this turn may be sent back to the code at all.
 *
 * Asked by every gate that would inject a write demand, reopen the write
 * window or narrow the tools to the writing ones.
 *
 * @param context  Turn to read.
 * @return false for a turn the user told not to change anything.
 */

bool agent_notes_may_demand_write(struct agent_context *context);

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
						const char *question);

/**
 * @brief The conclude nudge for a write request whose write gate is still shut.
 *
 * An order to edit cannot be obeyed until the gate opens, so the nudge names
 * the one step that opens it instead.
 *
 * @param phase  Work phase of the turn; may be NULL.
 * @return The nudge; NULL when there is no engaged gate or when it is open.
 */

const char *agent_notes_gated_conclude_demand(struct work_phase_ledger *phase);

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

const char *agent_notes_conclude_demand(const char *question, const sp_val *is_write);

/**
 * @brief The one message that turns an announcement into the edit itself.
 *
 * @param text  The answer that announced the change; not quoted.
 * @return The demand.
 */

const char *agent_notes_make_it_demand(const char *text);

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
						 const struct sp_strv *tool_log, bool did_modify);

/**
 * @brief The facts of the turn's tool log, for a demand to quote.
 *
 * @param tool_log  Tool log of the turn, one entry per call.
 * @return Commands run, how many failed and the files changed; "" for an
 *         empty log.
 */

const char *agent_notes_turn_evidence(const struct sp_strv *tool_log);

/**
 * @brief Checks that a model turn is one the loop can act on.
 *
 * @param turn  Turn the backend returned.
 * @return "tool_use", "end_turn" or "refusal"; NULL with a pending error.
 * @exception RuntimeError when tool calls and stop reason disagree, or when
 *            the backend stopped for any other reason.
 */

const char *agent_notes_validate_agent_turn(const struct model_turn *turn);

/**
 * @brief The one message that sends an empty writing turn back to the code.
 *
 * @param question  The operator's request; not quoted.
 * @return The demand.
 */

const char *agent_notes_write_demand(const char *question);

#endif
