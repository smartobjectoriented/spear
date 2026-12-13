/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Tracks repeated observations across tools, for advisory reasoning.
 *
 * Equivalent unchanged reads and searches may indicate circling, but a
 * re-read can be legitimate: the coding runtime never refuses a read merely
 * because this ledger has seen it before.
 *
 * An observation is identified by a key, a list of one of two shapes:
 *
 *   ["lines", real path, [size, mtime_ns], first line, last line]
 *   ["search", pattern, real path, flags, generation or [size, mtime_ns]]
 *
 * so that the same lines or the same search count as one observation
 * whichever tool asked for them, as long as the target has not changed.
 */

#ifndef HARNESS_OBSERVATION_LEDGER_H
#define HARNESS_OBSERVATION_LEDGER_H

#include <common/sp.h>

/**
 * Consecutive observations of ground already observed that trip the
 * redirect: one re-read can be a legitimate double-check, three in a row
 * with nothing changed is a turn circling.
 */

#define OBSERVATION_LEDGER_STALE 3

/**
 * @brief How many times one turn may be sent back to the evidence it already holds.
 *
 * Read once from SPEAR_EVIDENCE_REDIRECTS, 2 by default; 0 disables the
 * redirect. Any integer is a valid result: test sp_err() after the first
 * call.
 *
 * @return The configured number of redirects.
 * @exception ValueError when the variable is not an integer.
 */

int64_t observation_ledger_redirects(void);

/**
 * @brief Resolves a path named by a tool call to the host path it reads.
 *
 * @param ctx   The caller's context.
 * @param path  The path as the call wrote it.
 * @return The resolved path; NULL with a pending error when policy refuses it.
 */

typedef const char *(*observation_ledger_resolve_fn)(void *ctx, const char *path);

/**
 * @brief The observations one call would make.
 *
 * Understands read_file, search_files on content, and terminal commands
 * that are a plain cat, nl, sed -n range, head or grep of named targets.
 * Never leaves an error pending: a path the resolver refuses is not this
 * module's to judge.
 *
 * @param name        Tool name.
 * @param arguments   The call's arguments, a dict.
 * @param cwd         Directory a terminal command's relative paths start from.
 * @param resolve     Resolver of read_file and search_files paths.
 * @param ctx         Context passed to resolve.
 * @param generation  The ledger's change generation.
 * @return A list of keys; NULL when the call is not a pure read of known targets.
 */

sp_val *observation_ledger_observations(const char *name, const sp_val *arguments,
					const char *cwd,
					observation_ledger_resolve_fn resolve, void *ctx,
					int64_t generation);

/**
 * @brief One observation the turn has made.
 */

struct ledger_seen {
	sp_val *key;          /**< The observation's key. */
	int64_t count;        /**< Times it was observed. */
	struct sp_set *tools; /**< Tools that observed it. */
};

/**
 * @brief Equivalent observations this turn, and the change generation.
 */

struct ledger {
	int64_t redirects;   /**< Redirects allowed, never negative. */
	struct sp_map *seen; /**< struct ledger_seen * by the text form of its key. */
	int64_t generation;  /**< Incremented by every change to the workspace. */
	int64_t stale;       /**< Consecutive calls that observed nothing new; private. */
	int64_t redirected;  /**< Redirects already made; private. */
};

/**
 * @brief Builds an empty ledger.
 *
 * @param redirects  Redirects allowed, clamped to 0; callers wanting the
 *                   default pass observation_ledger_redirects().
 * @return The ledger.
 */

struct ledger *ledger_new(int64_t redirects);

/**
 * @brief Records one call's observations.
 *
 * A call that showed anything the turn did not hold is fresh and resets the
 * run of stale calls; a call whose every key was already seen counts
 * towards the redirect.
 *
 * @param self  The ledger.
 * @param keys  Keys from observation_ledger_observations(); NULL for none.
 * @param tool  Name of the tool that made the call.
 */

void ledger_observed(struct ledger *self, const sp_val *keys, const char *tool);

/**
 * @brief The evidence the turn already holds, as an advisory reminder.
 *
 * Given after OBSERVATION_LEDGER_STALE stale calls in a row, at most
 * `redirects` times a turn.
 *
 * @param self  The ledger.
 * @return The reminder; "" when none is due.
 */

const char *ledger_redirect(struct ledger *self);

/**
 * @brief Notes a change to the workspace: earlier observations of trees are stale.
 *
 * @param self  The ledger.
 */

void ledger_changed(struct ledger *self);

#endif
