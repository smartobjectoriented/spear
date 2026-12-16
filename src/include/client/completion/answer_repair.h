/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One constrained attempt to say correctly what the guards refused.
 *
 * When the guards reject an answer for a reason the evidence itself can
 * settle, the model is asked once more, and the same guards run again on what
 * comes back. Four rules keep this from being a way around the gate: no new
 * retrieval, one attempt, the same guards, and only for repairable findings.
 *
 * The prompt carries the rejected conclusion, the provisions the answer may
 * rest on with their own modality and text, and the findings themselves. It
 * does not carry the right answer: nothing here knows it.
 */

#ifndef COMPLETION_ANSWER_REPAIR_H
#define COMPLETION_ANSWER_REPAIR_H

#include <common/sp.h>

class NormativeEvidence;

/**
 * @brief The repair asserts something and names no flagged identifier.
 *
 * "It passed the guards" is not the same fact as "it answered".
 */

#define ANSWER_REPAIR_REPAIR_ANSWERED "REPAIR_ANSWERED"

/** @brief The repair declines to answer where the original answered. */

#define ANSWER_REPAIR_REPAIR_WITHHELD "REPAIR_WITHHELD"

/** @brief The repair is empty, stops mid-sentence, or neither draft answers. */

#define ANSWER_REPAIR_REPAIR_FAILED "REPAIR_FAILED"

/** @brief The rewrite named the very identifier it was told was ungrounded. */

#define ANSWER_REPAIR_REPAIR_UNGROUNDED "REPAIR_UNGROUNDED"

/**
 * @brief Findings a rewrite can honestly fix.
 *
 * The evidence is already in hand and the defect is in what was said about it.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_repairable(void);

/**
 * @brief Findings a rewrite cannot fix: a bound nothing states is not a wording problem.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_not_repairable(void);

/**
 * @brief Findings that bear on what was concluded.
 *
 * A repair may legitimately change the conclusion to settle one of these.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_conclusion_bearing(void);

/**
 * @brief Findings about the wording around a conclusion that still stands.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_presentation_only(void);

/**
 * @brief Asks the model one question and returns its text.
 *
 * Injected so this module never reaches a network or a tool of its own.
 *
 * @param ctx     The caller's context.
 * @param prompt  The repair prompt.
 * @return The model's text, NULL or "" when it gave none; NULL with a pending
 *         error on failure.
 */

typedef const char *(*answer_repair_ask_fn)(void *ctx, const char *prompt);

/**
 * @brief Tells whether a draft asserts something, or declines to.
 *
 * Only the opening of the draft is read: an answer may well observe further
 * down that some other question is unsettled.
 *
 * @param text  The draft; NULL reads as "".
 * @return false for an empty draft or one whose opening declines.
 */

bool answer_repair_answers(const char *text);

/**
 * @brief Finds a flagged identifier the rewrite names again, however spelled.
 *
 * Comparison is on the normalised form: a rewrite that merely re-hyphenates a
 * name has not corrected anything.
 *
 * @param repaired  The rewritten answer; NULL reads as "".
 * @param problems  The findings, a list of dicts with a "kind".
 * @return The identifier as the rewrite spells it; NULL when none is repeated
 *         or none was flagged. NULL with a pending error on failure.
 * @exception KeyError when a finding has no "kind".
 */

const char *answer_repair_repeats_flagged_identifier(const char *repaired, const sp_val *problems);

/**
 * @brief Tells whether the draft stops in the middle of a sentence.
 *
 * @param text  The draft; NULL reads as "".
 * @return true when its last line of prose ends on a plain word, a comma or
 *         an opening bracket.
 */

bool answer_repair_interrupted(const char *text);

/**
 * @brief Says what the repair did, as a fact about the two drafts.
 *
 * A repair that turns an answering draft into a non-answer has not fixed the
 * findings; it has removed everything they could attach to.
 *
 * @param original  The answer the guards rejected.
 * @param repaired  The rewrite; NULL or "" when there is none.
 * @param problems  The findings, a list of dicts with a "kind".
 * @return One of the ANSWER_REPAIR_REPAIR_ constants; NULL with a pending
 *         error on failure.
 * @exception KeyError when a finding has no "kind".
 */

const char *answer_repair_outcome(const char *original, const char *repaired,
				  const sp_val *problems);

/**
 * @brief Tells whether every finding is one a rewrite can settle.
 *
 * @param problems  The findings, a list of dicts with a "kind"; NULL or empty
 *                  is not repairable.
 * @return true when all kinds are repairable; false with a pending error on
 *         failure, to be told apart with sp_err().
 * @exception KeyError when a finding has no "kind".
 */

bool answer_repair_is_repairable(const sp_val *problems);

/**
 * @brief Builds what the model is shown. It contains no answer, only constraints.
 *
 * @param question  The question asked.
 * @param rejected  The rejected answer; NULL reads as "".
 * @param evidence  What the normative tools returned this turn.
 * @param problems  The findings, a list of dicts.
 * @return The prompt; NULL with a pending error on failure.
 * @exception KeyError when a finding lacks a field its kind requires.
 */

char *answer_repair_prompt(const char *question, const char *rejected,
			   const NormativeEvidence *evidence, const sp_val *problems);

/**
 * @brief Makes one repair attempt.
 *
 * A failure while building the prompt or asking yields no repair rather than
 * an error; only an interrupt is left pending.
 *
 * @param question  The question asked.
 * @param rejected  The rejected answer.
 * @param evidence  What the normative tools returned this turn.
 * @param problems  The findings, a list of dicts with a "kind".
 * @param ask       Takes the prompt and returns the model's text.
 * @param ctx       Context of ask.
 * @return The stripped rewrite; NULL when the findings are not repairable,
 *         the question failed or the model said nothing. Test sp_err() to
 *         tell a pending error from no repair.
 * @exception KeyError when a finding has no "kind".
 */

char *answer_repair_attempt(const char *question, const char *rejected,
			    const NormativeEvidence *evidence, const sp_val *problems,
			    answer_repair_ask_fn ask, void *ctx);

#endif
