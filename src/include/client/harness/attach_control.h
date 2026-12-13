/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The attach mechanism's own state, and what may change it.
 *
 * A layered build attaches a component's source to a tree and keeps beside
 * it what its guard reads: <tree>.attach.sha256, the files it wrote, and
 * <tree>.attach.pf, the recipe that owns the tree. The whole <tree>.attach.*
 * family is control-plane metadata: the model changes none of it, by any
 * route, and a command that does is undone here.
 *
 * Two trusted effects maintain it instead: a build attaches and records, and
 * after an updiff the attached tree is recorded as the state the patch
 * series reproduces, once a clean reconstruction has shown that it does.
 *
 * A build may also remove what it owns: an object of the start state it
 * removes is allowed when the project itself marks it generated. Removing a
 * source, the attach state or anything else is a violation.
 */

#ifndef HARNESS_ATTACH_CONTROL_H
#define HARNESS_ATTACH_CONTROL_H

#include <common/sp.h>

struct persistence_check_verification;

/**
 * @brief Identity of a pristine copy at one moment: a rewrite changes it.
 */

struct attach_control_signature {
	int64_t ino;      /**< Inode number. */
	int64_t ctime_ns; /**< Status change time, in nanoseconds. */
};

/**
 * @brief What attach_control_refresh() did after an updiff.
 */

struct attach_control_refresh_result {
	const char *written; /**< Manifest written; "" when none was. */
	const char *why;     /**< Why no manifest was written; "" when one was. */
	struct persistence_check_verification *check; /**< The check; NULL when it did not run. */
};

/**
 * @brief Whether a path belongs to the <tree>.attach.* family.
 *
 * @param path  The path.
 * @return true for attach metadata.
 */

bool attach_control_is_attach_metadata(const char *path);

/**
 * @brief The attach metadata files as they stand.
 *
 * Looked for in every directory that held one at the start, the only places
 * the attach writes them.
 *
 * @return A map from path to its content (struct sp_bytes *); the value is
 *         NULL for a file that could not be read.
 */

struct sp_map *attach_control_snapshot(void);

/**
 * @brief Undoes what a command did to the attach state.
 *
 * A build may write the state (it attaches); no command may remove it, and
 * nothing else may write it.
 *
 * @param before  The snapshot taken before the command.
 * @param build   Whether the command was a build.
 * @return The paths the command changed and that were put back or removed.
 */

struct sp_strv *attach_control_enforce(const struct sp_map *before, bool build);

/**
 * @brief The objects of the start state that still exist.
 *
 * @return Their paths, in inventory order.
 */

struct sp_strv *attach_control_present_start_objects(void);

/**
 * @brief The objects of a list that no longer exist.
 *
 * @param before  Paths that existed before a command.
 * @return Those that are gone, in the same order.
 */

struct sp_strv *attach_control_removed_by(const struct sp_strv *before);

/**
 * @brief Whether the project marks a path as output a build may remove.
 *
 * True under build/tmp or generated/, for what version control ignores,
 * and, in an attached tree, for what the attach did not write or the
 * component's own ignore rules call generated. The result has no failure
 * value: test sp_err() after the call.
 *
 * @param path  Absolute path of the object.
 * @return true when a build owns the object.
 * @exception OSError when git cannot be run.
 * @exception CalledProcessError when the empty repository cannot be made.
 * @exception TimeoutExpired when git does not answer in time.
 */

bool attach_control_build_owned(const char *path);

/**
 * @brief The removed objects no build owned; attach state is reported apart.
 *
 * @param removed  Paths a build removed from the start state.
 * @return Those that are neither attach metadata nor build output; NULL with
 *         a pending error on failure.
 * @exception OSError when git cannot be run.
 * @exception CalledProcessError when the empty repository cannot be made.
 * @exception TimeoutExpired when git does not answer in time.
 */

struct sp_strv *attach_control_violations(const struct sp_strv *removed);

/**
 * @brief Each pristine copy as it stands, to tell what a build then changed.
 *
 * @return A map from the path of a pristine copy to its
 *         struct attach_control_signature *.
 */

struct sp_map *attach_control_pristine_state(void);

/**
 * @brief Pins what the persistence check starts from.
 *
 * Without a state, pins what a session finds when it first looks, and does
 * nothing once that is done. Given the state before a build, pins what that
 * build changed. A copy anything else changed or made keeps its pin or has
 * none, and fails the check.
 *
 * @param before  State from attach_control_pristine_state() taken before a
 *                build; NULL for the first look.
 */

void attach_control_pin_pristine(const struct sp_map *before);

/**
 * @brief The recipes a command runs updiff on.
 *
 * Recognises "updiff.sh X" and "bitbake X -c updiff".
 *
 * @param stages  The command's stages: a vector of struct sp_strv * argv.
 * @return The recipe names, in order; an empty stage names none.
 */

struct sp_strv *attach_control_updiff_recipes(const struct sp_vec *stages);

/**
 * @brief Records the attached tree after a verified updiff of a recipe.
 *
 * The check runs only when the updiff log shows a capture made by this
 * command, and the manifest is written only when the check verifies that
 * the patch series reproduces the tree.
 *
 * @param recipe   Recipe the updiff ran on.
 * @param started  Time the command started, from attach_control_now().
 * @return The outcome; NULL with a pending error on failure.
 * @exception OSError when the series, the tree or the manifest cannot be read
 *            or written during the check.
 */

struct attach_control_refresh_result *attach_control_refresh(const char *recipe, double started);

/**
 * @brief The current time, as attach_control_refresh() compares it.
 *
 * @return Seconds since the epoch.
 */

double attach_control_now(void);

#endif
