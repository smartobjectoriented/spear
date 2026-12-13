/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Whether a round of navigation added anything, and what to say when it stops.
 *
 * Progress is decided by comparing what a result establishes against what the
 * session has already seen: source ids, fetched units, resolved structures,
 * the normative facts a requirement states, the labels a structure settles or
 * leaves open, and citations. Wording, ordering and the route taken to the
 * same evidence are not progress. Nothing here asks a model anything.
 *
 * The second half is what to say on the way out: the accumulated evidence is
 * rendered into a bounded conclusion -- what was found, what was asked for
 * and remains open, and an explicit statement that the retrieved evidence
 * does not settle it.
 */

#ifndef EVIDENCE_EVIDENCE_PROGRESS_H
#define EVIDENCE_EVIDENCE_PROGRESS_H

#include <common/sp.h>

struct evidence_ledger;

/**
 * @brief Why navigation stopped: nothing new was found, or the rounds ran out.
 */

#define EVIDENCE_PROGRESS_EXHAUSTED "EVIDENCE_EXHAUSTION"
#define EVIDENCE_PROGRESS_BUDGET "ROUND_BUDGET"

/**
 * @brief Consecutive rounds establishing nothing new before retrieval is exhausted.
 *
 * One repeat is ordinary navigation, and stopping there would cut off a
 * session that was about to find something.
 */

#define EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT 3

/**
 * @brief Gives the tools whose results count as evidence.
 *
 * @return "standard.search", "standard.fetch", "standard.get_structure" and
 *         "standard.cite", in that order; shared, never modified.
 */

const struct sp_strv *evidence_progress_evidence_tools(void);

/**
 * @brief Gives what one result establishes, as strings two rounds can compare.
 *
 * Derived from the result, never from its presentation: the same unit reached
 * by search and then by fetch signs the same, and a payload that differs only
 * in ordering or wrapper metadata signs identically. The payload is not
 * modified.
 *
 * @param name     Tool that produced the result.
 * @param text     The result as text; NULL reads as "".
 * @param payload  The result as a value; only source ids are read from the
 *                 text when it is not a dict or carries an "error".
 * @param ledger   Evidence ledger a standard.get_structure result is observed
 *                 into, to sign what it newly settles or leaves open; NULL
 *                 for none.
 * @return The signature: "source:", "structure:", "unit:", "fact:",
 *         "established:", "unresolved:" and "citation:" entries.
 */

struct sp_set *evidence_progress_evidence_signature(const char *name, const char *text,
						    sp_val *payload,
						    struct evidence_ledger *ledger);

/**
 * @brief What the session has established, and how long since that last grew.
 */

struct progress_tracker {
	struct sp_set *seen;             /**< Every signature entry seen so far. */
	int64_t consecutive_no_progress; /**< Evidence rounds in a row that added nothing. */
	sp_val *by_round;                /**< List of one dict per evidence round. */
	int64_t evidence_rounds;         /**< Rounds that used an evidence tool. */
};

/**
 * @brief Creates a tracker that has seen nothing.
 *
 * @return The tracker.
 */

struct progress_tracker *progress_tracker_new(void);

/**
 * @brief Records one round's results.
 *
 * Any new evidence puts the no-progress counter back to zero, so the policy
 * can never stop a session that is still finding normative material.
 *
 * @param self         The tracker.
 * @param round_index  Number of the round, recorded in `by_round`.
 * @param results      List of `[name, text, payload]` lists, one per tool result.
 * @param ledger       Evidence ledger, as for
 *                     evidence_progress_evidence_signature(); NULL for none.
 * @return Whether the round added evidence; true as well for a round that
 *         used no evidence tool, which is not counted.
 */

bool progress_tracker_observe_round(struct progress_tracker *self, int64_t round_index,
				    const sp_val *results, struct evidence_ledger *ledger);

/**
 * @brief Tells whether retrieval has stopped establishing anything.
 *
 * @param self  The tracker.
 * @return true once EVIDENCE_PROGRESS_NO_PROGRESS_LIMIT rounds in a row added nothing.
 */

bool progress_tracker_exhausted(const struct progress_tracker *self);

/**
 * @brief Tells whether the loop should stop for exhaustion.
 *
 * Exactly the situation this policy exists for: a bound turn with no answer
 * yet, that used an evidence tool, and whose retrieval is exhausted.
 *
 * @param tracker  The turn's tracker.
 * @param bound    Whether a standard is bound; true by default.
 * @param answer   The answer so far; NULL reads as "".
 * @param calls    List of call dicts, each with a "tool" key; NULL reads as empty.
 * @return true when the loop should stop.
 */

bool evidence_progress_should_terminate(const struct progress_tracker *tracker, bool bound,
					const char *answer, const sp_val *calls);

/**
 * @brief Renders a grounded ending: what was read, what stayed open, and what follows.
 *
 * Deterministic, and built only from what the session actually retrieved. It
 * states no position, no range and no width that the evidence did not.
 *
 * @param question  The user's question; NULL reads as "".
 * @param ledger    The turn's evidence ledger.
 * @param tracker   The turn's tracker.
 * @param reason    EVIDENCE_PROGRESS_EXHAUSTED (the default, also for NULL) or
 *                  EVIDENCE_PROGRESS_BUDGET.
 * @param rounds    Rounds of retrieval made; 0 by default.
 * @param sources   Source ids read; NULL reads as none.
 * @return The text.
 */

char *evidence_progress_bounded_absence(const char *question, const struct evidence_ledger *ledger,
					const struct progress_tracker *tracker, const char *reason,
					int64_t rounds, const struct sp_strv *sources);

#endif
