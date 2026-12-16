/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What the harness records at usage time, in the shape the trainers consume.
 *
 * The chat front end appends one row per turn to trajectories.jsonl: the
 * question, the tool calls with their arguments and results, the answer and
 * the verdict the project's own build and tests produced. The dataset
 * builders consume canonical episodes. This module turns the first into the
 * second, as a pure function of a recorded row: no model is asked anything,
 * no file of the tree is consulted, and a row that cannot be converted
 * faithfully is refused rather than guessed at.
 *
 * A row becomes an episode with one turn per assistant emission, each
 * carrying the context as it stood before that emission. Only the last
 * turn, the one that answered, is a primary candidate.
 *
 * The verdict becomes the eligibility: "pass" a positive candidate, "fail" a
 * failure trajectory, and "unrated" an incomplete episode, because work that
 * nothing judged is unmeasured, not wrong.
 */

#ifndef TRAINING_TRAJECTORY_EPISODES_H
#define TRAINING_TRAJECTORY_EPISODES_H

#include <common/sp.h>
#include <client/training/training_data.h>

/**
 * @brief How many characters of a tool result an episode carries.
 *
 * The recorder already truncates; this is the second bound, applied where
 * the trainer reads, so a long result cannot dominate a sample's context.
 */

#define TRAJECTORY_EPISODES_RESULT_LIMIT 4000

/**
 * @brief A recorded row that cannot be converted faithfully.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(TrajectoryConversionError);

/**
 * @brief Gives what a recorded verdict licenses.
 *
 * @param verdict      "pass", "fail" or "unrated".
 * @param eligibility  Receives the eligibility.
 * @return False when the verdict is not a recorded one.
 */

bool trajectory_episodes_eligibility_by_verdict(const char *verdict,
						enum training_eligibility *eligibility);

/**
 * @brief Gives a stable identifier for a recorded row.
 *
 * It comes from the row's content, so converting the same file twice writes
 * the same episodes. The task id alone will not do: a session answers many
 * turns under one task.
 *
 * @param row    The recorded row, a dict.
 * @param index  Position of the row in its file.
 * @return The sanitised task id, at most 40 characters, a dash and 16 hex
 *         digits; NULL with a pending error.
 * @exception TrajectoryConversionError when the row's steps are not a list of
 *            dicts that each name a tool.
 * @exception AttributeError when row is not a dict.
 */

char *trajectory_episodes_episode_id_for(const sp_val *row, int64_t index);

/**
 * @brief Optional arguments of trajectory_episodes_episode_from_row().
 */

struct trajectory_episodes_episode_from_row_opts {
	const char *system;         /**< System prompt of every turn; NULL for "". */
	const char *session_id;     /**< NULL when none. */
	const char *timestamp;      /**< NULL or "" for the row's own timestamp. */
	int64_t index;              /**< Position of the row in its file, 0 by default. */
	const sp_val *tool_schemas; /**< Dict: tool name -> {"description", "input_schema"}. */
};

/**
 * @brief Converts one recorded turn to a canonical training episode.
 *
 * @param row   The recorded row.
 * @param opts  Optional arguments; NULL for the defaults.
 * @return The episode; NULL with a pending error.
 * @exception TrajectoryConversionError when row is not a dict, carries no
 *            question or answer, has malformed steps or an unknown verdict.
 */

TrainingEpisode *trajectory_episodes_episode_from_row(
	const sp_val *row, const struct trajectory_episodes_episode_from_row_opts *opts);

/**
 * @brief One line of a trajectories file, as trajectory_episodes_rows_from_file() reads it.
 */

struct trajectory_episodes_rows_from_file_result {
	sp_val *row;       /**< The parsed line; NULL when it did not parse. */
	const char *error; /**< "line <n>: <reason>"; NULL when the line parsed. */
};

/**
 * @brief Reads every non-blank line of a trajectories file, in order.
 *
 * Rows rather than episodes, because the promotion policy's redaction has to
 * see a row before it is shaped. A malformed line is reported rather than
 * fatal: the file is appended to by a live session, and one bad line must
 * not cost the rest of the history. Invalid UTF-8 is replaced.
 *
 * @param path  The trajectories.jsonl file.
 * @return struct trajectory_episodes_rows_from_file_result *; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 */

Vec *trajectory_episodes_rows_from_file(const char *path);

/**
 * @brief One line of a trajectories file, as trajectory_episodes_episodes_from_file() converts it.
 */

struct trajectory_episodes_episodes_from_file_result {
	TrainingEpisode *episode; /**< NULL when the line was not converted. */
	const char *error;                /**< "line <n>: <reason>"; NULL when it was. */
};

/**
 * @brief Converts every non-blank line of a trajectories file, in order.
 *
 * A line that does not parse or cannot be converted is reported rather than
 * fatal. Each row is converted with its zero-based line number as index.
 *
 * @param path          The trajectories.jsonl file.
 * @param system        System prompt of every turn; NULL for "".
 * @param session_id    NULL when none.
 * @param tool_schemas  Dict: tool name -> {"description", "input_schema"}; NULL for none.
 * @return struct trajectory_episodes_episodes_from_file_result *; NULL with a
 *         pending error.
 * @exception OSError when the file cannot be read.
 */

Vec *trajectory_episodes_episodes_from_file(const char *path, const char *system,
						      const char *session_id,
						      const sp_val *tool_schemas);

#endif
