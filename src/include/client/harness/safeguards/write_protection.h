/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What a command granted workspace write may still not change.
 *
 * The sandbox binds every declared tree read-write for such a command, and
 * the command policy cannot know what an arbitrary program will write. The
 * paths found here are bound back read-only on top of that bind, so the
 * kernel refuses the write whatever program attempts it.
 *
 * Two kinds of path are found. The trees, and the fingerprints a guard keeps
 * beside them, by a walk that reads names only and is cached per root for
 * the session. And the protected files a command names, in its own text or
 * in the files it feeds or runs: a marker says a file is generated only
 * inside the file, and no walk reads contents.
 */

#ifndef HARNESS_SAFEGUARDS_WRITE_PROTECTION_H
#define HARNESS_SAFEGUARDS_WRITE_PROTECTION_H

#include <common/sp.h>

class ProtectedTrees;

struct command_policy_git_step;

/**
 * @brief What one root holds that no command may write. Immutable once built.
 */

class ProtectedTrees {
public:
	Strv *git;     /**< `.git` directories and files, and the git directories
				  *   `.git` files name; sorted, each once */
	Strv *outputs; /**< generated directories and snapshot copies; sorted */
	Strv *control; /**< the fingerprints a guard keeps beside its trees; sorted */

	/**
	 * @brief Builds a record that holds nothing.
	 *
	 * @return The record, its three lists empty.
	 */

	static ProtectedTrees *create();
};

/**
 * @brief The protected trees under a root, walked once and then cached.
 *
 * Walked again when the root itself changes, or after
 * write_protection_forget(). A build's own output trees are not walked.
 *
 * @param root  Top of the tree to walk.
 * @return What the root holds; an empty record when the root cannot be
 *         looked at.
 */

ProtectedTrees *write_protection_trees(const char *root);

/**
 * @brief Drops the cache: the next command walks every root again.
 */

void write_protection_forget(void);

/**
 * @brief The git directories the git commands of a command keep their records in.
 *
 * Each git command's repository is the one holding the directory it runs in,
 * followed through the cd and -C steps before it. Nothing when a step cannot
 * be followed, and nothing outside the roots.
 *
 * @param steps    What CommandPolicy::git_writes() found, in order, as
 *                 struct command_policy_git_step. NULL holds no step.
 * @param roots    The workspace's roots.
 * @param cwd      Directory the command starts in, when absolute; NULL, the
 *                 default, or a relative one starts in the first root.
 * @param aliases  Path inside the sandbox -> host path it is bound from, as
 *                 `const char *`; NULL, the default, holds none.
 * @return The git directories, each once, in the order they were met.
 */

Strv *write_protection_git_dirs(const Vec *steps,
					  const Strv *roots, const char *cwd,
					  const Map *aliases);

/**
 * @brief The root among several that holds a path.
 *
 * @param path   Path to place.
 * @param roots  Candidate roots; the longest that is the path or a parent
 *               of it wins.
 * @return The root, or "" when none holds the path.
 */

const char *write_protection_within(const char *path, const Strv *roots);

/**
 * @brief Protected files a command may reach, as host paths under the roots.
 *
 * The ones its words name (a directory named among them stands for the file
 * of each word's basename inside it), and the ones named inside the tests a
 * runner discovers. Unless the command builds, also the ones named inside
 * the files it names, and every file refused this session. A build is spared
 * those: what it regenerates is exactly what a refusal sent the model to
 * rebuild, and its scripts name its outputs.
 *
 * @param command  Shell command text.
 * @param roots    The workspace's roots.
 * @param cwd      Directory the command runs in; NULL by default.
 * @param build    Whether the command builds; false by default.
 * @param aliases  Path inside the sandbox -> host path it is bound from, as
 *                 `const char *`; NULL, the default, holds none.
 * @return The files, resolved, each once, in the order they were found; NULL
 *         with a pending error on failure.
 * @exception IndexError when there is neither a cwd nor a root to read a
 *            relative word from.
 * @exception OSError when a named file vanishes while it is being sized.
 */

Strv *write_protection_command_files(const char *command, const Strv *roots,
					       const char *cwd, bool build,
					       const Map *aliases);

/**
 * @brief When SPEAR started: a file changed since is this session's work.
 *
 * @return Seconds since the epoch.
 */

double write_protection_started(void);

/**
 * @brief Whether a command runs a test runner.
 *
 * @param command  Shell command text.
 * @return true when one of its words names a test runner.
 */

bool write_protection_is_test_run(const char *command);

#endif
