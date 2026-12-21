/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the history file and the experience dataset. The settings the
 * module reads are stubbed here, so the test links without the session.
 */

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/cli/project_checks.h>
#include <client/cli/session_history.h>
#include <client/cli/session_workspace.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

static char *dir;
static char *history_path;

/**
 * @brief Stub: the state directory is the test directory.
 *
 * @return The test directory.
 */

const char *chat_settings_state_dir(void)
{
	return dir;
}

/**
 * @brief Stub: the history file of the test.
 *
 * @return Its path.
 */

const char *session_workspace_history_file(void)
{
	return history_path;
}

/**
 * @brief Stub: the session has no project.
 *
 * @return NULL.
 */

const char *session_workspace_project(void)
{
	return NULL;
}

/**
 * @brief Stub: no bench is configured.
 *
 * @return None.
 */

sp_val *project_checks_project_bench(void)
{
	return NULL;
}

/**
 * @brief Stub: the archive index is not maintained.
 *
 * @param rec  Ignored.
 */

void corpus_search_archive_index(const sp_val *rec)
{
}

/**
 * @brief The history is saved indented, unescaped, and read back in full.
 */

static void test_round_trip(void)
{
	sp_val *history = spv_list_of(1, spv_dict_of("role", spv_str("user"),
						     "content", spv_str("\xC3\xA9"), NULL));

	SP_EXPECT_INT(session_history_save_history(history), 0);
	SP_EXPECT_STR(sp_fs_read_text(history_path),
		      "[\n  {\n    \"role\": \"user\",\n    \"content\": \"\xC3\xA9\"\n  }\n]");
	SP_EXPECT_INT(spv_len(session_history_load_history()), 1);
}

/**
 * @brief Only the last SESSION_HISTORY_MAX_HISTORY messages are loaded.
 */

static void test_rotation(void)
{
	Buf *buf = Buf::create();
	sp_val *loaded;
	int i;

	buf->add("[0");

	for (i = 1; i < 100; i++)
		buf->add(sp_fmt(", %d", i));

	buf->add("]");
	sp_fs_write_text(history_path, buf->str());
	loaded = session_history_load_history();
	SP_EXPECT_INT(spv_len(loaded), 80);
	SP_EXPECT_INT(spv_as_int(spv_at(loaded, 0), -1), 20);
}

/**
 * @brief A file that holds no JSON list reads as an empty conversation.
 */

static void test_not_a_list(void)
{
	static const char *const texts[] = { "\"abcdef\"", "null", "{\"a\": 1}", "{" };
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(texts); i++) {
		sp_val *loaded;

		sp_fs_write_text(history_path, texts[i]);
		loaded = session_history_load_history();
		SP_EXPECT(loaded && spv_is_list(loaded) && spv_len(loaded) == 0);
		SP_EXPECT(!sp_err());
	}
}

/**
 * @brief Experience samples are appended as message lines, and counted.
 */

static void test_experience(void)
{
	const char *line;

	SP_EXPECT_INT(session_history_save_experience("q", "a"), 1);
	SP_EXPECT_INT(session_history_save_experience("q2", "a2"), 2);
	line = sp_fs_read_lines(session_history_experience_file(), true)->items[0];
	SP_EXPECT_STR(line, "{\"messages\": [{\"role\": \"system\", \"content\": \"You are a "
			    "coding assistant for this project's source tree and build system. "
			    "Answer precisely and concisely, using the project's real procedures "
			    "and paths.\"}, {\"role\": \"user\", \"content\": \"q\"}, {\"role\": "
			    "\"assistant\", \"content\": \"a\"}]}\n");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	dir = sp_fs_mkdtemp("history-", NULL, NULL);
	history_path = sp_path_join(dir, "h.json", NULL);
	sp_env_set("SPEARKA_EXPERIENCE_FILE", sp_path_join(dir, "exp", "e.jsonl", NULL));
	sp_env_unset("SPEARKA_FRESH");
	sp_env_unset("SPEARKA_FT_SYSTEM");
	SP_RUN(test_round_trip);
	SP_RUN(test_rotation);
	SP_RUN(test_not_a_list);
	SP_RUN(test_experience);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
