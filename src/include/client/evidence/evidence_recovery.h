/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One deterministic search when an empty structure registry ends the search.
 *
 * A turn asks standard.get_structure, is told the registry holds nothing, and
 * concludes the standard defines nothing: an empty approved-structure
 * registry reads to the model as an empty standard. The evidence was never
 * acquired, so the orchestration layer makes the one call itself, hands the
 * result back as ordinary evidence, and lets the model decide again.
 *
 * One search, once per turn, never a fetch, and never a second attempt.
 */

#ifndef EVIDENCE_EVIDENCE_RECOVERY_H
#define EVIDENCE_EVIDENCE_RECOVERY_H

#include <common/sp.h>

/**
 * @brief Origins of the calls the two injection policies make.
 */

#define EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY "EMPTY_STRUCTURE_RECOVERY"
#define EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP "ZERO_TOOL_BOOTSTRAP"

/**
 * @brief The tool whose empty result triggers the recovery.
 */

#define EVIDENCE_RECOVERY_STRUCTURE_TOOL "standard.get_structure"

/**
 * @brief Gives the two tools that reach normative text.
 *
 * A turn that used either of them after the empty result went looking on its
 * own and needs nothing from here.
 *
 * @return "standard.search" and "standard.fetch"; shared, never modified.
 */

const Strv *evidence_recovery_prose_tools(void);

/**
 * @brief Gives the origins of injected calls.
 *
 * Only what the model asked for itself counts towards the trigger, so neither
 * policy can recover the other's turn.
 *
 * @return EVIDENCE_RECOVERY_EMPTY_STRUCTURE_RECOVERY,
 *         EVIDENCE_RECOVERY_ZERO_TOOL_BOOTSTRAP, "BOOTSTRAP" and "RECOVERY";
 *         shared, never modified.
 */

const Strv *evidence_recovery_injected(void);

/**
 * @brief Tells whether a standard.get_structure result offers no usable structure.
 *
 * A named structure that is merely misspelled is not an empty registry: the
 * payload still lists the identifiers that do exist.
 *
 * @param payload  The tool's result; anything but a dict is not empty.
 * @return true for a zero structure count, a counted result with no structure,
 *         or a STRUCTURE_NOT_FOUND error that lists no valid identifier.
 */

bool evidence_recovery_is_empty_structure(const sp_val *payload);

/**
 * @brief Gives the index of the last empty structure result the model asked for itself.
 *
 * @param calls  List of call dicts with "tool", "origin" and "empty_structure";
 *               NULL reads as empty.
 * @return The index as an int value; NULL when there is none.
 */

sp_val *evidence_recovery_last_empty_structure(const sp_val *calls);

/**
 * @brief Tells whether the one recovery search has to be made now.
 *
 * Exactly the situation this policy exists for: a bound turn about to answer
 * with words, whose last own structure lookup came back empty and was not
 * followed by a search or a fetch.
 *
 * @param question       The user's question.
 * @param calls          List of call dicts made so far this turn.
 * @param bound          Whether a standard is bound; true by default.
 * @param already_fired  Whether the recovery already ran this turn; false by default.
 * @param answer         The answer about to leave; NULL reads as "".
 * @return true when the search should be injected.
 */

bool evidence_recovery_should_recover(const char *question, const sp_val *calls, bool bound,
				      bool already_fired, const char *answer);

/**
 * @brief Gives the search to make: the question as the user wrote it.
 *
 * Nothing rewrites it, and nothing invents an identifier for it.
 *
 * @param question   The user's question; NULL reads as "".
 * @param tool       Receives "standard.search".
 * @param arguments  Receives the arguments dict {"query": ...}.
 */

void evidence_recovery_route(const char *question, const char **tool, sp_val **arguments);

#endif
