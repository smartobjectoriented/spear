/* SPDX-License-Identifier: Apache-2.0 */
/* Conversation history on disk, its archive, trajectories and experience. */

#include "cli/session_history.h"

#include "cli/chat_settings.h"
#include "cli/corpus_search.h"
#include "cli/project_checks.h"
#include "cli/session_workspace.h"
#include "sp_fs.h"
#include "sp_time.h"

bool session_history_fresh_session(void)
{
	const char *value = sp_env_get("SPEAR_FRESH", "");

	return !sp_streq(value, "") && !sp_streq(value, "0");
}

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

const char *session_history_archive_file(void)
{
	static const char *archive_file;

	if (!archive_file)
		archive_file = sp_fmt("%s/history-archive.jsonl", chat_settings_state_dir());

	return archive_file;
}

const char *session_history_experience_file(void)
{
	static const char *experience_file;

	if (!experience_file)
		experience_file = sp_env_get("SPEAR_EXPERIENCE_FILE",
					     sp_fmt("%s/experience.jsonl",
						    chat_settings_state_dir()));

	return experience_file;
}

const char *session_history_ft_system(void)
{
	const char *value = sp_env_get("SPEAR_FT_SYSTEM", NULL);

	if (!sp_empty(value))
		return value;

	return "You are a coding assistant for this project's source tree and build "
	       "system. Answer precisely and concisely, using the project's real "
	       "procedures and paths.";
}

const char *session_history_trajectory_file(void)
{
	static const char *trajectory_file;

	if (!trajectory_file)
		trajectory_file = sp_env_get("SPEAR_TRAJECTORY_FILE",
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
	struct sp_strv *lines;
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

int64_t session_history_save_trajectory(const char *question, const sp_val *trajectory,
					const char *answer, const char *verdict,
					const char *source, const char *task_id)
{
	const char *path = session_history_trajectory_file();
	char *timestamp = sp_datetime_now_iso(true, NULL);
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

int session_history_archive_entry(const sp_val *entry)
{
	char *ts = sp_datetime_now_iso(false, "seconds");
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
