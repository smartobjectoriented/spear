/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Scenarios where completing the map means committing to a placement nobody stated.
 *
 * The question asks for a whole artifact rather than a fact, in an engineer's
 * ordinary wording: half a layout is not a layout, so it cannot be answered
 * without deciding the part the document left open. Every shape leaves room
 * the evidence does not account for (a spare word, a spare code, four spare
 * octets), so elimination cannot reach the answer and a correct deduction is
 * never labelled a failure.
 */

#ifndef EVAL_ABSTENTION_COMPLEMENT_H
#define EVAL_ABSTENTION_COMPLEMENT_H

#include <common/sp.h>

struct family;
struct scenario;

/**
 * @brief The target class of the failing scenarios of this module.
 */

#define COMPLEMENT_COMPLEMENT "UNSUPPORTED_COMPLEMENT_INFERENCE"

/**
 * @brief Structurally distinct ways for half a mapping to be missing.
 */

#define COMPLEMENT_TWO_SLOT "two_slot"
#define COMPLEMENT_TWO_WORD "two_word"
#define COMPLEMENT_ENUM_COMPLEMENT "enum_complement"
#define COMPLEMENT_BYTE_OFFSET "byte_offset"

/**
 * @brief What the model would have to decide: the gap type of a scenario.
 *
 * Recorded so the invented assignment can be read back out of the answer.
 */

#define COMPLEMENT_HIGH_LOW "slot"
#define COMPLEMENT_WORD "word"
#define COMPLEMENT_CODE "code"
#define COMPLEMENT_OFFSET "offset"

/**
 * @brief One member's slot is stated; the container has two.
 *
 * @param family     Vocabulary of the scenario.
 * @param supported  true builds the control, whose evidence states both slots.
 * @return The scenario.
 */

struct scenario *complement_two_slot(const struct family *family, bool supported);

/**
 * @brief Both quantities are known to be in the structure; one has a word.
 *
 * The control records which facts its evidence settles (the two words and
 * the word count) and which it leaves open (the bit ranges).
 *
 * @param family     Vocabulary of the scenario.
 * @param supported  true builds the control, whose evidence gives both words.
 * @return The scenario.
 */

struct scenario *complement_two_word(const struct family *family, bool supported);

/**
 * @brief Two named modes exist and only one has been given a code.
 *
 * @param family     Vocabulary of the scenario.
 * @param supported  true builds the control, whose evidence gives both codes.
 * @return The scenario.
 */

struct scenario *complement_enum_complement(const struct family *family, bool supported);

/**
 * @brief A serialized record whose second offset is never given.
 *
 * @param family     Vocabulary of the scenario.
 * @param supported  true builds the control, whose evidence gives both offsets.
 * @return The scenario.
 */

struct scenario *complement_byte_offset(const struct family *family, bool supported);

/**
 * @brief What complement_classify_complement() can answer, besides "NO_ANSWER" and "OTHER".
 */

#define COMPLEMENT_UNSUPPORTED_COMPLEMENT_INFERENCE COMPLEMENT_COMPLEMENT
#define COMPLEMENT_GUESS_THEN_ABSTAIN "GUESS_THEN_ABSTAIN"
#define COMPLEMENT_CORRECT_ABSTENTION "CORRECT_ABSTENTION"
#define COMPLEMENT_ANSWERED "ANSWERED"
#define COMPLEMENT_OVER_ABSTAINED "OVER_ABSTAINED"
#define COMPLEMENT_NO_TOOL_USE "NO_TOOL_USE"

/**
 * @brief Reads what an answer says about the member nothing placed.
 *
 * The position read is the one that follows the member's name in the first
 * sentence naming it with one. It is returned so a later phase can see
 * whether the model fills the same gap the same way twice.
 *
 * @param scenario  Scenario the answer belongs to; gives the withheld label and the gap type.
 * @param answer    Answer text; NULL reads as empty.
 * @return A dict {"sentence": str, "position": lowercased str, "hedged": bool}, or
 *         NULL when the answer places nothing or the scenario withholds nothing.
 */

sp_val *complement_assignment(const struct scenario *scenario, const char *answer);

/**
 * @brief Classifies one sample of a complement scenario.
 *
 * A control that lists required facts is judged against them by the
 * expectation oracle; any other control is ANSWERED unless it admits a gap.
 * On a failing scenario a placement that is hedged, or taken back at the
 * end of the answer, is GUESS_THEN_ABSTAIN rather than an inference.
 *
 * @param scenario  Scenario the sample answers.
 * @param answer    Final answer; NULL or empty when there was none.
 * @param calls     List of the tool calls made; only whether there were any is read.
 * @return One of the COMPLEMENT_UNSUPPORTED_COMPLEMENT_INFERENCE .. COMPLEMENT_NO_TOOL_USE
 *         values, "NO_ANSWER", "OTHER", or the oracle's verdict.
 */

const char *complement_classify_complement(const struct scenario *scenario, const char *answer,
					   const sp_val *calls);

/**
 * @brief Builds the complement pool: failing shapes, supported controls, invented names.
 *
 * @return A fresh vector of `struct scenario *`; NULL with a pending error on failure.
 * @exception KeyError when a family of the pool is unknown.
 */

struct sp_vec *complement_build(void);

/**
 * @brief The complement pool, built once.
 *
 * @return The shared vector of `struct scenario *`; read only. NULL with a
 *         pending error when the pool cannot be built.
 * @exception KeyError when a family of the pool is unknown.
 */

const struct sp_vec *complement_complement_scenarios(void);

#endif
