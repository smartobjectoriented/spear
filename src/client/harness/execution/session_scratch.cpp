/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The session's scratch directory, every command's TMPDIR.
 *
 * One directory per SPEARKA process, mode 0700, removed at exit, so the
 * temporary files of a session neither collide with another's nor outlive it.
 */

#include <client/harness/execution/session_scratch.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const char *session_directory;

/* Holds the lock on the session's directory for as long as the process lives. */

static int session_fd = -1;

/**
 * @brief Where sessions keep their scratch, as configured.
 *
 * @return SPEARKA_SCRATCH_ROOT with its ~ expanded, else "spearka/scratch" under
 *         XDG_CACHE_HOME or ~/.cache; symbolic links are not followed.
 */

static char *parent(void)
{
	const char *configured = sp_env_get("SPEARKA_SCRATCH_ROOT", NULL);
	const char *cache;

	if (!sp_empty(configured))
		return sp_path_pure(sp_path_expanduser(sp_path_pure(configured)));

	cache = sp_env_get("XDG_CACHE_HOME", NULL);

	if (sp_empty(cache))
		cache = sp_path_expanduser("~/.cache");

	return sp_path_div(cache, "spearka", "scratch", NULL);
}

/**
 * @brief Opens a directory and takes the lock which says a session uses it.
 *
 * @param path  The directory.
 * @param op    LOCK_EX, optionally with LOCK_NB.
 * @return The descriptor holding the lock, or -1 without a pending error.
 */

static int lock_directory(const char *path, int op)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

	if (fd < 0)
		return -1;

	while (flock(fd, op) < 0) {
		if (errno == EINTR)
			continue;

		close(fd);
		return -1;
	}

	return fd;
}

/**
 * @brief Removes the scratch of sessions which are gone.
 *
 * A crash or a kill skips the removal at exit. The lock tells, not the pid in
 * the name: containers share this directory, and none sees the processes of
 * another.
 *
 * @param scratch_parent  Directory holding every session's scratch.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the directory cannot be listed.
 */

static int prune(const char *scratch_parent)
{
	Strv *entries = sp_fs_iterdir(scratch_parent);
	size_t i;

	if (!entries)
		return -1;

	for (i = 0; i < entries->len; i++) {
		const char *entry = entries->items[i];
		char *pid_text;
		int fd;

		sp_partition(sp_path_name(entry), "-", &pid_text, NULL);

		if (!sp_isdigit(pid_text))
			continue;

		fd = lock_directory(entry, LOCK_EX | LOCK_NB);

		if (fd < 0)
			continue;

		sp_fs_rmtree(entry, true);
		close(fd);
	}

	return 0;
}

/**
 * @brief Removes the session's scratch when the process exits.
 *
 * @param ctx  Path of the scratch, a `const char *`.
 */

static void remove_at_exit(void *ctx)
{
	sp_fs_rmtree(static_cast<const char*>(ctx), true);
}

/**
 * @brief Makes the directory and locks it, its parent being locked.
 *
 * @param scratch_parent  Directory holding every session's scratch.
 * @return The canonical directory; NULL with a pending error on failure.
 * @exception OSError when the directory cannot be made.
 */

static const char *make_locked(const char *scratch_parent)
{
	char *made, *resolved;

	if (prune(scratch_parent) < 0)
		return NULL;

	made = sp_fs_mkdtemp(sp_fmt("%lld-", (long long)sp_os_getpid()), NULL, scratch_parent);

	if (!made)
		return NULL;

	resolved = sp_path_resolve(made, false);

	if (!resolved)
		return NULL;

	session_fd = lock_directory(resolved, LOCK_EX | LOCK_NB);

	return resolved;
}

/**
 * @brief Creates the session's scratch; the mutex is held by the caller.
 *
 * The parent is locked meanwhile, so that no other session prunes the
 * directory between its creation and its lock.
 *
 * @return The canonical directory; NULL with a pending error on failure.
 * @exception OSError when the parent or the directory cannot be made.
 */

static const char *create_directory(void)
{
	char *scratch_parent = parent();
	const char *made;
	int parent_fd;

	if (sp_fs_mkdir(scratch_parent, 0700, true, true) < 0)
		return NULL;

	parent_fd = lock_directory(scratch_parent, LOCK_EX);
	made = make_locked(scratch_parent);

	if (parent_fd >= 0)
		close(parent_fd);

	if (made)
		sp_atexit(remove_at_exit, (void *)made);

	return made;
}

/**
 * @brief Makes the session's scratch again if something removed it.
 *
 * Its path is kept: the session's shell state and the model already hold it.
 */

static void restore_directory(void)
{
	struct stat st;

	if (stat(session_directory, &st) == 0 || errno != ENOENT)
		return;

	if (sp_fs_mkdir(session_directory, 0700, true, true) < 0) {
		sp_err_clear();
		return;
	}

	if (session_fd >= 0)
		close(session_fd);

	session_fd = lock_directory(session_directory, LOCK_EX | LOCK_NB);
}

/**
 * @brief The session's scratch directory, created on first use.
 *
 * Creation also removes the scratch of sessions which are gone and registers
 * the removal of this one at exit; one removed meanwhile is made again at the
 * same path. Safe to call from any thread.
 *
 * @param create  Create the directory when the session has none yet (the
 *                default behaviour is true).
 * @return The canonical directory; NULL (no error pending) when it does not
 *         exist yet and `create` is false, or when it could not be created.
 */

const char *session_scratch_directory(bool create)
{
	const char *found;

	pthread_mutex_lock(&lock);

	if (!session_directory && create) {
		session_directory = create_directory();

		if (!session_directory && sp_err_is(&OSError))
			sp_err_clear();
	} else if (create) {
		restore_directory();
	}

	found = session_directory;
	pthread_mutex_unlock(&lock);

	return found;
}

/**
 * @brief Where sessions keep their scratch.
 *
 * SPEARKA_SCRATCH_ROOT when set, else "spearka/scratch" under XDG_CACHE_HOME or
 * ~/.cache.
 *
 * @return The canonical path of that directory, which may not exist yet.
 */

const char *session_scratch_parent(void)
{
	return sp_path_resolve(parent(), false);
}

/**
 * @brief Tells whether a host path is in this session's scratch.
 *
 * @param host_path  Host path, compared lexically.
 * @return true when the scratch exists and the path is it or lies under it.
 */

bool session_scratch_contains(const char *host_path)
{
	const char *root = session_scratch_directory(false);

	return root && sp_path_is_relative_to(host_path, root);
}

/**
 * @brief Tells whether a name is one of the files the coding core's terminal
 *        wrapper keeps in its per-command directory.
 *
 * @param name  File name.
 * @return true for "snap", "inner", "out", "cwd" and "env".
 */

static bool is_wrapper_file(const char *name)
{
	static const char *const wrapper_files[] = { "snap", "inner", "out", "cwd", "env" };
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(wrapper_files); i++) {
		if (sp_streq(name, wrapper_files[i]))
			return true;
	}

	return false;
}

/**
 * @brief Removes the terminal wrapper's per-command directories.
 *
 * The coding core makes one "tmp.*" directory per command and never removes
 * it. Only a directory holding the wrapper's own files and nothing else is
 * removed, so a directory the model made stays. Errors are ignored.
 */

void session_scratch_sweep_wrappers(void)
{
	const char *root = session_scratch_directory(false);
	Strv *entries, *children;
	size_t i, j;

	if (!root)
		return;

	entries = sp_fs_glob(root, "tmp.*");

	if (!entries)
		return;

	for (i = 0; i < entries->len; i++) {
		bool inner = false, foreign = false;

		children = sp_fs_iterdir(entries->items[i]);

		if (!children) {
			if (!sp_err_is(&OSError))
				return;

			sp_err_clear();

			continue;
		}

		for (j = 0; j < children->len; j++) {
			const char *name = sp_path_name(children->items[j]);

			if (sp_streq(name, "inner"))
				inner = true;

			if (!is_wrapper_file(name))
				foreign = true;
		}

		if (inner && !foreign)
			sp_fs_rmtree(entries->items[i], true);
	}
}
