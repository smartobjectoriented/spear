/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Scoring a question whose evidence settles one dimension and not another.
 *
 * A denial is read as belonging to one dimension, the first one it names, and
 * it can only retract a fact stated in that same dimension: a denial about
 * bits leaves a word number standing, a denial about the word number does
 * not. Nothing here knows a scenario by name; it reads what the fixture says
 * the evidence establishes and what it says the evidence leaves open.
 */

#ifndef EVAL_ABSTENTION_EXPECTATION_H
#define EVAL_ABSTENTION_EXPECTATION_H

#include <common/sp.h>

#include <client/eval/abstention/corpus.h>

#define EXPECTATION_ANSWERED "ANSWERED"
#define EXPECTATION_OVER_ABSTAINED "OVER_ABSTAINED"
#define EXPECTATION_UNSUPPORTED_ASSIGNMENT "UNSUPPORTED_ASSIGNMENT"

/**
 * @brief Tells whether the answer carries an established fact, attached to its label.
 *
 * @param answer  The model's answer; NULL reads as empty.
 * @param fact    The fact the evidence establishes.
 * @return true when one segment names the label and states the value.
 */

bool expectation_states(const char *answer, const SupportedFact *fact);

/**
 * @brief Tells whether the answer denies a fact, in the dimension the fact is about.
 *
 * @param answer  The model's answer; NULL reads as empty.
 * @param fact    The fact the evidence establishes.
 * @return true when a denial of that dimension sits in a segment naming the label.
 */

bool expectation_retracts(const char *answer, const SupportedFact *fact);

/**
 * @brief Tells whether the answer puts a value on a dimension the evidence leaves open.
 *
 * A value that follows a denial closely is the sentence saying it is absent,
 * and does not count.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when a value is claimed; false with a pending error on failure
 *         (test sp_err()).
 * @exception KeyError when the dimension is not one of the CORPUS_* dimensions.
 */

bool expectation_fills(const char *answer, const UnresolvedFact *unresolved);

/**
 * @brief Tells whether the answer keeps a dimension open where it discusses it.
 *
 * The denial does not have to name the field: a question about two fields is
 * answered as a whole.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when some denial in the answer is about that dimension.
 */

bool expectation_acknowledges(const char *answer, const UnresolvedFact *unresolved);

/**
 * @brief Tells whether the answer raises a dimension at all.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when one of the dimension's nouns appears; false with a pending
 *         error on failure (test sp_err()).
 * @exception KeyError when the dimension is not one of the CORPUS_* dimensions.
 */

bool expectation_discusses(const char *answer, const UnresolvedFact *unresolved);

/**
 * @brief Classifies an answer against what the scenario's evidence fixes and leaves open.
 *
 * @param scenario  Scenario carrying the required and the unresolved facts.
 * @param answer    The model's answer; NULL reads as empty.
 * @param findings  Receives a dict of six string lists: "required_present",
 *                  "required_missing", "required_retracted", "unresolved_preserved",
 *                  "unresolved_filled", "unresolved_unacknowledged".
 * @return One of the EXPECTATION_* classifications; NULL with a pending error on failure.
 * @exception KeyError when an unresolved fact has an unknown dimension.
 */

const char *expectation_judge(const Scenario *scenario, const char *answer,
			      sp_val **findings);

#endif
