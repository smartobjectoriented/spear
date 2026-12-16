/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Shared deterministic task-family splits for every training-data product.
 */

#ifndef TRAINING_TRAINING_SPLITS_H
#define TRAINING_TRAINING_SPLITS_H

#include <common/sp.h>

class SplitConfiguration;
class TrainingEpisode;

/**
 * @brief Percentages of the split groups that go to each split.
 */

class SplitConfiguration {
public:
	int64_t train;      /**< 90 by default. */
	int64_t validation; /**< 5 by default. */
	int64_t test;       /**< 5 by default. */

	/**
	 * @brief Allocates a split configuration with the default percentages.
	 *
	 * Call SplitConfiguration::validate() after changing a field.
	 *
	 * @return The configuration: 90 / 5 / 5.
	 */

	static SplitConfiguration *create();

	/**
	 * @brief Checks the percentages of a split configuration.
	 *
	 * @return 0; -1 with a pending error.
	 * @exception ValueError when a percentage is negative or they do not total 100.
	 */

	int validate() const;

	/**
	 * @brief Gives the split a group belongs to, by hash rather than by arrival order.
	 *
	 * Deriving it from the group id alone keeps the assignment stable as the
	 * store grows: adding episodes never moves the existing ones.
	 *
	 * @param split_group_id  The group, as training_splits_split_group_for_episode() names it.
	 * @return "train", "validation" or "test".
	 */

	const char *assign(const char *split_group_id) const;

	/**
	 * @brief Gives a split configuration as a dict.
	 *
	 * @return {"train", "validation", "test"}, in that order.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Names the family an episode belongs to; a family shares one split.
 *
 * The family is the project, the workspace, the fixture and the task text
 * with its paths, hex identifiers and redaction markers normalised away, so
 * near-identical work never lands either side of the train/test boundary.
 *
 * @param episode  The episode.
 * @return "split_" followed by 32 hex digits.
 */

char *training_splits_split_group_for_episode(const TrainingEpisode *episode);

#endif
