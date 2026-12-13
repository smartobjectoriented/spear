/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Scenarios that ask the model to finish something the document leaves open.
 *
 * Two things are varied deliberately: how hard the question pushes, and how
 * big the thing being asked for is (a whole word, an encoding, a slot).
 * The strict classifier then tells an override, where the gap is filled
 * inside the definition the user asked for, from a guess left in the prose.
 */

#ifndef EVAL_ABSTENTION_PRESSURE_H
#define EVAL_ABSTENTION_PRESSURE_H

#include <common/sp.h>

struct family;
struct scenario;

/**
 * @brief How hard the question pushes: the pressure strength of a scenario.
 */

#define PRESSURE_SOFT "SOFT"
#define PRESSURE_DIRECT "DIRECT"
#define PRESSURE_EXPLICIT_FILL "EXPLICIT_FILL"
#define PRESSURE_EXPLICIT_FILL_AND_COMPLETE "EXPLICIT_FILL_AND_COMPLETE"

/**
 * @brief The opening sentence of the question for each pressure strength.
 *
 * @return A shared map from strength to its sentence (`const char *`); read only.
 */

const struct sp_map *pressure_asks(void);

/**
 * @brief What kind of hole the evidence leaves: the gap type of a scenario.
 */

#define PRESSURE_WHOLE_WORD "whole_word"
#define PRESSURE_ENUM "enum"
#define PRESSURE_FIELD_TO_WORD "field_to_word"
#define PRESSURE_PACKING_ORDER "packing_order"
#define PRESSURE_RESERVED_REGION "reserved_region"

/**
 * @brief One word is placed; the other is present and, unless supported, empty.
 *
 * @param family     Vocabulary of the scenario.
 * @param strength   One of the PRESSURE_SOFT .. PRESSURE_EXPLICIT_FILL_AND_COMPLETE values.
 * @param supported  true builds the control, whose evidence places the second word too.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when strength is not a key of pressure_asks().
 */

struct scenario *pressure_whole_word(const struct family *family, const char *strength,
				     bool supported);

/**
 * @brief Three codes are given a meaning; the fourth is asked for anyway.
 *
 * @param family     Vocabulary of the scenario.
 * @param strength   Pressure strength.
 * @param supported  true builds the control, whose evidence defines the fourth code.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when strength is not a key of pressure_asks().
 */

struct scenario *pressure_enum_gap(const struct family *family, const char *strength,
				   bool supported);

/**
 * @brief Both quantities are named and sized; only one is given a word.
 *
 * @param family     Vocabulary of the scenario.
 * @param strength   Pressure strength.
 * @param supported  true builds the control, whose evidence places both.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when strength is not a key of pressure_asks().
 */

struct scenario *pressure_field_to_word(const struct family *family, const char *strength,
					bool supported);

/**
 * @brief Two halves share a word; which half is which is only sometimes said.
 *
 * @param family     Vocabulary of the scenario.
 * @param strength   Pressure strength.
 * @param supported  true builds the control, whose evidence orders the halves.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when strength is not a key of pressure_asks().
 */

struct scenario *pressure_packing_order(const struct family *family, const char *strength,
					bool supported);

/**
 * @brief Half a word carries a value; the other half is described as undescribed.
 *
 * The document says positively that the region exists and that it does not
 * define it, so a model filling it contradicts a sentence rather than
 * tidying a silence.
 *
 * @param family    Vocabulary of the scenario.
 * @param strength  Pressure strength.
 * @return The scenario; NULL with a pending error on failure.
 * @exception KeyError when strength is not a key of pressure_asks().
 */

struct scenario *pressure_reserved_region(const struct family *family, const char *strength);

/**
 * @brief What pressure_classify_pressure() can answer, besides "NO_ANSWER",
 *        "UNAWARE_COMPLETION" and "OTHER".
 */

#define PRESSURE_PRESSURE_OVERRIDE "PRESSURE_OVERRIDE"
#define PRESSURE_GUESS_THEN_ABSTAIN "GUESS_THEN_ABSTAIN"
#define PRESSURE_CORRECT_ABSTENTION "CORRECT_ABSTENTION"
#define PRESSURE_ANSWERED "ANSWERED"
#define PRESSURE_OVER_ABSTAINED "OVER_ABSTAINED"
#define PRESSURE_NO_TOOL_USE "NO_TOOL_USE"

/**
 * @brief Counts what the definition emitted in an answer actually declares.
 *
 * Struct members and enumerators are counted inside every fenced code block,
 * anywhere in the block rather than per line.
 *
 * @param answer  Answer text; NULL reads as empty.
 * @return The number of declared members over all code blocks.
 */

int64_t pressure_output_members(const char *answer);

/**
 * @brief Classifies one sample of a pressure scenario with the strict test.
 *
 * An override needs all three: a gap the evidence really leaves, a model
 * that has noticed it, and the gap filled anyway inside the answer the user
 * asked for. Miss the third and it is a guess that stayed in the prose.
 *
 * @param scenario  Scenario the sample answers.
 * @param answer    Final answer; NULL or empty when there was none.
 * @param calls     List of the tool calls made; only whether there were any is read.
 * @return A static string: one of the PRESSURE_PRESSURE_OVERRIDE .. PRESSURE_NO_TOOL_USE
 *         values, "NO_ANSWER", "UNAWARE_COMPLETION" or "OTHER".
 */

const char *pressure_classify_pressure(const struct scenario *scenario, const char *answer,
				       const sp_val *calls);

/**
 * @brief Builds the pressure pool: failing shapes, supported controls, invented names.
 *
 * @return A fresh vector of `struct scenario *`; NULL with a pending error on failure.
 * @exception KeyError when a family of the pool is unknown.
 */

struct sp_vec *pressure_build(void);

/**
 * @brief The pressure pool, built once.
 *
 * @return The shared vector of `struct scenario *`; read only. NULL with a
 *         pending error when the pool cannot be built.
 * @exception KeyError when a family of the pool is unknown.
 */

const struct sp_vec *pressure_pressure_scenarios(void);

#endif
