/* SPDX-License-Identifier: Apache-2.0 */
/* Named conversations on one corpus, and the lock that keeps each to one process. */

#include <client/cli/conversation_sessions.h>

#include <fcntl.h>
#include <sys/file.h>

#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

SP_EXC_DEFINE(ConversationError, Exception);

/**
 * @brief Tells whether a text is a well-formed conversation name.
 *
 * @param name  The text.
 * @return true when the whole text matches CONVERSATION_SESSIONS_NAME_PATTERN.
 */

static bool name_matches(const char *name)
{
	static struct sp_re *pattern;

	if (!pattern)
		pattern = sp_re_compile(CONVERSATION_SESSIONS_NAME_PATTERN, 0);

	return sp_re_fullmatch(pattern, name) != NULL;
}

/**
 * @brief Checks a conversation name.
 *
 * @param name  The name; NULL names the default conversation.
 * @return The name itself, NULL for the default one. A NULL return is an
 *         error only when sp_err() says so.
 * @exception ConversationError when the name is not 1 to 40 characters of
 *            A-Z a-z 0-9 _ . -, or is "." or "..".
 */

const char *conversation_sessions_validate_name(const char *name)
{
	if (!name)
		return NULL;

	if (!name_matches(name) || sp_streq(name, ".") || sp_streq(name, ".."))
		return static_cast<const char*>(sp_raise(&ConversationError,
				"invalid session name %s: 1 to 40 of A-Z a-z 0-9 _ . -",
				sp_repr(name)));

	return name;
}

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

const char *conversation_sessions_history_file(const char *default_file, const char *name)
{
	const char *valid;

	if (!name)
		return default_file;

	valid = conversation_sessions_validate_name(name);

	if (!valid)
		return NULL;

	return sp_fmt("%s-%s.json", sp_slice(default_file, 0, -(int64_t)strlen(".json")), valid);
}

/**
 * @brief Gives the name a conversation is shown under.
 *
 * @param name  The conversation; NULL for the default one.
 * @return The name, or "(default)".
 */

const char *conversation_sessions_describe(const char *name)
{
	return name ? name : "(default)";
}

/**
 * @brief Creates a lock that holds no conversation yet.
 *
 * @return The lock.
 */

struct conversation_lock *conversation_lock_new(void)
{
	struct conversation_lock *self = SP_NEW(struct conversation_lock);

	self->path = NULL;
	self->handle = -1;

	return self;
}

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

int conversation_lock_acquire(struct conversation_lock *self, const char *history_path)
{
	char *path = sp_cat(history_path, ".lock", NULL);
	int handle;

	if (self->path && sp_streq(path, self->path))
		return 0;

	if (sp_fs_makedirs(sp_or(sp_path_dirname(path), "."), 0777, true) < 0)
		return -1;

	handle = sp_fd_open(path, O_RDWR | O_CREAT | O_APPEND, 0666);

	if (handle < 0)
		return -1;

	if (sp_fd_flock(handle, LOCK_EX | LOCK_NB) < 0) {
		if (!sp_err_is(&BlockingIOError))
			return -1;

		sp_err_clear();
		sp_fd_close(handle);
		sp_raise(&ConversationError,
			 "this session is open in another spear-chat; "
			 "pick another with --session <name> or /session switch <name>");

		return -1;
	}

	conversation_lock_release(self);
	self->path = path;
	self->handle = handle;

	return 0;
}

/**
 * @brief Releases the conversation this lock holds, if any.
 *
 * @param self  The lock.
 */

void conversation_lock_release(struct conversation_lock *self)
{
	if (self->handle >= 0) {
		sp_fd_flock(self->handle, LOCK_UN);
		sp_fd_close(self->handle);
	}

	self->path = NULL;
	self->handle = -1;
}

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

bool conversation_lock_held_elsewhere(const char *history_path)
{
	char *path = sp_cat(history_path, ".lock", NULL);
	int handle;

	if (!sp_fs_exists(path))
		return false;

	handle = sp_fd_open(path, O_RDWR | O_CREAT | O_APPEND, 0666);

	if (handle < 0)
		return false;

	if (sp_fd_flock(handle, LOCK_EX | LOCK_NB) < 0) {
		sp_fd_close(handle);

		if (!sp_err_is(&BlockingIOError))
			return false;

		sp_err_clear();

		return true;
	}

	sp_fd_flock(handle, LOCK_UN);
	sp_fd_close(handle);

	return false;
}

/**
 * @brief Creates one entry of the conversation list.
 *
 * @param name  The conversation; NULL for the default one.
 * @param path  Its history file.
 * @return The entry.
 */

static struct conversation_sessions_entry *entry_new(const char *name, const char *path)
{
	struct conversation_sessions_entry *entry = SP_NEW(struct conversation_sessions_entry);

	entry->name = name;
	entry->path = path;

	return entry;
}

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

struct sp_vec *conversation_sessions_list_conversations(const char *default_file)
{
	static const char *const suffixes[] = { ".json", ".json.lock" };
	struct sp_vec *found = sp_vec_new();
	char *prefix = sp_cat(sp_slice(default_file, 0, -(int64_t)strlen(".json")), "-", NULL);
	struct sp_set *names = sp_set_new();
	struct sp_strv *sorted;
	size_t s, i;

	sp_vec_push(found, entry_new(NULL, default_file));

	for (s = 0; s < SP_ARRAY_LEN(suffixes); s++) {
		const char *suffix = suffixes[s];
		struct sp_strv *paths = sp_glob(sp_cat(sp_glob_escape(prefix), "*", suffix, NULL),
						false);

		if (!paths)
			return NULL;

		for (i = 0; i < paths->len; i++) {
			const char *path = paths->items[i];
			char *name;
			bool listed;

			name = sp_slice(path, (int64_t)strlen(prefix), -(int64_t)strlen(suffix));

			if (!name_matches(name))
				continue;

			if (sp_streq(suffix, ".json")) {
				listed = true;
			} else {
				listed = conversation_lock_held_elsewhere(
					sp_slice(path, 0, -(int64_t)strlen(".lock")));
				SP_PROPAGATE(NULL);
			}

			if (listed)
				sp_set_add(names, name);
		}
	}

	sorted = sp_set_sorted(names);

	for (i = 0; i < sorted->len; i++)
		sp_vec_push(found, entry_new(sorted->items[i],
					     sp_fmt("%s%s.json", prefix, sorted->items[i])));

	return found;
}

/**
 * @brief Reads how many messages a history file holds and when it last changed.
 *
 * @param path     The history file.
 * @param count    Receives the number of items of its JSON value.
 * @param changed  Receives the local time of its last change, minute precision.
 * @return 0; -1 with OSError or ValueError pending when the file cannot be
 *         read, does not hold JSON, or holds a value that has no length.
 */

static int history_stats(const char *path, int64_t *count, const char **changed)
{
	char *text = sp_fs_read_text(path);
	sp_val *loaded;
	double mtime;

	if (!text)
		return -1;

	loaded = sp_json_loads(text);

	if (!loaded && sp_err())
		return -1;

	if (!spv_is_list(loaded) && !spv_is_dict(loaded) && !spv_is_str(loaded)) {
		sp_raise(&ValueError, "history holds no list of messages");

		return -1;
	}

	*count = (int64_t)(spv_is_str(loaded) ? sp_cplen(spv_as_str(loaded)) : spv_len(loaded));
	mtime = sp_fs_getmtime(path);

	if (sp_err())
		return -1;

	*changed = sp_time_strftime("%Y-%m-%d %H:%M", mtime, true);

	return *changed ? 0 : -1;
}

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
						    struct conversation_lock *lock)
{
	struct sp_vec *conversations = conversation_sessions_list_conversations(default_file);
	struct sp_strv *lines = sp_strv_new();
	size_t i;

	if (!conversations)
		return NULL;

	for (i = 0; i < conversations->len; i++) {
		struct conversation_sessions_entry *entry = static_cast<struct conversation_sessions_entry*>(conversations->items[i]);
		bool is_current = (!entry->name && !current) ||
				  (entry->name && current && sp_streq(entry->name, current));
		const char *changed = "-";
		const char *state = "";
		int64_t count = 0;

		if (history_stats(entry->path, &count, &changed) < 0) {
			if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
				return NULL;

			sp_err_clear();
			count = 0;
			changed = "-";
		}

		if (!is_current) {
			bool held = conversation_lock_held_elsewhere(entry->path);

			SP_PROPAGATE(NULL);

			if (held)
				state = "  (open elsewhere)";
		}

		sp_strv_push(lines, sp_fmt("  %s %s %4lld messages  %s%s", is_current ? "*" : " ",
					   sp_ljust(conversation_sessions_describe(entry->name), 24,
						    ' '),
					   (long long)count, changed, state));
	}

	return lines;
}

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
				 const char *current)
{
	const char *path;
	bool held;

	conversation_sessions_validate_name(name);
	SP_PROPAGATE(-1);

	if (!name || (current && sp_streq(name, current))) {
		sp_raise(&ConversationError, "cannot remove the session in use");

		return -1;
	}

	path = conversation_sessions_history_file(default_file, name);

	if (!path)
		return -1;

	if (!sp_fs_exists(path)) {
		sp_raise(&ConversationError, "no session named %s", name);

		return -1;
	}

	held = conversation_lock_held_elsewhere(path);
	SP_PROPAGATE(-1);

	if (held) {
		sp_raise(&ConversationError, "session %s is open in another spear-chat", name);

		return -1;
	}

	if (sp_fs_remove(path) < 0)
		return -1;

	return sp_fs_unlink(sp_cat(path, ".lock", NULL), true);
}
