/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Advisory semantic review cadence; activity counters are not progress scores. */

#ifndef EXPLORATION_PROGRESS_REVIEW_H
#define EXPLORATION_PROGRESS_REVIEW_H

#include <common/sp.h>

class ProgressReview;
class Review;

/** Actions between two objective reviews. */

#define PROGRESS_REVIEW_DEFAULT_INTERVAL 32

/**
 * @brief Activity counted over one review interval.
 */

class Review {
public:
	int64_t actions;
	int64_t changes;
	int64_t successful_checks;
	int64_t failed_actions;
	int64_t outside_focus;

	/**
	 * @brief Allocates an empty review.
	 *
	 * @return A zeroed review.
	 */

	static Review *create();

	/**
	 * @brief Words the review for the model.
	 *
	 * @param objective  Operator objective quoted verbatim; NULL or "" omits it.
	 * @return The diagnostic text.
	 */

	char *diagnostic(const char *objective) const;
};

/**
 * @brief Counts actions and hands out a review every interval.
 */

class ProgressReview {
public:
	int64_t interval;
	int64_t total; /**< actions over the whole turn */
	int64_t actions;
	int64_t changes;
	int64_t checks;
	int64_t failures;
	int64_t outside;

	/**
	 * @brief Creates a review cadence.
	 *
	 * @param interval  Actions between two reviews, at least 2;
	 *                  PROGRESS_REVIEW_DEFAULT_INTERVAL by default.
	 * @return The cadence; NULL with a pending error on failure.
	 * @exception ValueError when the interval is below 2.
	 */

	static ProgressReview *create(int64_t interval);

	/**
	 * @brief Records one action.
	 *
	 * @param changed   Whether a change was observed; false by default.
	 * @param verified  Whether the action is a relevant verification; false by default.
	 * @param ok        Whether the action succeeded; true by default.
	 * @param outside   Whether a change fell outside the initial focus; false by default.
	 * @return The review of the interval when it is complete, else NULL.
	 */

	Review *observe(bool changed, bool verified, bool ok, bool outside);
};

#endif
