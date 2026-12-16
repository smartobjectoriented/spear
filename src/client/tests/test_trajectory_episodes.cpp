/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Checks of trajectory_episodes: conversion of trajectory rows to episodes.
 */

#include <common/sp_test.h>
#include <client/training/sft_dataset.h>
#include <client/tests/training_fixture.h>

/**
 * @brief Identifiers, eligibility and the canonical form match the reference.
 */

static void test_episodes(void)
{
	Vec *episodes = training_fixture_episodes();
	const TrainingEpisode *gamma;

	SP_EXPECT(episodes != NULL);
	SP_EXPECT_STR(((TrainingEpisode *)episodes->items[0])->episode_id,
		      "t-alpha-0c1a4e460dd41ac1");
	SP_EXPECT_STR(((TrainingEpisode *)episodes->items[2])->episode_id,
		      "t-beta--857e751071840823");
	SP_EXPECT_STR(spv_as_str(spv_get(((TrainingEpisode *)episodes->items[1])
					 ->training_metadata, "eligibility")),
		      "failure_trajectory");
	SP_EXPECT_STR(spv_as_str(spv_get(((TrainingEpisode *)episodes->items[4])
					 ->training_metadata, "eligibility")),
		      "incomplete");
	gamma = static_cast<const TrainingEpisode*>(episodes->items[3]);
	SP_EXPECT_INT(gamma->turns->len, 3);
	SP_EXPECT_STR(((TrainingTurn *)gamma->turns->items[1])->tool_view_hash,
		      "2ac1793b401a7d86b519f2cc1f3848332116cd6c3b60a6963ae4bde2b5efcad4");
	SP_EXPECT_STR(sft_dataset_hash(gamma->to_val()),
		      "29188399e788828dbfa05b1db9f75014735a443927a375fe022d468dcda4c8b8");
}

/**
 * @brief Identifiers keep non-ASCII letters and are cut at 40 code points.
 */

static void test_episode_id(void)
{
	sp_val *row = spv_dict_of("task_id", spv_str("Ünï/çödé — xÜnï/çödé — xÜnï/çödé — x"),
				  NULL);

	SP_EXPECT_STR(trajectory_episodes_episode_id_for(row, 7),
		      "Ünï-çödé---xÜnï-çödé---xÜnï-çödé---x-ae7a3652fa7139c8");
}

/**
 * @brief Rows without an answer or with an unknown verdict are refused.
 */

static void test_errors(void)
{
	SP_EXPECT(!trajectory_episodes_episode_from_row(spv_dict_of("question", spv_str("q"),
								    NULL), NULL));
	SP_EXPECT(sp_err_is(&TrajectoryConversionError));
	SP_EXPECT_STR(sp_err_msg(), "a trajectory row must carry an answer");
	sp_err_clear();
	SP_EXPECT(!trajectory_episodes_episode_from_row(
		spv_dict_of("question", spv_str("q"), "answer", spv_str("a"),
			    "verdict", spv_str("maybe"), NULL), NULL));
	SP_EXPECT_STR(sp_err_msg(), "unknown verdict: 'maybe'");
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
	SP_RUN(test_episodes);
	SP_RUN(test_episode_id);
	SP_RUN(test_errors);

	return sp_test_report();
}
