/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One deterministic evidence call when a bound question is about to be
 * answered with no evidence at all.
 *
 * The evidence is present and reachable; the model simply does not look, and
 * telling it to look does not help. So the orchestration layer makes the call
 * itself, once, and hands the result back as ordinary evidence.
 *
 * This is not part of the final-answer guard: the guard decides what may
 * leave, this decides that something was never fetched.
 */

#ifndef EVIDENCE_EVIDENCE_BOOTSTRAP_H
#define EVIDENCE_EVIDENCE_BOOTSTRAP_H

#include <common/sp.h>

/**
 * @brief Gives the four normative tools.
 *
 * @return "standard.search", "standard.fetch", "standard.get_structure" and
 *         "standard.cite", in that order; shared, never modified.
 */

const Strv *evidence_bootstrap_standard_tools(void);

/**
 * @brief Tells whether this turn asks for something the bound standard would settle.
 *
 * A bound turn does, by construction. The vocabulary test only serves callers
 * that ask about a turn without a binding in force.
 *
 * @param question  The user's question; NULL reads as "".
 * @param bound     Whether a standard is bound for the turn; true by default.
 * @return true when bound, else whether the question uses a normative word.
 */

bool evidence_bootstrap_is_normative_turn(const char *question, bool bound);

/**
 * @brief Tells whether any recorded call used a normative tool.
 *
 * @param calls  List of call dicts, each with a "tool" key; NULL reads as empty.
 * @return true when one of them names a tool of evidence_bootstrap_standard_tools().
 */

bool evidence_bootstrap_used_standard_tools(const sp_val *calls);

/**
 * @brief Tells whether the one bootstrap call has to be made now.
 *
 * Exactly the situation this policy exists for: a bound turn about to answer
 * with words and without having used a normative tool. An empty answer is a
 * different fault and is left alone.
 *
 * @param question       The user's question.
 * @param calls          List of call dicts made so far this turn.
 * @param bound          Whether a standard is bound; true by default.
 * @param already_fired  Whether the bootstrap already ran this turn; false by default.
 * @param answer         The answer about to leave; NULL reads as "".
 * @return true when the call should be injected.
 */

bool evidence_bootstrap_should_bootstrap(const char *question, const sp_val *calls, bool bound,
					 bool already_fired, const char *answer);

/**
 * @brief Gives the one call to make, from the user's own words.
 *
 * An explicit structure identifier goes to standard.get_structure; anything
 * else goes to standard.search with the original query, unmodified.
 *
 * @param question   The user's question; NULL reads as "".
 * @param tool       Receives the tool name.
 * @param arguments  Receives the arguments dict: {"definition_id": ...} or
 *                   {"query": ...}.
 */

void evidence_bootstrap_route(const char *question, const char **tool, sp_val **arguments);

#endif
