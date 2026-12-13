/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a bound answer may say about compliance, checked against what it read.
 *
 * No deterministic layer can decide whether code satisfies a clause; that
 * takes reading the code. What can be decided is whether the turn is entitled
 * to the sentence at all:
 *
 *     scoped     Rule 8.4.1.1-2 is satisfied: the encoder sets exactly one bit
 *     unscoped   the implementation correctly follows the specification
 *
 * The first names a clause and a fact. The second quantifies over the whole
 * standard, which no finite set of retrievals establishes. So an affirmative
 * verdict survives only when it names a clause, that clause was retrieved
 * this turn, and its subject is not the standard or the implementation as a
 * whole.
 *
 * An unscoped sentence is replaced, not removed: an answer with its
 * conclusion cut reads as approval by silence. The replacement is built from
 * the turn's own ledger of what was read. Affirmative verdicts only: a wrong
 * "not compliant" costs a re-read, a wrong "compliant" costs a deployment.
 *
 * This is a floor on entitlement, not a proof of anything: a scoped, cited
 * and false verdict passes untouched.
 */

#ifndef EVIDENCE_CONFORMANCE_GUARD_H
#define EVIDENCE_CONFORMANCE_GUARD_H

#include <common/sp.h>

struct sp_re;
struct provision_key;
struct provision_ledger;

/**
 * @brief Finding kind: an affirmative verdict that names no clause, or the whole.
 */

#define CONFORMANCE_GUARD_UNSCOPED_VERDICT "UNSCOPED_VERDICT"

/**
 * @brief Finding kind: an affirmative verdict on a clause the turn never retrieved.
 */

#define CONFORMANCE_GUARD_UNREAD_CLAUSE "UNREAD_CLAUSE"

/**
 * @brief Builds the pattern of a sentence naming the bound standard itself, whole.
 *
 * "compliant with <standard>", "follows the <standard> specification": the
 * names come from the binding, never from a list.
 *
 * @param binding  The binding: a dict carrying "standard_id", "revision" and
 *                 optionally "companions", or an opaque pointer to the
 *                 operator plane's binding object; NULL for none.
 * @return The compiled pattern; with no binding, or one that yields no name,
 *         a pattern that matches nothing. NULL with a pending error on failure.
 */

struct sp_re *conformance_guard_bare_standard(const sp_val *binding);

/**
 * @brief Gives the names this standard goes by, as one alternation, longest first.
 *
 * Each name is spelled loosely, so the writer's punctuation does not decide
 * the match. Shared by the guards that ask whether a sentence claims
 * conformance to the standard and whether a sentence speaks for it, so both
 * recognise the same subject.
 *
 * @param binding  The binding, as for conformance_guard_bare_standard().
 * @return The alternation, as pattern source; "" without a usable name.
 */

const char *conformance_guard_standard_names(const sp_val *binding);

/**
 * @brief Tells whether the bound standard is what a sentence claims conformance to.
 *
 * "conforms to <standard>, see Rule 8.4.1.1-2" claims the whole document.
 * "Rule 8.4.1.1-2 of <standard> is satisfied" claims the rule, and names the
 * standard only to say which rule it is. The difference is positional: in
 * the second, a clause identifier ends immediately before the name.
 *
 * @param sentence  Sentence to read; NULL reads as "".
 * @param pattern   Pattern from conformance_guard_bare_standard().
 * @return true when one match of the pattern is not preceded by a clause identifier.
 */

bool conformance_guard_names_standard_as_object(const char *sentence,
						const struct sp_re *pattern);

/**
 * @brief Collects the section numbers named in a text, as the standard numbers them.
 *
 * "Rule 8.4.1.1-2", "§8.4", "Section 8.3.1.5", "Table 8.4.1-1": the section
 * part alone is kept, without the rule suffix.
 *
 * @param text  Text to read; NULL reads as "".
 * @return The set of sections.
 */

struct sp_set *conformance_guard_clauses_in(const char *text);

/**
 * @brief Exactly the clauses the tools put in front of the model this turn.
 */

struct clause_ledger {
	struct sp_set *sections;		/**< Section numbers, e.g. "8.4.1.1". */
	struct provision_ledger *provisions;	/**< The provisions retrieved, one by one. */
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct clause_ledger *clause_ledger_new(void);

/**
 * @brief Reads one tool result.
 *
 * Sections come from the payload's own metadata first -- the retrieval names
 * its section -- and from clause identifiers in the text second. Nothing is
 * derived, and the payload is not modified.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result; anything but a dict contributes nothing.
 * @param text     The result as the model was shown it; NULL or "" for none.
 * @return `self`; NULL with a pending error on failure.
 */

struct clause_ledger *clause_ledger_observe(struct clause_ledger *self, const sp_val *payload,
					    const char *text);

/**
 * @brief Tells whether this very provision was retrieved.
 *
 * Provision-level grounding. clause_ledger_covers() is section-level and
 * must never stand in for this: a section holds many provisions.
 *
 * @param self  Ledger to ask.
 * @param key   Printed citation key of the provision.
 * @return true when the label was retrieved and names one declaration.
 */

bool clause_ledger_covers_provision(const struct clause_ledger *self, struct provision_key *key);

/**
 * @brief Lists every provision kind retrieved under one section and ordinal.
 *
 * @param self     Ledger to ask.
 * @param section  Section number.
 * @param ordinal  Ordinal within the section, an int; NULL for none.
 * @return The kinds, sorted.
 */

struct sp_strv *clause_ledger_kinds_sharing(const struct clause_ledger *self,
					    const char *section, const sp_val *ordinal);

/**
 * @brief Tells whether a retrieval backs a verdict on this section.
 *
 * A retrieval of §8.4.1 covers a verdict on Rule 8.4.1-2, and one of
 * §8.4.1.1 covers a verdict on §8.4.1; a retrieval of the parent §8.4 alone
 * does not cover a child clause, because the child's text was never in front
 * of the model.
 *
 * @param self     Ledger to ask.
 * @param section  Section number.
 * @return true when the section, or one below it, was read.
 */

bool clause_ledger_covers(const struct clause_ledger *self, const char *section);

/**
 * @brief Tells whether any section was read.
 *
 * @param self  Ledger to ask.
 * @return true when the ledger holds a section.
 */

bool clause_ledger_knows_anything(const struct clause_ledger *self);

/**
 * @brief Finds every affirmative verdict the turn is not entitled to.
 *
 * @param answer   Answer to read; NULL reads as "".
 * @param ledger   Clauses read this turn.
 * @param binding  The binding, as for conformance_guard_bare_standard().
 * @return A list of dicts, in sentence order: "kind"
 *         (CONFORMANCE_GUARD_UNSCOPED_VERDICT or CONFORMANCE_GUARD_UNREAD_CLAUSE),
 *         "sentence" and "clauses", the sorted sections concerned. NULL with
 *         a pending error on failure.
 */

sp_val *conformance_guard_findings(const char *answer, const struct clause_ledger *ledger,
				   const sp_val *binding);

/**
 * @brief Replaces each unentitled verdict, once, by the record of what was read.
 *
 * A second unentitled sentence is cut rather than repeating the record.
 *
 * @param answer       Answer to clean; NULL reads as "".
 * @param ledger       Clauses read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @param binding      The binding, as for conformance_guard_bare_standard().
 * @param replaced     Receives the sentences taken out, in order; may be NULL.
 * @return The cleaned answer, or the answer unchanged when it holds no such
 *         verdict; NULL with a pending error on failure.
 */

const char *conformance_guard_sanitize(const char *answer, const struct clause_ledger *ledger,
				       const char *standard_id, const char *revision,
				       const sp_val *binding, struct sp_strv **replaced);

/**
 * @brief What conformance_guard_guard() decided.
 */

struct conformance_guard_guard_result {
	const char *answer;		/**< The answer to show; the caller's own when !fired. */
	sp_val *findings;		/**< As conformance_guard_findings(); empty when !fired. */
	struct sp_strv *replaced;	/**< Sentences taken out; empty when !fired. */
	bool fired;			/**< The answer held an unentitled verdict. */
};

/**
 * @brief Gives the answer, or the same answer without its unentitled verdicts.
 *
 * @param answer       Answer to guard; handed back untouched, NULL included,
 *                     when nothing is found.
 * @param ledger       Clauses read this turn.
 * @param standard_id  Name of the bound standard; NULL or "" when unknown.
 * @param revision     Its revision; NULL or "" when unknown.
 * @param binding      The binding, as for conformance_guard_bare_standard().
 * @return The decision; NULL with a pending error on failure.
 */

struct conformance_guard_guard_result *conformance_guard_guard(const char *answer,
								const struct clause_ledger *ledger,
								const char *standard_id,
								const char *revision,
								const sp_val *binding);

#endif
