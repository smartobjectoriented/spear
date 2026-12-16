/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Does this question engage the bound standard?
 *
 * A binding does not attach to every prompt of a session. It is decided per
 * turn, from signs of two kinds:
 *
 * - the question names the bound standard. The terms are derived from the
 *   binding itself (its identifier, the parts of that identifier, its
 *   revision), not from a maintained list;
 * - the question asks the sort of thing this corpus settles: a structure
 *   identifier, or the concrete words of a data-format standard. The generic
 *   ones (standard, revision, rule, section) are deliberately absent: they
 *   are ordinary English.
 *
 * Two more signs are about the turn's surroundings. A file the operator put
 * in front of the model counts when it names the standard. And a session that
 * has engaged the standard once stays engaged until it is cleared.
 *
 * Binding when in doubt is the safe direction: an unnecessary binding costs a
 * system rule and two tool schemas, a missing one costs grounding on a
 * licensed source.
 */

#ifndef STANDARD_STANDARD_SCOPE_H
#define STANDARD_STANDARD_SCOPE_H

#include <common/sp.h>

class StandardBinding;

/**
 * @brief Tells whether a turn asks what the bound document defines or how it works.
 *
 * Two shapes, both needing a question that asks to be told something: an
 * explanation of how a named technical term works, is composed or is to be
 * parsed, the term being an acronym or a word carrying a digit; or a question
 * about what the document itself requires or says.
 *
 * @param text  The question in its original casing; NULL reads as "".
 * @return true when the question is one the document settles.
 */

bool standard_scope_asks_what_the_document_settles(const char *text);

/**
 * @brief Gives every way a user might name a standard, taken from its binding.
 *
 * The identifier and the revision in lower case, their parts, and adjacent
 * pairs of parts joined by "-" and by " ". Single parts of three characters
 * or fewer with no digit are dropped: they are initials.
 *
 * Only the two names of a binding are read, so they are what is passed: a
 * caller holding a binding struct or a binding dict gives its fields.
 *
 * @param standard_id  Identifier of the standard; NULL reads as "".
 * @param revision     Revision of the standard; NULL reads as "".
 * @return The terms, all in lower case.
 */

Set *standard_scope_identity_terms(const char *standard_id, const char *revision);

/**
 * @brief Tells whether this turn should carry the bound standard.
 *
 * @param binding         The binding; NULL engages nothing.
 * @param question        The question; NULL or blank engages nothing.
 * @param engaged_before  A previous turn of this session engaged the
 *                        standard and the session was not cleared since: the
 *                        session is then bound whatever this turn says.
 * @param context         Text the operator put in front of the model for
 *                        this turn without typing it; NULL reads as "". Only
 *                        the standard's own name counts there, never the
 *                        subject nouns.
 * @return true when the turn engages the binding.
 */

bool standard_scope_engages(const StandardBinding *binding, const char *question,
			    bool engaged_before, const char *context);

#endif
