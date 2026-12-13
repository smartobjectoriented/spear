/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Named conversations on one corpus, and the lock that keeps each to one
 * process.
 *
 * Two spear-chat processes on the same tree would read and rewrite the same
 * history file, the last to save winning. A conversation therefore has a
 * name; the unnamed one keeps the file it always had, so nothing changes for
 * whoever never names one.
 */

#ifndef CLI_CONVERSATION_SESSIONS_H
#define CLI_CONVERSATION_SESSIONS_H

#include <common/sp.h>

/**
 * @brief Pattern a conversation name must match in full.
 */

#define CONVERSATION_SESSIONS_NAME_PATTERN "[A-Za-z0-9_.-]{1,40}"

/**
 * @brief Usage line of the /session command.
 */

#define CONVERSATION_SESSIONS_USAGE                                \
	"usage: /session [list] | /session new <name> | "          \
	"/session switch <name> | /session rm <name>"

/**
 * @brief A conversation that cannot be named, opened or removed as asked.
 */

SP_EXC_DECLARE(ConversationError);

/**
 * @brief An exclusive, advisory lock on one conversation, held while it is open.
 *
 * A kernel file lock and not a pid file: it is dropped when the process
 * dies, so a crashed session never leaves its conversation unusable.
 */

struct conversation_lock {
	const char *path; /**< Lock file currently held, NULL when none. */
	int handle;       /**< Open descriptor of that file, -1 when none. */
};

/**
 * @brief One conversation of a corpus, as conversation_sessions_list_conversations() lists it.
 */

struct conversation_sessions_entry {
	const char *name; /**< Its name; NULL for the default conversation. */
	const char *path; /**< Its history file. */
};

/**
 * @brief Checks a conversation name.
 *
 * @param name  The name; NULL names the default conversation.
 * @return The name itself, NULL for the default one. A NULL return is an
 *         error only when sp_err() says so.
 * @exception ConversationError when the name is not 1 to 40 characters of
 *            A-Z a-z 0-9 _ . -, or is "." or "..".
 */

const char *conversation_sessions_validate_name(const char *name);

/**
 * @brief Gives where a conversation keeps its history, beside the default one.
 *
 * @param default_file  History file of the default conversation, ending in
 *                      ".json".
 * @param name          The conversation; NULL for the default one.
 * @return default_file itself for the default conversation, else
 *         "<stem>-<name>.json"; NULL with a pending error.
 * @exception ConversationError when the name is invalid.
 */

const char *conversation_sessions_history_file(const char *default_file, const char *name);

/**
 * @brief Gives the name a conversation is shown under.
 *
 * @param name  The conversation; NULL for the default one.
 * @return The name, or "(default)".
 */

const char *conversation_sessions_describe(const char *name);

/**
 * @brief Creates a lock that holds no conversation yet.
 *
 * @return The lock.
 */

struct conversation_lock *conversation_lock_new(void);

/**
 * @brief Takes the lock of a conversation, releasing the one held before.
 *
 * Does nothing when this lock already holds that conversation. The lock held
 * before is kept when the new one cannot be taken.
 *
 * @param self          The lock.
 * @param history_path  History file of the conversation; its lock file is
 *                      that path followed by ".lock".
 * @return 0, or -1 with a pending error.
 * @exception ConversationError when another process holds the conversation.
 * @exception OSError when the lock file or its directory cannot be created.
 */

int conversation_lock_acquire(struct conversation_lock *self, const char *history_path);

/**
 * @brief Releases the conversation this lock holds, if any.
 *
 * @param self  The lock.
 */

void conversation_lock_release(struct conversation_lock *self);

/**
 * @brief Tells whether another process holds a conversation.
 *
 * A probe, not a take: the lock is released at once when it was free.
 *
 * @param history_path  History file of the conversation.
 * @return true when the lock file exists and is held elsewhere. A false
 *         return is an error only when sp_err() says so.
 * @exception OSError when the lock file cannot be opened.
 */

bool conversation_lock_held_elsewhere(const char *history_path);

/**
 * @brief Lists every conversation of a corpus, the default one first.
 *
 * A conversation exists when its history file does, or when its lock file
 * does and another process holds it. The named ones follow in name order.
 *
 * @param default_file  History file of the default conversation.
 * @return The conversations (struct conversation_sessions_entry *); NULL
 *         with a pending error.
 * @exception OSError when a lock file cannot be probed.
 */

struct sp_vec *conversation_sessions_list_conversations(const char *default_file);

/**
 * @brief Renders the /session listing: name, messages, last change, holder.
 *
 * @param default_file  History file of the default conversation.
 * @param current       The conversation open in this session; NULL for the
 *                      default one.
 * @param lock          The session's lock; not consulted.
 * @return One line per conversation, the open one marked "*"; NULL with a
 *         pending error.
 * @exception OSError when a lock file cannot be probed.
 */

struct sp_strv *conversation_sessions_summary_lines(const char *default_file,
						    const char *current,
						    struct conversation_lock *lock);

/**
 * @brief Deletes the history of a conversation and its lock file.
 *
 * Never the open conversation nor the default one.
 *
 * @param default_file  History file of the default conversation.
 * @param name          The conversation to delete.
 * @param current       The conversation open in this session; NULL for the
 *                      default one.
 * @return 0, or -1 with a pending error.
 * @exception ConversationError when the name is invalid, names the
 *            conversation in use or the default one, names no conversation,
 *            or names one open in another process.
 * @exception OSError when the history file cannot be deleted.
 */

int conversation_sessions_remove(const char *default_file, const char *name,
				 const char *current);

#endif
