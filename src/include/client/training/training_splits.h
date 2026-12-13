/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shared deterministic task-family splits for every training-data product.
 */

#ifndef TRAINING_TRAINING_SPLITS_H
#define TRAINING_TRAINING_SPLITS_H

#include <common/sp.h>

struct training_episode;

/**
 * @brief Percentages of the split groups that go to each split.
 */

struct split_configuration {
	int64_t train;      /**< 90 by default. */
	int64_t validation; /**< 5 by default. */
	int64_t test;       /**< 5 by default. */
};

/**
 * @brief Allocates a split configuration with the default percentages.
 *
 * Call split_configuration_validate() after changing a field.
 *
 * @return The configuration: 90 / 5 / 5.
 */

struct split_configuration *split_configuration_new(void);

/**
 * @brief Checks the percentages of a split configuration.
 *
 * @param self  The configuration.
 * @return 0; -1 with a pending error.
 * @exception ValueError when a percentage is negative or they do not total 100.
 */

int split_configuration_validate(const struct split_configuration *self);

/**
 * @brief Gives the split a group belongs to, by hash rather than by arrival order.
 *
 * Deriving it from the group id alone keeps the assignment stable as the
 * store grows: adding episodes never moves the existing ones.
 *
 * @param self            The configuration.
 * @param split_group_id  The group, as training_splits_split_group_for_episode() names it.
 * @return "train", "validation" or "test".
 */

const char *split_configuration_assign(const struct split_configuration *self,
				       const char *split_group_id);

/**
 * @brief Gives a split configuration as a dict.
 *
 * @param self  The configuration.
 * @return {"train", "validation", "test"}, in that order.
 */

sp_val *split_configuration_to_val(const struct split_configuration *self);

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

char *training_splits_split_group_for_episode(const struct training_episode *episode);

#endif
