/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which files no mutation may touch, whatever tool attempts it.
 *
 * A refusal attaches to the target, not to the tool: every mutation path asks
 * here, about the path as written and about the file it actually reaches.
 * Generated output, snapshot copies, a repository's own state and the
 * control-plane metadata a guard reads are all refused.
 */

#ifndef HARNESS_SAFEGUARDS_TARGET_POLICY_H
#define HARNESS_SAFEGUARDS_TARGET_POLICY_H

#include <common/sp.h>

/**
 * @brief Whether a file's opening says the file is generated.
 *
 * Only a comment line among the first ten counts. In a unified diff the
 * lines of the patched file are set aside first: a marker among them belongs
 * to that file, not to the patch.
 *
 * @param head  The first characters of the file.
 * @return true when a generator's marker opens the file.
 */

bool target_policy_says_generated(const char *head);

/**
 * @brief Whether a path lies in a snapshot copy, never written by a turn.
 *
 * A directory ending in ".back" or ".pristine" is one wherever it sits; one
 * ending in ".0" only beside the live directory it copies. Anything under
 * "/build/tmp/" is one too. A trailing slash makes the last component a
 * directory.
 *
 * @param path  Path to judge, as written.
 * @return true when a component of the path names a snapshot copy.
 */

bool target_policy_is_snapshot(const char *path);

/**
 * @brief The attached tree whose attach metadata a path is.
 *
 * The attach mechanism keeps its state beside the tree it attached, as
 * `<tree>.attach.<anything>`, and only beside a directory of that name.
 *
 * @param path  Path to judge; trailing slashes are ignored.
 * @return The tree's path, or "" when the path is no attach metadata.
 */

const char *target_policy_attach_metadata_tree(const char *path);

/**
 * @brief The directory a path is the fingerprint of.
 *
 * `name.sha256` or `name.<tag>.sha256` beside a directory `name`: every
 * dotted prefix of the file name is tried. Any attach metadata of a tree is
 * one too.
 *
 * @param path  Path to judge; trailing slashes are ignored.
 * @return The directory's path, or "" when the path is no fingerprint.
 */

const char *target_policy_fingerprinted_tree(const char *path);

/**
 * @brief The directory a `.git` file names: a worktree's or a submodule's.
 *
 * @param dotgit  Path of the `.git` file.
 * @return The named directory, resolved; "" when the file cannot be read or
 *         does not start with "gitdir:". NULL with a pending error on failure.
 * @exception OSError when the named directory cannot be resolved.
 */

const char *target_policy_gitdir_named_by(const char *dotgit);

/**
 * @brief Whether a path is part of a repository's own state.
 *
 * A `.git` component is, file or directory. So is anything inside a git
 * directory with another name, recognised by its HEAD beside its objects or
 * its commondir.
 *
 * @param path  Path to judge; made absolute against the working directory.
 * @return true when the path is git metadata; false with a pending error on
 *         failure (test sp_err()).
 * @exception FileNotFoundError when the path is relative and the working
 *            directory no longer exists.
 */

bool target_policy_is_git_metadata(const char *path);

/**
 * @brief Why a path may not be mutated.
 *
 * A refusal of a followed path is remembered for the session, see
 * target_policy_refused_paths().
 *
 * @param path      Target of the mutation; NULL or "" is never refused.
 * @param label     Name of the target in the answer; NULL uses the path.
 * @param follow    false judges a symbolic link as itself, for deleting it.
 *                  Callers with no reason to do so pass true.
 * @param deleting  true when the mutation removes the target: generated
 *                  output the session created itself may then go, while git
 *                  state, snapshot copies and control-plane metadata may not.
 *                  Callers that write pass false.
 * @return The refusal, or "" when the mutation may proceed; NULL with a
 *         pending error when the target could not be judged, which is never
 *         a permission.
 * @exception OSError when the path cannot be resolved.
 */

const char *target_policy_refusal(const char *path, const char *label, bool follow,
				  bool deleting);

/**
 * @brief A deletion refused for one object of what it would remove.
 *
 * @param reason  Why that object may not be removed.
 * @return The refusal naming the deletion set.
 */

char *target_policy_deletion_set_refusal(const char *reason);

/**
 * @brief The files a refusal named in this session, as they resolve.
 *
 * @return A copy of the record; changing it changes nothing here.
 */

Set *target_policy_refused_paths(void);

/**
 * @brief Starts a new session's record of refused files.
 */

void target_policy_forget_refused(void);

#endif
