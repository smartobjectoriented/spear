/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Bounded, advisory comparisons of observed command exit results.
 *
 * A comparison is not a causal verdict. A mutation generation records
 * observed effects, not the complete filesystem or environment. Nothing here
 * changes verification.
 */

#ifndef LEARNING_CAUSAL_REVIEW_H
#define LEARNING_CAUSAL_REVIEW_H

#include <common/sp.h>

class CausalReview;
class CausalReviewObservation;
class Comparison;
class ToolRecord;

/** Reasoning guidance added to the system prompt while the review is enabled. */

#define CAUSAL_REVIEW_GUIDANCE                                                                  \
	"For a nontrivial failure, reason experimentally: establish the baseline and "          \
	"the relevant acceptance check; distinguish a tool refusal or execution "               \
	"environment failure from a compiler or test result. A refused command "                \
	"did not test the source. Use the exact diagnostic and a direct, supported "            \
	"build invocation before exploring unrelated files. Identify competing causal "         \
	"hypotheses and "                                                                       \
	"predict what would distinguish them. Prefer the smallest informative probe "           \
	"and vary one factor when feasible. Reuse project rules, skills, retrieval "            \
	"and verified knowledge before guessing build commands. Preserve the actual "           \
	"check exit status: avoid a trailing echo or a pipeline that hides failure. Rerun "     \
	"the same "                                                                             \
	"relevant check after a change; distinguish observations from inferences, "             \
	"consider confounders (environment, generated artifacts, concurrent changes), "         \
	"and state what remains uncertain. Do not mistake an exit code for proof of "           \
	"the intended behavior. For straightforward tasks, work normally."

/**
 * @brief One completed command as the review saw it.
 */

class CausalReviewObservation {
public:
	const char *call_id;
	sp_val *exit_code;       /**< int; NULL when the command did not complete */
	int64_t before;          /**< mutation generation before the call */
	int64_t after;           /**< mutation generation after the call */
	const char *environment; /**< identity of the carried shell environment; may be NULL */

	/**
	 * @brief Allocates an empty observation.
	 *
	 * @return A zeroed observation.
	 */

	static CausalReviewObservation *create();
};

/**
 * @brief An observation worth a remark, with the earlier one it is compared to.
 *
 * The kind is not_executed, inconclusive_status, initial_failure,
 * repeated_failure or transition.
 */

class Comparison {
public:
	const char *kind;
	CausalReviewObservation *current;
	CausalReviewObservation *previous; /**< NULL when there is none */

	/**
	 * @brief Allocates an empty comparison.
	 *
	 * @return A zeroed comparison.
	 */

	static Comparison *create();

	/**
	 * @brief Compares the shell environment of the two observations.
	 *
	 * @return "same_snapshot", "changed_snapshot", or "unknown" when either
	 *         side has no environment identity.
	 */

	const char *environment() const;

	/**
	 * @brief Renders the comparison for the trace.
	 *
	 * @return A dict with the kind, both call ids, exit codes and generations,
	 *         and the environment comparison.
	 */

	sp_val *metadata() const;

	/**
	 * @brief Words the comparison for the model.
	 *
	 * @return The diagnostic text.
	 */

	char *diagnostic() const;
};

/**
 * @brief Limits of a causal review.
 *
 * Every field is used as given.
 */

struct causal_review_opts {
	int64_t capacity;        /**< commands remembered, at least 1; 64 by default */
	int64_t max_initial;     /**< remarks on a first failure; 2 by default */
	int64_t max_repeated;    /**< remarks on a repeated failure; 3 by default */
	int64_t max_transitions; /**< remarks on a status transition; 8 by default */
};

/**
 * @brief Remembers the last result of each command and compares the next to it.
 */

class CausalReview {
public:
	int64_t capacity;
	sp_val *limits;      /**< dict: comparison kind -> most remarks of that kind */
	sp_val *counts;      /**< dict: comparison kind -> remarks made */
	Map *seen; /**< internal: command key -> last observation, oldest first */

	/**
	 * @brief Tells whether the causal review is enabled.
	 *
	 * @return false only when SPEARKA_CAUSAL_REVIEW is "0".
	 */

	static bool enabled();

	/**
	 * @brief Recognizes the known ambiguous zero statuses of a command.
	 *
	 * Not a full shell parser: a zero status the tool itself flagged, or a
	 * command ending in a status print after ";" or "||".
	 *
	 * @param item  Record of the call.
	 * @return true when the zero exit may not belong to the intended check.
	 */

	static bool possibly_masked(const ToolRecord *item);

	/**
	 * @brief Creates a causal review.
	 *
	 * @param opts  Limits; NULL for the defaults.
	 * @return The review.
	 */

	static CausalReview *create(const struct causal_review_opts *opts);

	/**
	 * @brief Records one call and returns a comparison when one is worth a remark.
	 *
	 * Only a completed shell result with a known identity is an experiment
	 * result; a refused, cancelled or timed-out command is reported as not
	 * executed. A nonzero exit is a valid negative observation.
	 *
	 * @param item    Record of the call.
	 * @param before  Mutation generation before the call.
	 * @param after   Mutation generation after the call.
	 * @return The comparison, or NULL when there is nothing to remark or the
	 *         limit for its kind is reached.
	 */

	Comparison *observe(const ToolRecord *item, int64_t before, int64_t after);
};

#endif
