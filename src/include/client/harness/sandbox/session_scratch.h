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

#ifndef HARNESS_SANDBOX_SESSION_SCRATCH_H
#define HARNESS_SANDBOX_SESSION_SCRATCH_H

#include <common/sp.h>

/**
 * @brief Where commands and file tools see the scratch.
 */

#define SESSION_SCRATCH_SANDBOX_TMP "/tmp"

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

const char *session_scratch_directory(bool create);

/**
 * @brief The host path behind a /tmp path or a path already in the scratch.
 *
 * Purely lexical after normalisation; creates the scratch when needed.
 *
 * @param path  Path as a tool received it.
 * @return The host path; NULL (no error pending) when the path is relative,
 *         names neither /tmp nor the scratch, or the scratch is unavailable.
 */

const char *session_scratch_to_host(const char *path);

/**
 * @brief Tells the scratch parent or another session's scratch in it.
 *
 * @param path  Host path, normalised lexically before the test.
 * @return true when the path is the directory holding every session's
 *         scratch, or lies in it without being in this session's own.
 */

bool session_scratch_foreign(const char *path);

/**
 * @brief Where sessions keep their scratch.
 *
 * SPEAR_SCRATCH_ROOT when set, else "spear/scratch" under XDG_CACHE_HOME or
 * ~/.cache: outside the host's /tmp, so the sandbox can show it under its own
 * path without nesting it in itself.
 *
 * @return The canonical path of that directory, which may not exist yet.
 */

const char *session_scratch_parent(void);

/**
 * @brief Tells whether a host path is in this session's scratch.
 *
 * @param host_path  Host path, compared lexically.
 * @return true when the scratch exists and the path is it or lies under it.
 */

bool session_scratch_contains(const char *host_path);

/**
 * @brief How a scratch file is named to the model: by its /tmp path.
 *
 * @param host_path  Host path, compared lexically.
 * @return "/tmp" or "/tmp/<rest>"; NULL (no error pending) when the path is
 *         not in this session's scratch.
 */

const char *session_scratch_label(const char *host_path);

/**
 * @brief Removes the terminal wrapper's per-command directories.
 *
 * The coding core makes one "tmp.*" directory per command and never removes
 * it. Only a directory holding the wrapper's own files and nothing else is
 * removed, so a directory the model made stays. Errors are ignored.
 */

void session_scratch_sweep_wrappers(void);

#endif
