/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Whether the operator asked for the code to change: judged, not matched.
 *
 * Whether a sentence asks for a change is a reading of what someone meant,
 * not a fact about the tree, so a verb list alone cannot settle it. Two
 * deterministic floors frame the model's reading:
 *
 *     a write request  =  the pattern says so  OR  the model says so
 *
 * What the pattern recognises stays recognised whatever the model answers.
 * The other way, a message whose sentences only deliberate about a change
 * (could we, would it be possible, how could) is a question: it is settled
 * before the model is consulted, and the model cannot raise it. A follow-up
 * that accepts a proposal ("yes, do it") is a write in its own right. When in
 * doubt, read.
 */

#ifndef TASK_CLASSIFICATION_REQUEST_INTENT_H
#define TASK_CLASSIFICATION_REQUEST_INTENT_H

#include <common/sp.h>
#include <common/sp_re.h>

#include <client/runtime/budgets.h>

class ModelBackend;
class BudgetManager;

/**
 * @brief System prompt of the one-word WRITE / ASK classification.
 */

#define REQUEST_INTENT_SYSTEM                                                         \
	"You classify one message from a software operator to a coding "              \
	"assistant. Answer with exactly one word: WRITE or ASK.\n"                    \
	"WRITE — the operator wants the code changed, fixed, adapted, extended "      \
	"or removed, however they phrase it, including indirectly ('this should "     \
	"follow the rule', 'that is wrong').\n"                                       \
	"ASK — the operator wants an explanation, an opinion, a review or an "        \
	"answer, and no change to the files. A question about whether or how "        \
	"something COULD be changed ('could we move X?', 'would it be possible "      \
	"to ...?', 'how could we ...?') is ASK: it asks for feasibility, not for "    \
	"the change. If unsure, answer ASK."

/**
 * @brief Gives `text` with the write verbs that are used as nouns taken out.
 *
 * After a determiner or a hardware noun a verb of the write pattern names a
 * thing ("the register write"). It is kept where an action verb asks for it
 * ("apply the fix").
 *
 * @param text  The message; NULL reads as "".
 * @return The text with each such noun use reduced to its first word.
 */

char *request_intent_without_noun_uses(const char *text);

/**
 * @brief Cuts the message into sentences; a question keeps its mark.
 *
 * @param text  The message; NULL reads as "".
 * @return The stripped sentences, without those made of punctuation only.
 */

Strv *request_intent_sentences(const char *text);

/**
 * @brief Tells whether the message accepts what the previous answer proposed.
 *
 * @param text  The message; NULL reads as "".
 * @return true when one of its sentences is an acceptance ("yes, do it").
 */

bool request_intent_follow_up(const char *text);

/**
 * @brief Reads the intent from the sentences alone.
 *
 * "write": a sentence asks for the change, as an imperative the pattern
 * knows, a polite "could you <change>" or, when `answered`, an acceptance.
 * "advisory": no sentence asks for it and at least one deliberates about it;
 * nothing may raise it to a write. "unknown": neither.
 *
 * A sentence only counts toward "write" when it is not itself advisory.
 *
 * @param text           The message; NULL reads as "".
 * @param write_pattern  Compiled pattern of the verbs that ask for a change.
 * @param answered       An answer precedes the message, so there is a
 *                       proposal to accept; false by default.
 * @return "write", "advisory" or "unknown".
 */

const char *request_intent_mutation_intent(const char *text, const Re *write_pattern,
					   bool answered);

/**
 * @brief Tells whether the message is a question about a change, not a request for one.
 *
 * @param text           The message; NULL reads as "".
 * @param write_pattern  Compiled pattern of the verbs that ask for a change.
 * @return true when request_intent_mutation_intent() reads "advisory".
 */

bool request_intent_advisory(const char *text, const Re *write_pattern);

/**
 * @brief Tells whether an answer preceded the operator's latest message.
 *
 * Tool results and harness nudges travel as user messages too; only text the
 * operator wrote is a turn of theirs.
 *
 * @param conversation  Vector of `ConversationMessage *`; NULL reads
 *                      as empty.
 * @return true when an assistant message sits between the operator's last two
 *         messages, or before the only one.
 */

bool request_intent_answered(const Vec *conversation);

/**
 * @brief Asks the model whether this message asks for the code to change.
 *
 * NULL is a real answer, distinct from false: nothing was learned (no
 * backend, an empty question, a spent budget, a provider failure, a reply
 * that is neither word) and the caller falls back to the pattern. Only an
 * interrupt is left pending: test sp_err() after a NULL.
 *
 * @param backend         Model to ask; NULL gives NULL.
 * @param question        The operator's message; only its first 2000
 *                        characters are sent.
 * @param budget_manager  Budget debited of one unit before the call; NULL to
 *                        debit nothing.
 * @param budget_kind     Counter to debit; unused when `budget_manager` is
 *                        NULL.
 * @return A bool value, true for WRITE and false for ASK; NULL when unknown.
 * @exception KeyboardInterrupt when the call was interrupted.
 */

sp_val *request_intent_judge(ModelBackend *backend, const char *question,
			     BudgetManager *budget_manager, enum budget_kind budget_kind);

/**
 * @brief Raises the pattern's floor by the model's reading.
 *
 * Never lowered: a message the pattern recognises stays recognised even if
 * the model disagrees.
 *
 * @param pattern_says  What the deterministic reading concluded.
 * @param model_says    Answer of request_intent_judge(); NULL when unknown.
 * @return true when either says the message is a write request.
 */

bool request_intent_resolve(bool pattern_says, const sp_val *model_says);

#endif
