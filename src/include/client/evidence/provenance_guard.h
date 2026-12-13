/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Where an answer says its evidence came from, checked against where it came from.
 *
 * A citation is the part of an answer a reader is least able to check, and a
 * fabricated one reaches the reader looking exactly like provenance. The rule
 * is not that a path looks wrong; it is that the tools never produced it. The
 * check is turn-local: a provenance value may appear in the answer only if it
 * appeared in a tool result this turn.
 *
 * Removal is surgical. A fabricated reference is deleted, never substituted:
 * replacing it with a guessed one would be the same fault in a better
 * disguise.
 */

#ifndef EVIDENCE_PROVENANCE_GUARD_H
#define EVIDENCE_PROVENANCE_GUARD_H

#include <common/sp.h>

/**
 * @brief The kinds of finding, as stored under "kind".
 */

#define PROVENANCE_GUARD_FABRICATED_SOURCE_ID "FABRICATED_SOURCE_ID"
#define PROVENANCE_GUARD_FABRICATED_URL "FABRICATED_URL"
#define PROVENANCE_GUARD_FABRICATED_PATH "FABRICATED_PATH"

/**
 * @brief Exactly what the tools put in front of the model this turn.
 */

struct provenance_ledger {
	struct sp_set *source_ids; /**< Store identifiers of every family issued. */
	struct sp_set *urls;
	struct sp_set *paths;      /**< Absolute paths, of either platform's spelling. */
};

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct provenance_ledger *provenance_ledger_new(void);

/**
 * @brief Records one tool result, verbatim.
 *
 * Nothing is derived from it: if the tool did not print a value, the session
 * never saw it.
 *
 * @param self  The ledger.
 * @param text  The result; NULL or "" records nothing.
 * @return `self`.
 */

struct provenance_ledger *provenance_ledger_observe(struct provenance_ledger *self,
						    const char *text);

/**
 * @brief Tells whether a tool result carried this value.
 *
 * @param self   The ledger.
 * @param value  An identifier, a URL or a path.
 * @return true when it is in one of the three sets.
 */

bool provenance_ledger_knows(const struct provenance_ledger *self, const char *value);

/**
 * @brief Gives every provenance value the answer states that the tools did not.
 *
 * Punctuation that merely follows a reference is not part of it.
 *
 * @param answer  The answer; NULL reads as "".
 * @param ledger  The turn's ledger.
 * @return A list of dicts with "kind", "value" and "span" (`[start, end]` in
 *         code points), sorted by span.
 */

sp_val *provenance_guard_findings(const char *answer, const struct provenance_ledger *ledger);

/**
 * @brief Gives the answer with its ungrounded references removed and nothing else.
 *
 * A link to a fabricated target keeps its visible text, which is where the
 * real citation usually is; a bare fabricated value is cut. No replacement is
 * ever supplied.
 *
 * @param answer    The answer; NULL reads as "".
 * @param ledger    The turn's ledger.
 * @param removed   Receives the values removed, sorted, each once. May be NULL.
 * @param retained  Receives the known identifiers the result still carries,
 *                  sorted; empty when nothing was removed. May be NULL.
 * @return The cleaned text; the answer unchanged when it had no finding.
 */

char *provenance_guard_sanitize(const char *answer, const struct provenance_ledger *ledger,
				struct sp_strv **removed, struct sp_strv **retained);

/**
 * @brief Gives the answer, or the same answer without its invented provenance.
 *
 * @param answer    The answer; may be NULL.
 * @param ledger    The turn's ledger.
 * @param problems  Receives the findings, as provenance_guard_findings()
 *                  gives them; an empty list when there is none.
 * @param removed   Receives the values removed, sorted; empty when there is none.
 * @param fired     Receives whether anything was found.
 * @return The cleaned text when something was found, else `answer` itself.
 */

const char *provenance_guard_guard(const char *answer, const struct provenance_ledger *ledger,
				   sp_val **problems, struct sp_strv **removed, bool *fired);

#endif
