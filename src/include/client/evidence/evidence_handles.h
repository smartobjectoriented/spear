/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Evidence handles belong to the turn that retrieved them.
 *
 * A source id is a handle: standard.fetch takes one and returns the unit it
 * names. The tool transcript persisted into the conversation carries the
 * handles, so a later turn could read them and fetch that evidence again,
 * answering a fresh question from an earlier question's clauses. So the
 * transcript keeps its words and loses its handles, and a handle is usable
 * only if this turn issued it.
 *
 * This is not a guard: nothing here decides whether an answer is grounded,
 * only what a later turn is able to reach for.
 */

#ifndef EVIDENCE_EVIDENCE_HANDLES_H
#define EVIDENCE_EVIDENCE_HANDLES_H

#include <common/sp.h>

/**
 * @brief What replaces a retrieval handle in a persisted transcript.
 */

#define EVIDENCE_HANDLES_REDACTED "[a source read in an earlier turn]"

/**
 * @brief Gives the same transcript, with retrieval handles made unusable.
 *
 * @param text  The transcript; NULL reads as "".
 * @return The text with every handle replaced by EVIDENCE_HANDLES_REDACTED.
 */

char *evidence_handles_redact(const char *text);

/**
 * @brief Gives every retrieval handle a piece of text still carries.
 *
 * @param text  The text; NULL reads as "".
 * @return The handles, in order, repeats included.
 */

Strv *evidence_handles_handles_in(const char *text);

/**
 * @brief Gives the handles this turn has put in front of the model.
 *
 * The set lives in the per-turn tool cache, the scope that already decides
 * what was executed this turn.
 *
 * @param cache  The turn's tool cache, a dict; NULL for none.
 * @return The live set kept in the cache, created on first use; a fresh empty
 *         set when there is no cache.
 */

Set *evidence_handles_issued_this_turn(sp_val *cache);

/**
 * @brief Records every handle a standard tool result just showed the model.
 *
 * Taken from the result text, not from a list the caller assembles: what
 * makes a handle fetchable is that the model saw it.
 *
 * @param cache  The turn's tool cache; NULL records nothing.
 * @param text   The result text.
 * @return The handles found in the text; empty when there is no cache.
 */

Set *evidence_handles_issue(sp_val *cache, const char *text);

/**
 * @brief Tells whether this turn may fetch that handle.
 *
 * @param cache   The turn's tool cache; NULL owns nothing.
 * @param handle  The source id about to be dereferenced.
 * @return true when the handle was issued this turn.
 */

bool evidence_handles_owns(sp_val *cache, const char *handle);

#endif
