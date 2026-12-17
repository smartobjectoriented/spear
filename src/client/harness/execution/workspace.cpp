/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The workspace boundary of the filesystem tools.
 *
 * Workspace confines the paths of the filesystem tools to declared roots,
 * /tmp and the session's scratch.
 */

#include <client/harness/execution/workspace.h>

#include <client/harness/execution/session_scratch.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>

/**
 * @brief Builds a workspace from fields taken as they are, without any check.
 *
 * @param root                  Primary root, already canonical.
 * @param extra_roots           Secondary roots, already canonical; NULL for none.
 * @return The workspace.
 */

Workspace *Workspace::create(const char *root, const Strv *extra_roots)
{
	Workspace *self = SP_NEW(Workspace);

	self->root = sp_strdup(root);
	self->extra_roots = extra_roots ? extra_roots->copy() : Strv::create();

	return self;
}

/**
 * @brief A path as written by a user: normal form, leading ~ expanded.
 *
 * @param path  Path as written.
 * @return The path, still relative when it was.
 */

static char *expanded(const char *path)
{
	return sp_path_pure(sp_path_expanduser(sp_path_pure(path)));
}

/**
 * @brief Canonical, deduplicated, non-nested, existing directories.
 *
 * A root nested in another would make a path's label ambiguous. A root that no longer exists is dropped rather than fatal: a
 * stale entry in a registry must not stop the assistant from starting.
 *
 * @param root        Canonical primary root.
 * @param candidates  Candidate secondary roots; NULL for none.
 * @return The roots kept, in order; NULL with a pending error on failure.
 * @exception RuntimeError when a candidate is a symbolic link loop.
 */

static Strv *canonical_extra_roots(const char *root, const Strv *candidates)
{
	Strv *kept = Strv::create();
	Strv *outside;
	size_t i, j;

	for (i = 0; candidates && i < candidates->len; i++) {
		char *resolved = sp_path_resolve(expanded(candidates->items[i]), true);
		bool nested = false;

		if (!resolved) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();

			continue;
		}

		if (!sp_fs_is_dir(resolved))
			continue;

		if (sp_streq(resolved, root) || sp_path_is_relative_to(resolved, root))
			continue;

		for (j = 0; j < kept->len; j++) {
			if (sp_path_is_relative_to(resolved, kept->items[j]))
				nested = true;
		}

		if (nested)
			continue;

		outside = Strv::create();

		for (j = 0; j < kept->len; j++) {
			if (!sp_path_is_relative_to(kept->items[j], resolved))
				outside->push(kept->items[j]);
		}

		kept = outside;
		kept->push(resolved);
	}

	return kept;
}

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

Workspace *Workspace::from_path(const char *path, const Strv *extra_roots)
{
	char *root = sp_path_resolve(expanded(path), true);
	Strv *extra;

	if (!root)
		return NULL;

	if (!sp_fs_is_dir(root))
		return static_cast<Workspace*>(sp_raise(&PathPolicyError, "workspace is not a directory: %s", root));

	extra = canonical_extra_roots(root, extra_roots);

	if (!extra)
		return NULL;

	return Workspace::create(root, extra);
}

/**
 * @brief Every writable tree, primary first.
 *
 * @return A fresh list: root, then the extra roots in order.
 */

Strv *Workspace::roots() const
{
	Strv *roots = Strv::of(this->root, NULL);

	roots->extend(this->extra_roots);

	return roots;
}

/**
 * @brief Names the trees a refusal leaves available, and the way out of it.
 *
 * @param readable_elsewhere  Add that every other path is read-only and how
 *                            to reach it (the default behaviour is true).
 * @return The sentence, starting with a space, to append to a refusal.
 */

char *Workspace::boundary_hint(bool readable_elsewhere) const
{
	Strv *roots = this->roots();
	Strv *shown = Strv::slice(roots, 0, 3);
	int64_t more = (int64_t)roots->len - (int64_t)shown->len;
	char *listed = sp_join(", ", shown);
	char *hint;

	if (more > 0)
		listed = sp_fmt("%s (+%lld more)", listed, (long long)more);

	hint = sp_fmt(" Writable trees: %s.", listed);

	if (readable_elsewhere)
		hint = sp_cat(hint,
			      " Anywhere else is READ-ONLY and reachable by absolute path,"
			      " from bash (cat/sed/ls/grep) and from read_file and"
			      " search_files. To make a tree writable, declare it as a corpus.",
			      NULL);

	return hint;
}

/**
 * @brief Finds the root a resolved path lies in.
 *
 * @param resolved  Canonical host path.
 * @return The first root that is `resolved` or one of its parents; NULL (no
 *         error pending) when the path is outside every root.
 */

const char *Workspace::containing_root(const char *resolved) const
{
	size_t i;

	if (sp_path_is_relative_to(resolved, this->root))
		return this->root;

	for (i = 0; i < this->extra_roots->len; i++) {
		if (sp_path_is_relative_to(resolved, this->extra_roots->items[i]))
			return this->extra_roots->items[i];
	}

	return NULL;
}

/**
 * @brief Anchors a path at the primary root unless it is absolute.
 *
 * @param self       The workspace.
 * @param candidate  Path in normal form.
 * @return `candidate` when absolute, else the primary root joined to it.
 */

static const char *anchored(const Workspace *self, const char *candidate)
{
	if (sp_path_isabs(candidate))
		return candidate;

	return sp_path_div(self->root, candidate, NULL);
}

/**
 * @brief Tells whether a canonical path lies in a temporary area.
 *
 * @param path  Canonical host path.
 * @return true when it is /tmp, the session's scratch, or under either.
 */

static bool temporary(const char *path)
{
	const char *tmp = sp_path_resolve("/tmp", false);

	if (!tmp)
		sp_err_clear();

	return (tmp && (sp_streq(path, tmp) || sp_path_is_relative_to(path, tmp))) ||
	       session_scratch_contains(path);
}

/**
 * @brief A path under /tmp or in the session's scratch, outside every root.
 *
 * The file tools name temporary files as the commands do. Containment is
 * checked after symbolic links are followed: a link out of the temporary area
 * is an escape like any other.
 *
 * @param self       The workspace.
 * @param candidate  Path in normal form, ~ expanded.
 * @return The canonical host path; NULL without a pending error when the
 *         path names no temporary area, NULL with one on refusal.
 * @exception PathPolicyError when the path leaves the area through a link.
 */

static char *temporary_path(const Workspace *self, const char *candidate)
{
	char *lexical = sp_path_pure(sp_path_normpath(candidate));
	char *resolved;

	if (!sp_path_isabs(lexical) || self->containing_root(lexical) ||
	    !(sp_streq(lexical, "/tmp") || sp_startswith(lexical, "/tmp/") ||
	      session_scratch_contains(lexical)))
		return NULL;

	resolved = sp_path_resolve(lexical, false);

	if (!resolved)
		return NULL;

	if (!temporary(resolved) && !self->containing_root(resolved))
		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes /tmp"));

	return resolved;
}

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

char *Workspace::resolve(const char *raw_path, bool must_exist) const
{
	char *value = sp_strip(raw_path);
	char *scratch, *resolved;
	const char *candidate, *containing;

	if (!*value)
		return static_cast<char*>(sp_raise(&PathPolicyError, "path is empty"));

	scratch = temporary_path(this, expanded(value));

	if (scratch) {
		if (must_exist && !sp_fs_exists(scratch))
			return static_cast<char*>(sp_raise(&PathNotFoundError, "path does not exist: %s", value));

		return scratch;
	}

	if (sp_err())
		return NULL;

	candidate = expanded(value);

	resolved = sp_path_resolve(anchored(this, candidate), false);

	if (!resolved)
		return NULL;

	if (sp_path_isabs(candidate)) {
		/* An absolute path is how a secondary root is reached at all. */

		containing = this->containing_root(resolved);

		if (!containing)
			return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace.%s",
					this->boundary_hint(true)));
	} else if (!sp_path_is_relative_to(resolved, this->root)) {
		/* Relative paths resolve against the primary root only. */

		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace.%s",
				this->boundary_hint(true)));
	}

	if (must_exist && !sp_fs_exists(resolved))
		return static_cast<char*>(sp_raise(&PathNotFoundError, "path does not exist: %s", value));

	return resolved;
}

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

char *Workspace::relative(const char *path) const
{
	char *candidate = expanded(path);
	char *resolved, *label;
	const char *containing;

	/*
	 * Audit callers may hold an already-resolved absolute path even when
	 * user-supplied absolute paths are disabled. This only formats a
	 * checked label; it never grants access.
	 */

	resolved = sp_path_resolve(anchored(this, candidate), false);

	if (!resolved)
		return NULL;

	containing = this->containing_root(resolved);

	if (!containing && temporary(resolved))
		return resolved;

	if (!containing)
		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace"));

	label = sp_path_relative_to(resolved, containing);

	if (sp_empty(label))
		label = (char*)".";

	/*
	 * Secondary roots are qualified so a label can never be mistaken for
	 * a file of the launch directory, in the audit trail above all.
	 */

	if (sp_streq(containing, this->root))
		return label;

	return sp_fmt("%s:%s", sp_path_name(containing), label);
}
