/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The session's private /tmp, shared by the sandbox and the file tools.
 *
 * One host directory per SPEAR process, mode 0700, removed at exit. The
 * sandbox binds it at /tmp for every command, and the typed file tools map
 * /tmp/... onto it, so a file written by either is seen by the other. Neither
 * the host's /tmp nor another session's is reachable through it.
 */

#include <client/harness/sandbox/session_scratch.h>

#include <pthread.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const char *session_directory;

/**
 * @brief Where sessions keep their scratch, as configured.
 *
 * Outside the host's /tmp, so the sandbox can show it under its own path
 * without nesting it in itself.
 *
 * @return SPEAR_SCRATCH_ROOT with its ~ expanded, else "spear/scratch" under
 *         XDG_CACHE_HOME or ~/.cache; symbolic links are not followed.
 */

static char *parent(void)
{
	const char *configured = sp_env_get("SPEAR_SCRATCH_ROOT", NULL);
	const char *cache;

	if (!sp_empty(configured))
		return sp_path_pure(sp_path_expanduser(sp_path_pure(configured)));

	cache = sp_env_get("XDG_CACHE_HOME", NULL);

	if (sp_empty(cache))
		cache = sp_path_expanduser("~/.cache");

	return sp_path_div(cache, "spear", "scratch", NULL);
}

/**
 * @brief Removes the scratch of sessions whose process is gone.
 *
 * A crash or a kill skips the removal at exit. An entry is named after the
 * pid of its session, up to the first dash.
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
		int64_t pid;

		sp_partition(sp_path_name(entry), "-", &pid_text, NULL);

		if (!sp_isdigit(pid_text) || !sp_parse_int(pid_text, &pid) ||
		    pid != (int64_t)(pid_t)pid || pid == sp_os_getpid())
			continue;

		if (sp_kill((pid_t)pid, 0) == 0)
			continue;

		if (sp_err_is(&ProcessLookupError)) {
			sp_err_clear();
			sp_fs_rmtree(entry, true);
		} else if (sp_err_is(&OSError)) {
			sp_err_clear();
		} else {
			return -1;
		}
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
 * @brief Creates the session's scratch; the lock is held by the caller.
 *
 * @return The canonical directory; NULL with a pending error on failure.
 * @exception OSError when the parent or the directory cannot be made.
 */

static const char *create_directory(void)
{
	char *scratch_parent = parent();
	char *made, *resolved;

	if (sp_fs_mkdir(scratch_parent, 0700, true, true) < 0)
		return NULL;

	if (prune(scratch_parent) < 0)
		return NULL;

	made = sp_fs_mkdtemp(sp_fmt("%lld-", (long long)sp_os_getpid()), NULL, scratch_parent);

	if (!made)
		return NULL;

	resolved = sp_path_resolve(made, false);

	if (!resolved)
		return NULL;

	sp_atexit(remove_at_exit, resolved);

	return resolved;
}

/**
 * @brief The host directory behind /tmp, created on first use.
 *
 * Creation also removes the scratch of sessions whose process is gone and
 * registers the removal of this one at exit. Safe to call from any thread.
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
	}

	found = session_directory;
	pthread_mutex_unlock(&lock);

	return found;
}

/**
 * @brief The host path behind a /tmp path or a path already in the scratch.
 *
 * Purely lexical after normalisation; creates the scratch when needed.
 *
 * @param path  Path as a tool received it.
 * @return The host path; NULL (no error pending) when the path is relative,
 *         names neither /tmp nor the scratch, or the scratch is unavailable.
 */

const char *session_scratch_to_host(const char *path)
{
	char *text = sp_path_normpath(path);
	const char *root = session_scratch_directory(true);
	char *candidate, *rest;

	if (!root || !sp_path_isabs(text))
		return NULL;

	/*
	 * The host directory itself may live under the host's /tmp, so its
	 * own path is recognised before the /tmp prefix is translated.
	 */

	candidate = sp_path_pure(text);

	if (sp_path_is_relative_to(candidate, root))
		return candidate;

	if (sp_streq(text, SESSION_SCRATCH_SANDBOX_TMP) ||
	    sp_startswith(text, SESSION_SCRATCH_SANDBOX_TMP "/")) {
		rest = sp_lstrip_chars(text + strlen(SESSION_SCRATCH_SANDBOX_TMP), "/");

		return *rest ? sp_path_div(root, rest, NULL) : root;
	}

	return NULL;
}

/**
 * @brief Tells the scratch parent or another session's scratch in it.
 *
 * @param path  Host path, normalised lexically before the test.
 * @return true when the path is the directory holding every session's
 *         scratch, or lies in it without being in this session's own.
 */

bool session_scratch_foreign(const char *path)
{
	const char *scratch_parent = session_scratch_parent();
	char *candidate;

	if (!scratch_parent)
		return false;

	candidate = sp_path_pure(sp_path_normpath(path));

	return (sp_streq(candidate, scratch_parent) ||
		sp_path_is_relative_to(candidate, scratch_parent)) &&
	       !session_scratch_contains(candidate);
}

/**
 * @brief Where sessions keep their scratch.
 *
 * SPEAR_SCRATCH_ROOT when set, else "spear/scratch" under XDG_CACHE_HOME or
 * ~/.cache: outside the host's /tmp, so the sandbox can show it under its own
 * path without nesting it in itself.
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
 * @brief How a scratch file is named to the model: by its /tmp path.
 *
 * @param host_path  Host path, compared lexically.
 * @return "/tmp" or "/tmp/<rest>"; NULL (no error pending) when the path is
 *         not in this session's scratch.
 */

const char *session_scratch_label(const char *host_path)
{
	const char *root = session_scratch_directory(false);
	char *rest;

	if (!root || !sp_path_is_relative_to(host_path, root))
		return NULL;

	rest = sp_path_relative_to(host_path, root);

	return sp_streq(rest, ".") ? SESSION_SCRATCH_SANDBOX_TMP
				   : sp_fmt("%s/%s", SESSION_SCRATCH_SANDBOX_TMP, rest);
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
