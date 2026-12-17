/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The workspace boundary of the filesystem tools.
 *
 * Workspace confines the paths of the filesystem tools to declared roots,
 * /tmp and the session's scratch.
 */

#ifndef HARNESS_EXECUTION_WORKSPACE_H
#define HARNESS_EXECUTION_WORKSPACE_H

#include <common/sp.h>

class Workspace;

/**
 * @brief A canonical root that all filesystem tool paths must stay within.
 *
 * The launch directory stays the primary root: relative paths resolve there
 * and nowhere else, so one string never denotes two files. A secondary root
 * is reached by absolute path only.
 */

class Workspace {
public:
	const char *root;               /**< Canonical primary root. */
	Strv *extra_roots;    /**< Additional writable trees, canonical. */

	/**
	 * @brief Builds a workspace from fields taken as they are, without any check.
	 *
	 * @param root                  Primary root, already canonical.
	 * @param extra_roots           Secondary roots, already canonical; NULL for none.
	 * @return The workspace.
	 */

	static Workspace *create(const char *root, const Strv *extra_roots);

	/**
	 * @brief Builds a workspace from a directory given by the caller.
	 *
	 * The path has its leading ~ expanded and its symbolic links followed. The
	 * extra roots are made canonical, deduplicated and freed of nesting; one that
	 * does not exist, is not a directory or lies under the primary root is
	 * dropped silently.
	 *
	 * @param path                  Directory that becomes the primary root.
	 * @param extra_roots           Candidate secondary roots; NULL for none.
	 * @return The workspace; NULL with a pending error on failure.
	 * @exception PathPolicyError when `path` is not a directory.
	 * @exception OSError when `path` does not exist or cannot be resolved.
	 */

	static Workspace *from_path(const char *path, const Strv *extra_roots);

	/**
	 * @brief Every writable tree, primary first.
	 *
	 * @return A fresh list: root, then the extra roots in order.
	 */

	Strv *roots() const;

	/**
	 * @brief Names the trees a refusal leaves available, and the way out of it.
	 *
	 * @param readable_elsewhere  Add that every other path is read-only and how
	 *                            to reach it (the default behaviour is true).
	 * @return The sentence, starting with a space, to append to a refusal.
	 */

	char *boundary_hint(bool readable_elsewhere) const;

	/**
	 * @brief Finds the root a resolved path lies in.
	 *
	 * @param resolved  Canonical host path.
	 * @return The first root that is `resolved` or one of its parents; NULL (no
	 *         error pending) when the path is outside every root.
	 */

	const char *containing_root(const char *resolved) const;

	/**
	 * @brief Resolves a user path and rejects traversal, symlink or root escapes.
	 *
	 * Every existing symbolic link component is followed, including in the parent
	 * of a target that does not exist yet, and the canonical result is what gets
	 * checked. A path under /tmp or the session's scratch stays there. A relative path
	 * resolves against the primary root only.
	 *
	 * @param raw_path    Path as the user or the model wrote it.
	 * @param must_exist  Refuse a path that does not exist.
	 * @return The canonical host path; NULL with a pending error on refusal.
	 * @exception PathPolicyError when the path is empty, escapes the workspace,
	 *            /tmp or the session's scratch, or is a refused absolute path.
	 * @exception PathNotFoundError when `must_exist` is set and nothing is there.
	 */

	char *resolve(const char *raw_path, bool must_exist) const;

	/**
	 * @brief Formats a checked label for a path, relative to the root holding it.
	 *
	 * Grants no access: it only names. A path of a secondary root is qualified
	 * as "<root basename>:<relative path>", a /tmp or scratch file by its path, and
	 * a root itself is ".".
	 *
	 * @param path  Absolute path, or a path relative to the primary root.
	 * @return The label; NULL with a pending error on refusal.
	 * @exception PathPolicyError when the path is in no root, not under /tmp and
	 *            not in the session's scratch.
	 */

	char *relative(const char *path) const;
};

#endif
