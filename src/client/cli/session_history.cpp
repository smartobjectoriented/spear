/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Conversation history on disk, its archive, trajectories and experience. */

#include <client/cli/session_history.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/cli/project_checks.h>
#include <client/cli/session_workspace.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>

/**
 * @brief Tells whether the session leaves the corpus's stored conversation alone.
 *
 * @return true when SPEARKA_FRESH is set to anything but "" and "0": the
 *         session then neither reads nor replaces the stored conversation.
 */

bool session_history_fresh_session(void)
{
	const char *value = sp_env_get("SPEARKA_FRESH", "");

	return !sp_streq(value, "") && !sp_streq(value, "0");
}

/**
 * @brief Loads the conversation of the session's history file.
 *
 * @return A list of message dicts, the last SESSION_HISTORY_MAX_HISTORY of
 *         the file; an empty list for a fresh session, a missing file or one
 *         that does not hold a JSON list. NULL with a pending error when the
 *         file exists and cannot be read.
 * @exception OSError when the file cannot be opened or read.
 */

sp_val *session_history_load_history(void)
{
	const char *path = session_workspace_history_file();
	sp_val *loaded;
	char *text;

	if (session_history_fresh_session())
		return spv_list();

	if (sp_fs_is_file(path)) {
		text = sp_fs_read_text(path);

		if (!text)
			return NULL;

		loaded = sp_json_loads(text);

		if (!loaded && sp_err()) {
			if (!sp_err_is(&JSONDecodeError))
				return NULL;

			sp_err_clear();
		} else if (spv_is_list(loaded)) {
			return spv_slice(loaded, -SESSION_HISTORY_MAX_HISTORY, SP_END);
		}
	}

	return spv_list();
}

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

int session_history_save_history(const sp_val *history)
{
	sp_val *kept;
	char *text;

	if (session_history_fresh_session())
		return 0;

	kept = spv_slice(history, -SESSION_HISTORY_MAX_HISTORY, SP_END);
	text = sp_json_dumps_ex(kept, SP_JSON_UNICODE, 2);

	if (!text)
		return -1;

	return sp_fs_write_text(session_workspace_history_file(), text);
}

/**
 * @brief Gives the permanent trace of the conversation.
 *
 * @return Path of history-archive.jsonl under the state directory.
 */

const char *session_history_archive_file(void)
{
	static const char *archive_file;

	if (!archive_file)
		archive_file = sp_fmt("%s/history-archive.jsonl", chat_settings_state_dir());

	return archive_file;
}

/**
 * @brief Gives where /good appends its fine-tuning samples.
 *
 * @return SPEARKA_EXPERIENCE_FILE when set, else experience.jsonl under the
 *         state directory.
 */

const char *session_history_experience_file(void)
{
	static const char *experience_file;

	if (!experience_file)
		experience_file = sp_env_get("SPEARKA_EXPERIENCE_FILE",
					     sp_fmt("%s/experience.jsonl",
						    chat_settings_state_dir()));

	return experience_file;
}

/**
 * @brief Gives the system string every fine-tuning sample carries.
 *
 * It describes the assistant the sample trains, so it belongs to the
 * deployment: a corpus builder merging its own samples with these must be
 * given the same string.
 *
 * @return SPEARKA_FT_SYSTEM when set and not empty, else the built-in text.
 */

const char *session_history_ft_system(void)
{
	const char *value = sp_env_get("SPEARKA_FT_SYSTEM", NULL);

	if (!sp_empty(value))
		return value;

	return "You are a coding assistant for this project's source tree and build "
	       "system. Answer precisely and concisely, using the project's real "
	       "procedures and paths.";
}

/**
 * @brief Gives where rated trajectories are appended.
 *
 * @return SPEARKA_TRAJECTORY_FILE when set, else trajectories.jsonl under the
 *         state directory.
 */

const char *session_history_trajectory_file(void)
{
	static const char *trajectory_file;

	if (!trajectory_file)
		trajectory_file = sp_env_get("SPEARKA_TRAJECTORY_FILE",
					     sp_fmt("%s/trajectories.jsonl",
						    chat_settings_state_dir()));

	return trajectory_file;
}

/**
 * @brief Appends one JSON line to a file and counts the lines it then holds.
 *
 * @param path    The file.
 * @param sample  The record to append.
 * @return The number of lines in the file; -1 with a pending error.
 * @exception OSError when the file cannot be written or read back.
 */

static int64_t append_and_count(const char *path, const sp_val *sample)
{
	Strv *lines;
	char *line = sp_json_dumps_ex(sample, SP_JSON_UNICODE, -1);

	if (!line)
		return -1;

	if (sp_fs_append_text(path, sp_cat(line, "\n", NULL)) < 0)
		return -1;

	lines = sp_fs_read_lines(path, true);

	if (!lines)
		return -1;

	return (int64_t)lines->len;
}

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
					const char *source, const char *task_id)
{
	const char *path = session_history_trajectory_file();
	char *timestamp = Datetime::now_iso(true, NULL);
	sp_val *sample;

	if (!timestamp)
		return -1;

	sample = spv_dict_of("timestamp", spv_str(timestamp),
			     "verdict", verdict ? spv_str(verdict) : NULL,
			     "source", source ? spv_str(source) : NULL,
			     "project", spv_str(session_workspace_project()),
			     "task_id", task_id ? spv_str(task_id) : NULL,
			     "bench", project_checks_project_bench(),
			     "question", question ? spv_str(question) : NULL,
			     "steps", spv_copy(trajectory),
			     "answer", answer ? spv_str(answer) : NULL,
			     NULL);

	if (sp_fs_makedirs(sp_path_dirname(path), 0777, true) < 0)
		return -1;

	return append_and_count(path, sample);
}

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

int64_t session_history_save_experience(const char *question, const char *answer)
{
	const char *path = session_history_experience_file();
	const char *directory = sp_path_dirname(path);
	sp_val *sample;

	sample = spv_dict_of("messages", spv_list_of(3,
		spv_dict_of("role", spv_str("system"),
			    "content", spv_str(session_history_ft_system()), NULL),
		spv_dict_of("role", spv_str("user"),
			    "content", question ? spv_str(question) : NULL, NULL),
		spv_dict_of("role", spv_str("assistant"),
			    "content", answer ? spv_str(answer) : NULL, NULL)),
		NULL);

	if (sp_fs_makedirs(sp_or(directory, "."), 0777, true) < 0)
		return -1;

	return append_and_count(path, sample);
}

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

int session_history_archive_entry(const sp_val *entry)
{
	char *ts = Datetime::now_iso(false, "seconds");
	sp_val *rec;
	char *line;

	if (!ts)
		return -1;

	rec = spv_dict_of("ts", spv_str(ts), NULL);
	spv_update(rec, entry);
	line = sp_json_dumps_ex(rec, SP_JSON_UNICODE, -1);

	if (!line)
		return -1;

	if (sp_fs_append_text(session_history_archive_file(), sp_cat(line, "\n", NULL)) < 0)
		return -1;

	corpus_search_archive_index(rec);
	SP_PROPAGATE(-1);

	return 0;
}
