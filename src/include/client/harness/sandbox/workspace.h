/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The workspace boundary and where the sandbox exposes it.
 *
 * struct workspace confines the paths of the filesystem tools to declared
 * roots; struct sandbox_spec and the mount helpers decide the path those
 * roots answer to inside the sandbox, so the prompt and the sandbox agree
 * on it.
 */

#ifndef HARNESS_SANDBOX_WORKSPACE_H
#define HARNESS_SANDBOX_WORKSPACE_H

#include <common/sp.h>

/**
 * @brief Paths the sandbox builds its own runtime from.
 *
 * A workspace mounted at, or containing, one of these would either be
 * shadowed by it or make it writable, so such a workspace keeps the neutral
 * mount instead.
 *
 * @return "/usr", "/bin", "/lib", "/lib64", "/etc", "/proc", "/dev", "/sys",
 *         "/run", "/boot", in that order. Shared: do not modify.
 */

const struct sp_strv *workspace_runtime_mounts(void);

/**
 * @brief Where to mount `root` so that its path is the same inside and outside.
 *
 * Tools that record absolute paths (build caches, generated makefiles, object
 * files) break when the tree answers to another name inside the sandbox.
 *
 * @param root      Host tree; symbolic links are followed.
 * @param reserved  Sandbox paths created before the bind (home, tmpdir) that
 *                  the mount may neither be nor hide; NULL for none.
 * @return The canonical path of `root`, or NULL (no error pending) when
 *         binding it at its own path is unsafe and the neutral mount applies.
 */

const char *workspace_identity_mount_for(const char *root, const struct sp_strv *reserved);

/**
 * @brief Fixed, intentionally small filesystem and environment contract.
 */

struct sandbox_spec {
	const char *workspace_mount;      /**< Neutral mount of the primary root: "/workspace". */
	const char *home;                 /**< HOME inside: "/home/sandbox". */
	const char *tmpdir;               /**< TMPDIR inside: "/tmp". */
	const char *path;                 /**< Base PATH: "/usr/local/bin:/usr/bin:/bin". */
	const char *locale;               /**< LANG and LC_ALL: "en_US.UTF-8". */
	struct sp_strv *identity_files;   /**< Bound read-only: "/etc/passwd", "/etc/group". */
	const char *alternatives;         /**< Symlink directory of cc and friends. */
	struct sp_strv *toolchain_dirs;   /**< Bound read-only when present: "/opt/toolchains". */
};

/**
 * @brief Creates the default contract.
 *
 * @return A fresh spec holding the values given with each field.
 */

struct sandbox_spec *sandbox_spec_new(void);

/**
 * @brief Where a workspace rooted at `root` is exposed inside the sandbox.
 *
 * The prompt must name the path the sandbox really binds, so both go through
 * this one function. SPEAR_SANDBOX_IDENTITY_MOUNT=0 restores the neutral
 * mount.
 *
 * @param root  Host root of the workspace.
 * @param spec  Contract to read the mount, home and tmpdir from; NULL for
 *              the default one.
 * @return The tree's own canonical path, or spec->workspace_mount.
 */

const char *workspace_effective_mount_root(const char *root, const struct sandbox_spec *spec);

/**
 * @brief A canonical root that all filesystem tool paths must stay within.
 *
 * The launch directory stays the primary root: relative paths resolve there
 * and nowhere else, so one string never denotes two files. A secondary root
 * is reached by absolute path only.
 */

struct workspace {
	const char *root;               /**< Canonical primary root. */
	bool allow_absolute_paths;      /**< Accept host absolute paths into the primary root. */
	struct sp_strv *extra_roots;    /**< Additional writable trees, canonical. */
};

/**
 * @brief Builds a workspace from fields taken as they are, without any check.
 *
 * @param root                  Primary root, already canonical.
 * @param allow_absolute_paths  See struct workspace.
 * @param extra_roots           Secondary roots, already canonical; NULL for none.
 * @return The workspace.
 */

struct workspace *workspace_new(const char *root, bool allow_absolute_paths,
				const struct sp_strv *extra_roots);

/**
 * @brief Builds a workspace from a directory given by the caller.
 *
 * The path has its leading ~ expanded and its symbolic links followed. The
 * extra roots are made canonical, deduplicated and freed of nesting; one that
 * does not exist, is not a directory or lies under the primary root is
 * dropped silently.
 *
 * @param path                  Directory that becomes the primary root.
 * @param allow_absolute_paths  See struct workspace.
 * @param extra_roots           Candidate secondary roots; NULL for none.
 * @return The workspace; NULL with a pending error on failure.
 * @exception PathPolicyError when `path` is not a directory.
 * @exception OSError when `path` does not exist or cannot be resolved.
 */

struct workspace *workspace_from_path(const char *path, bool allow_absolute_paths,
				      const struct sp_strv *extra_roots);

/**
 * @brief Every writable tree, primary first.
 *
 * @param self  The workspace.
 * @return A fresh list: root, then the extra roots in order.
 */

struct sp_strv *workspace_roots(const struct workspace *self);

/**
 * @brief Names the trees a refusal leaves available, and the way out of it.
 *
 * @param self                The workspace.
 * @param readable_elsewhere  Add that every other path is read-only and how
 *                            to reach it (the default behaviour is true).
 * @return The sentence, starting with a space, to append to a refusal.
 */

char *workspace_boundary_hint(const struct workspace *self, bool readable_elsewhere);

/**
 * @brief Maps each host root to the path it is exposed at inside the sandbox.
 *
 * Without identity the secondary roots go to "<primary_mount>s/<basename>",
 * made unique with a numeric suffix. With identity each secondary root keeps
 * its own path when that is safe.
 *
 * @param self           The workspace.
 * @param primary_mount  Mount of the primary root; NULL for "/workspace".
 * @param identity       The roots are bound at their own host path.
 * @return Map of host root to mount path (values are `const char *`), in the
 *         order of workspace_roots().
 */

struct sp_map *workspace_mount_map(const struct workspace *self, const char *primary_mount,
				   bool identity);

/**
 * @brief Translates a sandbox mount path back to its host path.
 *
 * Both namings are accepted: the neutral mounts and the mounts actually in
 * force. The translation is purely lexical and happens before containment is
 * checked, so a ".." out of a mount is still caught by the caller.
 *
 * @param self        The workspace.
 * @param candidate   Path as a tool received it.
 * @param from_mount  Set to true when the path named a mount; may be NULL.
 * @return The host path, or `candidate` itself when it is relative or names
 *         no mount.
 */

const char *workspace_from_mount_path(const struct workspace *self, const char *candidate,
				      bool *from_mount);

/**
 * @brief Finds the root a resolved path lies in.
 *
 * @param self      The workspace.
 * @param resolved  Canonical host path.
 * @return The first root that is `resolved` or one of its parents; NULL (no
 *         error pending) when the path is outside every root.
 */

const char *workspace_containing_root(const struct workspace *self, const char *resolved);

/**
 * @brief Resolves a user path and rejects traversal, symlink or root escapes.
 *
 * Every existing symbolic link component is followed, including in the parent
 * of a target that does not exist yet, and the canonical result is what gets
 * checked. A /tmp path resolves inside the session's scratch. A relative path
 * resolves against the primary root only; a host absolute path into the
 * primary root needs allow_absolute_paths.
 *
 * @param self        The workspace.
 * @param raw_path    Path as the user or the model wrote it.
 * @param must_exist  Refuse a path that does not exist.
 * @return The canonical host path; NULL with a pending error on refusal.
 * @exception PathPolicyError when the path is empty, escapes the workspace or
 *            the session's /tmp, or is a refused absolute path.
 * @exception PathNotFoundError when `must_exist` is set and nothing is there.
 */

char *workspace_resolve(const struct workspace *self, const char *raw_path, bool must_exist);

/**
 * @brief Formats a checked label for a path, relative to the root holding it.
 *
 * Grants no access: it only names. A path of a secondary root is qualified
 * as "<root basename>:<relative path>", a scratch file by its /tmp path, and
 * a root itself is ".".
 *
 * @param self  The workspace.
 * @param path  Absolute path, or a path relative to the primary root.
 * @return The label; NULL with a pending error on refusal.
 * @exception PathPolicyError when the path is in no root and not in the
 *            session's scratch.
 */

char *workspace_relative(const struct workspace *self, const char *path);

#endif
