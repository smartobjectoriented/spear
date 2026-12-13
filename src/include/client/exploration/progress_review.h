/* SPDX-License-Identifier: Apache-2.0 */
/* Advisory semantic review cadence; activity counters are not progress scores. */

#ifndef EXPLORATION_PROGRESS_REVIEW_H
#define EXPLORATION_PROGRESS_REVIEW_H

#include <common/sp.h>

/** Actions between two objective reviews. */

#define PROGRESS_REVIEW_DEFAULT_INTERVAL 32

/**
 * @brief Activity counted over one review interval.
 */

struct review {
	int64_t actions;
	int64_t changes;
	int64_t successful_checks;
	int64_t failed_actions;
	int64_t outside_focus;
};

/**
 * @brief Allocates an empty review.
 *
 * @return A zeroed review.
 */

struct review *review_new(void);

/**
 * @brief Words the review for the model.
 *
 * @param self       Review.
 * @param objective  Operator objective quoted verbatim; NULL or "" omits it.
 * @return The diagnostic text.
 */

char *review_diagnostic(const struct review *self, const char *objective);

/**
 * @brief Counts actions and hands out a review every interval.
 */

struct progress_review {
	int64_t interval;
	int64_t total; /**< actions over the whole turn */
	int64_t actions;
	int64_t changes;
	int64_t checks;
	int64_t failures;
	int64_t outside;
};

/**
 * @brief Creates a review cadence.
 *
 * @param interval  Actions between two reviews, at least 2;
 *                  PROGRESS_REVIEW_DEFAULT_INTERVAL by default.
 * @return The cadence; NULL with a pending error on failure.
 * @exception ValueError when the interval is below 2.
 */

struct progress_review *progress_review_new(int64_t interval);

/**
 * @brief Records one action.
 *
 * @param self      Cadence.
 * @param changed   Whether a change was observed; false by default.
 * @param verified  Whether the action is a relevant verification; false by default.
 * @param ok        Whether the action succeeded; true by default.
 * @param outside   Whether a change fell outside the initial focus; false by default.
 * @return The review of the interval when it is complete, else NULL.
 */

struct review *progress_review_observe(struct progress_review *self, bool changed, bool verified,
				       bool ok, bool outside);

#endif
