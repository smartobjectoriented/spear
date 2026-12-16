/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a session carries about the bound standard from turn to turn.
 */

#ifndef CLI_STANDARD_SESSION_H
#define CLI_STANDARD_SESSION_H

#include <common/sp.h>

class RequirementSet;
class StandardBinding;

/**
 * @brief Tells whether any turn of this session has engaged the bound standard.
 *
 * It widens the scope test for follow-ups, which refer back to a bound turn
 * instead of restating its subject.
 *
 * @return The flag; false until a turn engages the standard.
 */

bool standard_session_standard_engaged_before(void);

/**
 * @brief Sets whether the session has engaged the bound standard.
 *
 * @param engaged  The new value; false when the session is cleared.
 */

void standard_session_set_standard_engaged_before(bool engaged);

/**
 * @brief Gives what the operator read in front of the next question.
 *
 * A question may name no standard while the file it points at does. Consumed
 * by the next turn's scope decision, then cleared.
 *
 * @return The text, "" when there is none.
 */

const char *standard_session_standard_read_context(void);

/**
 * @brief Sets what the operator read in front of the next question.
 *
 * @param text  The text that was read.
 */

void standard_session_set_standard_read_context(const char *text);

/**
 * @brief Gives the clauses the previous turn of this session retrieved.
 *
 * Carried into a follow-up so that a change is not justified against clauses
 * nobody opened.
 *
 * @return The section identifiers, in sorted order; empty at the start.
 */

const Strv *standard_session_standard_prior_clauses(void);

/**
 * @brief Sets the clauses the previous turn retrieved.
 *
 * @param clauses  The section identifiers; NULL for none.
 */

void standard_session_set_standard_prior_clauses(const Strv *clauses);

/**
 * @brief Gives what the previous turn concluded.
 *
 * The first answer of a question-then-change pair is the specification the
 * change must meet.
 *
 * @return The answer, "" when there is none.
 */

const char *standard_session_standard_prior_answer(void);

/**
 * @brief Sets what the previous turn concluded.
 *
 * @param answer  The answer's text.
 */

void standard_session_set_standard_prior_answer(const char *answer);

/**
 * @brief Gives what the previous turn established, as provisions.
 *
 * Built from the evidence ledger and not from the prose, so it survives an
 * answer that was withheld.
 *
 * @return The set; a new empty one at the start.
 */

RequirementSet *standard_session_standard_prior_requirements(void);

/**
 * @brief Sets what the previous turn established.
 *
 * @param requirements  The set; NULL for a new empty one.
 */

void standard_session_set_standard_prior_requirements(RequirementSet *requirements);

/**
 * @brief Refuses a fetch that stands in for the bound standard.
 *
 * A page is a substitute for the source when its URL names it. Both sides are
 * reduced to lower-case letters and digits and matched as substrings, with
 * the standard's identity terms shorter than six characters left out.
 *
 * @param url  The URL about to be fetched.
 * @return The refusal the model reads, or "" when the fetch may proceed: no
 *         URL, no turn has engaged the standard, no usable binding, or no term
 *         found in the URL. NULL with a pending error.
 */

const char *standard_session_standard_url_refusal(const char *url);

/**
 * @brief Says on the terminal that the previous answer is this turn's specification.
 *
 * The carried answer goes into the system rules, which the terminal never
 * shows. Prints nothing unless there is a prior answer and the question asks
 * for a change.
 *
 * @param question  The operator's question.
 */

void standard_session_announce_carried_spec(const char *question);

/**
 * @brief Tells whether a question asks for a change.
 *
 * @param question  The operator's question; NULL reads as "".
 * @return The agent notes' verdict on the text.
 */

bool standard_session_is_write_request_text(const char *question);

/**
 * @brief Tells whether the machine's binding governs the session's workspace.
 *
 * A standard bound in this session always governs. A project whose
 * declaration lists its `standards` is governed by those alone; without that
 * key a registered project is governed by the active standard, and an
 * unregistered tree by none.
 *
 * @param binding  The active binding.
 * @return The answer.
 */

bool standard_session_governs_this_corpus(const StandardBinding *binding);

/**
 * @brief Tells whether the session's project is one the project declarations name.
 *
 * @return false too when the declarations cannot be loaded.
 */

bool standard_session_workspace_registered(void);

/**
 * @brief Answers standard_session_governs_this_corpus() without opening the binding.
 *
 * For where the answer does not depend on which standard it is: startup and
 * every turn ask before the binding's verification, which is slow on a large
 * one.
 *
 * @return true when a standard was bound in this session, when the project
 *         declares at least one standard, or, without that key, when the
 *         project is registered.
 */

bool standard_session_machine_binding_applies(void);

/**
 * @brief Gives the active binding, but only for a turn that engages it.
 *
 * Consumes the read context, marks the session as engaged, and announces the
 * binding on the terminal when it applies. A binding the store can no longer
 * honour is reported there and the turn is answered unbound.
 *
 * @param question  The operator's question.
 * @return The binding as a dict, with its "companions" when there are any, or
 *         NULL when the turn is unbound: test sp_err() to tell that from a
 *         failure.
 */

sp_val *standard_session_standard_binding_for(const char *question);

#endif
