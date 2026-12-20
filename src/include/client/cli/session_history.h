/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Conversation history on disk, its archive, trajectories and experience. */

#ifndef CLI_SESSION_HISTORY_H
#define CLI_SESSION_HISTORY_H

#include <common/sp.h>

/**
 * @brief Number of messages kept on disk; older ones rotate out.
 */

#define SESSION_HISTORY_MAX_HISTORY 80

/**
 * @brief Number of messages put back into the prompt each turn.
 */

#define SESSION_HISTORY_HISTORY_INJECT 40

/**
 * @brief Tells whether the session leaves the corpus's stored conversation alone.
 *
 * @return true when SPEARKA_FRESH is set to anything but "" and "0": the
 *         session then neither reads nor replaces the stored conversation.
 */

bool session_history_fresh_session(void);

/**
 * @brief Loads the conversation of the session's history file.
 *
 * @return A list of message dicts, the last SESSION_HISTORY_MAX_HISTORY of
 *         the file; an empty list for a fresh session, a missing file or one
 *         that does not hold a JSON list. NULL with a pending error when the
 *         file exists and cannot be read.
 * @exception OSError when the file cannot be opened or read.
 */

sp_val *session_history_load_history(void);

/**
 * @brief Writes the conversation to the session's history file.
 *
 * Keeps the last SESSION_HISTORY_MAX_HISTORY messages. Does nothing in a
 * fresh session.
 *
 * @param history  List of message dicts.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

int session_history_save_history(const sp_val *history);

/**
 * @brief Gives the permanent trace of the conversation.
 *
 * @return Path of history-archive.jsonl under the state directory.
 */

const char *session_history_archive_file(void);

/**
 * @brief Gives where /good appends its fine-tuning samples.
 *
 * @return SPEARKA_EXPERIENCE_FILE when set, else experience.jsonl under the
 *         state directory.
 */

const char *session_history_experience_file(void);

/**
 * @brief Gives the system string every fine-tuning sample carries.
 *
 * It describes the assistant the sample trains, so it belongs to the
 * deployment: a corpus builder merging its own samples with these must be
 * given the same string.
 *
 * @return SPEARKA_FT_SYSTEM when set and not empty, else the built-in text.
 */

const char *session_history_ft_system(void);

/**
 * @brief Gives where rated trajectories are appended.
 *
 * @return SPEARKA_TRAJECTORY_FILE when set, else trajectories.jsonl under the
 *         state directory.
 */

const char *session_history_trajectory_file(void);

/**
 * @brief Appends one rated trajectory, in the shape a trainer consumes.
 *
 * Failures are kept too, labelled, and so is a turn no bench judged
 * ("unrated"): filtering later is free while running a session again is not.
 *
 * @param question    The operator's request.
 * @param trajectory  The turn's steps (tool calls and their results), a list.
 * @param answer      The final answer.
 * @param verdict     "pass", "fail" or "unrated".
 * @param source      What judged it: "bench", "project_build", "change",
 *                    "answer" or "user".
 * @param task_id     Task the turn ran as; NULL when not known.
 * @return The number of lines the trajectory file now holds; -1 with a
 *         pending error.
 * @exception OSError when the file or its directory cannot be written.
 */

int64_t session_history_save_trajectory(const char *question, const sp_val *trajectory,
					const char *answer, const char *verdict,
					const char *source, const char *task_id);

/**
 * @brief Appends a validated exchange to the fine-tuning experience dataset.
 *
 * One {"messages": [system, user, assistant]} line, the shape a corpus
 * builder emits, so the two sample sources merge without translation.
 *
 * @param question  The operator's request.
 * @param answer    The answer that was rated good.
 * @return The number of lines the experience file now holds; -1 with a
 *         pending error.
 * @exception OSError when the file or its directory cannot be written.
 */

int64_t session_history_save_experience(const char *question, const char *answer);

/**
 * @brief Appends one entry to the permanent archive and indexes it.
 *
 * Append-only and timestamped: it survives the rotation of the history and
 * /clear.
 *
 * @param entry  Dict of the entry ("role", "content", ...); a "ts" key is
 *               written ahead of its own.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the archive cannot be written; also what indexing
 *            the entry raises.
 */

int session_history_archive_entry(const sp_val *entry);

#endif
