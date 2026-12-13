/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the named conversations and of their lock. */

#include <utime.h>

#include <client/cli/conversation_sessions.h>
#include <common/sp_fs.h>
#include <common/sp_time.h>
#include <common/sp_test.h>

static char *dir;
static char *default_file;

/**
 * @brief Writes one history file, dated 2023-11-14 22:13:20 UTC.
 *
 * @param name  Its file name in the test directory.
 * @param text  Its content.
 */

static void put(const char *name, const char *text)
{
	char *path = sp_path_join(dir, name, NULL);
	struct utimbuf when = { 1700000000, 1700000000 };

	sp_fs_write_text(path, text);
	utime(path, &when);
}

/**
 * @brief Names map to files beside the default history, and read back.
 */

static void test_names(void)
{
	SP_EXPECT_STR(conversation_sessions_history_file(default_file, NULL), default_file);
	SP_EXPECT_STR(conversation_sessions_history_file(default_file, "work"),
		      sp_path_join(dir, "history-work.json", NULL));
	SP_EXPECT_STR(conversation_sessions_describe(NULL), "(default)");
	SP_EXPECT_STR(conversation_sessions_describe("work"), "work");
	SP_EXPECT_STR(conversation_sessions_validate_name("ok_1.x"), "ok_1.x");
}

/**
 * @brief A name outside the pattern is refused with the reason.
 */

static void test_invalid_name(void)
{
	SP_EXPECT(conversation_sessions_validate_name("a b") == NULL);
	SP_EXPECT(sp_err_is(&ConversationError));
	SP_EXPECT_STR(sp_err_msg(), "invalid session name 'a b': 1 to 40 of A-Z a-z 0-9 _ . -");
	sp_err_clear();
	SP_EXPECT(conversation_sessions_validate_name(sp_repeat("x", 41)) == NULL);
	sp_err_clear();
}

/**
 * @brief The list counts messages, marks the current session and tolerates
 *        broken files; a history holding a JSON number reads as unreadable.
 */

static void test_summary(void)
{
	struct conversation_lock *lock = conversation_lock_new();
	struct sp_strv *lines;

	put("history.json", "[{\"role\": \"user\", \"content\": \"hi\"}]");
	put("history-work.json", "[1, 2, 3]");
	put("history-odd.json", "\"abc\"");
	put("history-bad.json", "{");
	put("history-num.json", "7");
	SP_EXPECT_INT(conversation_lock_acquire(lock, sp_path_join(dir, "history-work.json", NULL)),
		      0);
	lines = conversation_sessions_summary_lines(default_file, "work", lock);
	SP_EXPECT(lines && lines->len == 5);

	if (!lines || lines->len != 5)
		return;

	SP_EXPECT_STR(lines->items[0], sp_fmt("    (default)                   1 messages  %s",
					      sp_time_strftime("%Y-%m-%d %H:%M", 1700000000,
							       true)));
	SP_EXPECT_STR(lines->items[1], "    bad                         0 messages  -");
	SP_EXPECT_STR(lines->items[2], "    num                         0 messages  -");
	SP_EXPECT(sp_startswith(lines->items[3], "    odd                         3 messages  "));
	SP_EXPECT(sp_startswith(lines->items[4], "  * work                        3 messages  "));
	conversation_lock_release(lock);
}

/**
 * @brief The lock keeps a session to one holder, and removal respects it.
 */

static void test_lock_and_remove(void)
{
	struct conversation_lock *lock = conversation_lock_new();
	char *work = sp_path_join(dir, "history-work.json", NULL);

	SP_EXPECT_INT(conversation_lock_acquire(lock, work), 0);
	SP_EXPECT(conversation_lock_held_elsewhere(work));
	SP_EXPECT_INT(conversation_sessions_remove(default_file, "work", "work"), -1);
	SP_EXPECT_STR(sp_err_msg(), "cannot remove the session in use");
	sp_err_clear();
	SP_EXPECT_INT(conversation_sessions_remove(default_file, "nope", NULL), -1);
	SP_EXPECT_STR(sp_err_msg(), "no session named nope");
	sp_err_clear();
	SP_EXPECT_INT(conversation_sessions_remove(default_file, "work", NULL), -1);
	SP_EXPECT_STR(sp_err_msg(), "session work is open in another spear-chat");
	sp_err_clear();
	conversation_lock_release(lock);
	SP_EXPECT(!conversation_lock_held_elsewhere(work));
	SP_EXPECT_INT(conversation_sessions_remove(default_file, "work", NULL), 0);
	SP_EXPECT(!sp_fs_exists(work));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	dir = sp_fs_mkdtemp("conversations-", NULL, NULL);
	default_file = sp_path_join(dir, "history.json", NULL);
	SP_RUN(test_names);
	SP_RUN(test_invalid_name);
	SP_RUN(test_summary);
	SP_RUN(test_lock_and_remove);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
