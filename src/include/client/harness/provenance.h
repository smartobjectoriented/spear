/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which objects of the workspace this session created.
 *
 * Deleting what the session itself made is cleanup; deleting what was there
 * before is a change to the project. The inventory of the declared trees is
 * taken when a session binds its workspace: every path present then, and
 * every (device, inode). An object is session-created when neither its path
 * nor its inode was in it: a file recreated at a path that existed, or a
 * hard link to a file that existed, stays what it was. A tree too large to
 * inventory is never anyone's to delete.
 *
 * The inventory is process-wide state. It may be taken on a background
 * thread; every reader waits for it.
 */

#ifndef HARNESS_PROVENANCE_H
#define HARNESS_PROVENANCE_H

#include <common/sp.h>

/**
 * @brief Work to run once the start inventory is complete.
 *
 * @param ctx  The caller's context.
 */

typedef void (*provenance_then_fn)(void *ctx);

/**
 * @brief Waits for the start inventory, and for what was run after it.
 */

void provenance_ready(void);

/**
 * @brief Takes the start inventory of the declared trees, once per set of roots.
 *
 * In the background, readers of the inventory wait for it and for `then`,
 * which runs after it on the same thread. An object made while the walk
 * runs may be taken for one of the start: refused to the session's cleanup,
 * never handed to it.
 *
 * @param roots       The declared trees.
 * @param background  Walk on a separate thread instead of before returning.
 * @param then        Called after the inventory; NULL for nothing.
 * @param ctx         Context passed to then.
 */

void provenance_capture(const Strv *roots, bool background, provenance_then_fn then,
			void *ctx);

/**
 * @brief Starts over: no inventory, nothing counts as created.
 */

void provenance_forget(void);

/**
 * @brief Every object of the inventoried trees at the start, by name.
 *
 * @return The paths, in walk order; owned by the inventory, not to be modified.
 */

Strv *provenance_start_paths(void);

/**
 * @brief Whether a path lies in a tree whose start state was inventoried.
 *
 * @param path  The path.
 * @return true when the start state around the path is known.
 */

bool provenance_known(const char *path);

/**
 * @brief Whether the object at a path was created in this session.
 *
 * A link is judged as the link, not as what it points at.
 *
 * @param path  The path.
 * @return true when neither the path nor its inode was in the start inventory.
 */

bool provenance_created(const char *path);

/**
 * @brief Whether a path is a file of the start state.
 *
 * Inventoried, present, not a directory and not this session's: its changes
 * go through the checkpointed tools.
 *
 * @param path  The path.
 * @return true for a start-state file.
 */

bool provenance_start_state_file(const char *path);

/**
 * @brief Why the session may not delete a path as cleanup.
 *
 * A file or link must have been created in this session and not be
 * protected (git state, a snapshot copy, a guard's fingerprint). A
 * directory must be so itself and for every object under it, links judged
 * as links and refused when they point at anything the session did not
 * create.
 *
 * @param path   The path to delete.
 * @param label  How to name the path in the answer; NULL or "" uses the path.
 * @return The reason for the refusal; "" when the session may delete it.
 */

const char *provenance_removal_refusal(const char *path, const char *label);

#endif
