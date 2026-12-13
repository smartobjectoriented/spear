/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Checks of training_splits: split groups and split assignment.
 */

#include <common/sp_test.h>
#include <client/training/training_splits.h>
#include <client/tests/training_fixture.h>

/**
 * @brief Two attempts at one task share a group; the other tasks get their own.
 */

static void test_split_groups(void)
{
	struct sp_vec *episodes = training_fixture_episodes();

	SP_EXPECT(episodes != NULL);
	SP_EXPECT_STR(training_splits_split_group_for_episode(static_cast<const struct training_episode*>(episodes->items[0])),
		      "split_f1c846e942149b816ce306b77cb7cda2");
	SP_EXPECT_STR(training_splits_split_group_for_episode(static_cast<const struct training_episode*>(episodes->items[1])),
		      "split_f1c846e942149b816ce306b77cb7cda2");
	SP_EXPECT_STR(training_splits_split_group_for_episode(static_cast<const struct training_episode*>(episodes->items[2])),
		      "split_b0da04101d0e0dad3499abc606338b3e");
	SP_EXPECT_STR(training_splits_split_group_for_episode(static_cast<const struct training_episode*>(episodes->items[4])),
		      "split_5bbf8f91f22737d10b2863366f63c49c");
}

/**
 * @brief The assignment is the reference's, bucket for bucket.
 */

static void test_assign(void)
{
	struct split_configuration *config = split_configuration_new();

	SP_EXPECT_STR(split_configuration_assign(config, "g0"), "train");
	SP_EXPECT_STR(split_configuration_assign(config, "g5"), "test");
	SP_EXPECT_STR(split_configuration_assign(config, "g24"), "test");
	SP_EXPECT_STR(split_configuration_assign(config, "g29"), "validation");
	SP_EXPECT_STR(sp_json_dumps_ex(split_configuration_to_val(config), SP_JSON_SORT_KEYS |
							   SP_JSON_COMPACT, -1),
		      "{\"test\":5,\"train\":90,\"validation\":5}");
}

/**
 * @brief Percentages that do not total 100 are refused.
 */

static void test_validate(void)
{
	struct split_configuration *config = split_configuration_new();

	SP_EXPECT_INT(split_configuration_validate(config), 0);
	config->test = 4;
	SP_EXPECT_INT(split_configuration_validate(config), -1);
	SP_EXPECT(sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "split percentages must total 100");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_split_groups);
	SP_RUN(test_assign);
	SP_RUN(test_validate);

	return sp_test_report();
}
