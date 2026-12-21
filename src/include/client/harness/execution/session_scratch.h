/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The session's scratch directory, every command's TMPDIR.
 *
 * One directory per SPEARKA process, mode 0700, removed at exit, so the
 * temporary files of a session neither collide with another's nor outlive it.
 */

#ifndef HARNESS_EXECUTION_SESSION_SCRATCH_H
#define HARNESS_EXECUTION_SESSION_SCRATCH_H

#include <common/sp.h>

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

const char *session_scratch_directory(bool create);

/**
 * @brief Where sessions keep their scratch.
 *
 * SPEARKA_SCRATCH_ROOT when set, else "spearka/scratch" under XDG_CACHE_HOME or
 * ~/.cache.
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
 * @brief Removes the terminal wrapper's per-command directories.
 *
 * The coding core makes one "tmp.*" directory per command and never removes
 * it. Only a directory holding the wrapper's own files and nothing else is
 * removed, so a directory the model made stays. Errors are ignored.
 */

void session_scratch_sweep_wrappers(void);

#endif
