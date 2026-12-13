/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The workspace boundary and where the sandbox exposes it.
 *
 * struct workspace confines the paths of the filesystem tools to declared
 * roots; struct sandbox_spec and the mount helpers decide the path those
 * roots answer to inside the sandbox, so the prompt and the sandbox agree
 * on it.
 */

#include <client/harness/sandbox/workspace.h>

#include <client/harness/sandbox/session_scratch.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>

static const char *const runtime_mounts[] = {
	"/usr", "/bin", "/lib", "/lib64", "/etc", "/proc", "/dev", "/sys", "/run", "/boot",
};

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

const struct sp_strv *workspace_runtime_mounts(void)
{
	static struct sp_strv *mounts;
	struct sp_strv *built;
	size_t i;

	if (!mounts) {
		built = sp_strv_new();

		for (i = 0; i < SP_ARRAY_LEN(runtime_mounts); i++)
			sp_strv_push(built, runtime_mounts[i]);

		mounts = built;
	}

	return mounts;
}

/**
 * @brief Tells whether `path` lies strictly under the directory `parent`.
 *
 * @param path    Path to place.
 * @param parent  Directory; its trailing slashes do not count.
 * @return true when `path` starts with `parent` followed by a slash.
 */

static bool under(const char *path, const char *parent)
{
	return sp_startswith(path, sp_cat(sp_rstrip_chars(parent, "/"), "/", NULL));
}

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

const char *workspace_identity_mount_for(const char *root, const struct sp_strv *reserved)
{
	char *r = sp_path_realpath(root);
	size_t i;

	if (!r)
		return NULL;

	/* Would shadow the whole runtime. */

	if (sp_streq(r, "/"))
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(runtime_mounts); i++) {
		const char *m = runtime_mounts[i];

		/*
		 * At or under a runtime mount: the bind would layer on top of
		 * it, and under /usr it would make part of the read-only
		 * runtime writable.
		 */

		if (sp_streq(r, m) || sp_startswith(r, sp_cat(m, "/", NULL)))
			return NULL;

		/* An ancestor of one: mounting here hides the runtime beneath it. */

		if (under(m, r))
			return NULL;
	}

	for (i = 0; reserved && i < reserved->len; i++) {
		const char *res = reserved->items[i];

		/*
		 * The sandbox home and tmpdir are created before this bind; a
		 * mount at or above them would hide them.
		 */

		if (sp_streq(r, res) || under(res, r))
			return NULL;
	}

	return r;
}

/**
 * @brief Creates the default contract.
 *
 * @return A fresh spec holding the values given with each field.
 */

struct sandbox_spec *sandbox_spec_new(void)
{
	struct sandbox_spec *spec = SP_NEW(struct sandbox_spec);

	spec->workspace_mount = "/workspace";
	spec->home = "/home/sandbox";
	spec->tmpdir = "/tmp";

	/*
	 * /usr/local/bin first: the operator links each cross-toolchain's
	 * bin/ there, and /usr is already bound read-only.
	 */

	spec->path = "/usr/local/bin:/usr/bin:/bin";

	/* Some build tools refuse to start without a UTF-8 locale. */

	spec->locale = "en_US.UTF-8";
	spec->identity_files = sp_strv_of("/etc/passwd", "/etc/group", NULL);
	spec->alternatives = "/etc/alternatives";
	spec->toolchain_dirs = sp_strv_of("/opt/toolchains", NULL);

	return spec;
}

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

const char *workspace_effective_mount_root(const char *root, const struct sandbox_spec *spec)
{
	const char *mount;

	if (!spec)
		spec = sandbox_spec_new();

	if (sp_streq(sp_env_get("SPEAR_SANDBOX_IDENTITY_MOUNT", "1"), "0"))
		return spec->workspace_mount;

	mount = workspace_identity_mount_for(root, sp_strv_of(spec->home, spec->tmpdir, NULL));

	if (!mount && sp_err())
		return NULL;

	return sp_empty(mount) ? spec->workspace_mount : mount;
}

/**
 * @brief Builds a workspace from fields taken as they are, without any check.
 *
 * @param root                  Primary root, already canonical.
 * @param allow_absolute_paths  See struct workspace.
 * @param extra_roots           Secondary roots, already canonical; NULL for none.
 * @return The workspace.
 */

struct workspace *workspace_new(const char *root, bool allow_absolute_paths,
				const struct sp_strv *extra_roots)
{
	struct workspace *self = SP_NEW(struct workspace);

	self->root = sp_strdup(root);
	self->allow_absolute_paths = allow_absolute_paths;
	self->extra_roots = extra_roots ? sp_strv_copy(extra_roots) : sp_strv_new();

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
 * A root nested in another would be mounted twice and make a path's label
 * ambiguous. A root that no longer exists is dropped rather than fatal: a
 * stale entry in a registry must not stop the assistant from starting.
 *
 * @param root        Canonical primary root.
 * @param candidates  Candidate secondary roots; NULL for none.
 * @return The roots kept, in order; NULL with a pending error on failure.
 * @exception RuntimeError when a candidate is a symbolic link loop.
 */

static struct sp_strv *canonical_extra_roots(const char *root, const struct sp_strv *candidates)
{
	struct sp_strv *kept = sp_strv_new();
	struct sp_strv *outside;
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

		outside = sp_strv_new();

		for (j = 0; j < kept->len; j++) {
			if (!sp_path_is_relative_to(kept->items[j], resolved))
				sp_strv_push(outside, kept->items[j]);
		}

		kept = outside;
		sp_strv_push(kept, resolved);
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
 * @param allow_absolute_paths  See struct workspace.
 * @param extra_roots           Candidate secondary roots; NULL for none.
 * @return The workspace; NULL with a pending error on failure.
 * @exception PathPolicyError when `path` is not a directory.
 * @exception OSError when `path` does not exist or cannot be resolved.
 */

struct workspace *workspace_from_path(const char *path, bool allow_absolute_paths,
				      const struct sp_strv *extra_roots)
{
	char *root = sp_path_resolve(expanded(path), true);
	struct sp_strv *extra;

	if (!root)
		return NULL;

	if (!sp_fs_is_dir(root))
		return static_cast<struct workspace*>(sp_raise(&PathPolicyError, "workspace is not a directory: %s", root));

	extra = canonical_extra_roots(root, extra_roots);

	if (!extra)
		return NULL;

	return workspace_new(root, allow_absolute_paths, extra);
}

/**
 * @brief Every writable tree, primary first.
 *
 * @param self  The workspace.
 * @return A fresh list: root, then the extra roots in order.
 */

struct sp_strv *workspace_roots(const struct workspace *self)
{
	struct sp_strv *roots = sp_strv_of(self->root, NULL);

	sp_strv_extend(roots, self->extra_roots);

	return roots;
}

/**
 * @brief Names the trees a refusal leaves available, and the way out of it.
 *
 * @param self                The workspace.
 * @param readable_elsewhere  Add that every other path is read-only and how
 *                            to reach it (the default behaviour is true).
 * @return The sentence, starting with a space, to append to a refusal.
 */

char *workspace_boundary_hint(const struct workspace *self, bool readable_elsewhere)
{
	struct sp_strv *roots = workspace_roots(self);
	struct sp_strv *shown = sp_strv_slice(roots, 0, 3);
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
				   bool identity)
{
	struct sp_map *mounts = sp_map_new();
	struct sp_set *used;
	size_t i;

	if (!primary_mount)
		primary_mount = "/workspace";

	sp_map_set(mounts, self->root, (void *)primary_mount);

	if (identity) {
		/*
		 * Every root keeps its own path; nothing has to be renamed, so
		 * the map is the identity wherever that path is safe.
		 */

		for (i = 0; i < self->extra_roots->len; i++) {
			const char *extra = self->extra_roots->items[i];
			const char *mount = workspace_effective_mount_root(extra, NULL);

			if (!mount)
				return NULL;

			if (sp_streq(mount, sandbox_spec_new()->workspace_mount))
				mount = sp_fmt("%ss/%s", primary_mount, sp_path_name(extra));

			sp_map_set(mounts, extra, (void *)mount);
		}

		return mounts;
	}

	used = sp_set_new();

	for (i = 0; i < self->extra_roots->len; i++) {
		const char *extra = self->extra_roots->items[i];
		const char *base = sp_path_name(extra);
		const char *name = base;
		int64_t suffix = 2;

		/* Two roots may share a basename. */

		while (sp_set_has(used, name)) {
			name = sp_fmt("%s-%lld", base, (long long)suffix);
			suffix++;
		}

		sp_set_add(used, name);
		sp_map_set(mounts, extra, sp_fmt("%ss/%s", primary_mount, name));
	}

	return mounts;
}

/**
 * @brief Looks a path up in one mount map.
 *
 * @param mounts     Host root to mount path, values `const char *`.
 * @param candidate  Absolute path in normal form.
 * @return The host path behind `candidate`; NULL when it names no mount.
 */

static const char *host_of_mount(const struct sp_map *mounts, const char *candidate)
{
	const char *host;
	void *mount;

	SP_MAP_FOREACH(mounts, host, mount) {
		char *mount_path = sp_path_pure(static_cast<const char*>(mount));

		if (sp_streq(candidate, mount_path))
			return sp_path_pure(host);

		if (sp_path_is_relative_to(candidate, mount_path))
			return sp_path_div(host, sp_path_relative_to(candidate, mount_path), NULL);
	}

	return NULL;
}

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
				      bool *from_mount)
{
	const char *effective, *host;
	struct sp_map *mounts;

	candidate = sp_path_pure(candidate);

	if (from_mount)
		*from_mount = false;

	if (!sp_path_isabs(candidate))
		return candidate;

	/*
	 * Both namings are accepted: the neutral literals, and the mounts
	 * actually in force. Under the identity mount the latter are the host
	 * paths themselves, which the prompt tells the model to use. The two
	 * maps are keyed by host root, so they are searched one after the
	 * other rather than merged.
	 */

	effective = workspace_effective_mount_root(self->root, NULL);

	if (!effective)
		return NULL;

	host = host_of_mount(workspace_mount_map(self, NULL, false), candidate);

	if (!host && !sp_streq(effective, sandbox_spec_new()->workspace_mount)) {
		mounts = workspace_mount_map(self, effective, true);

		if (!mounts)
			return NULL;

		host = host_of_mount(mounts, candidate);
	}

	if (!host)
		return candidate;

	if (from_mount)
		*from_mount = true;

	return host;
}

/**
 * @brief Finds the root a resolved path lies in.
 *
 * @param self      The workspace.
 * @param resolved  Canonical host path.
 * @return The first root that is `resolved` or one of its parents; NULL (no
 *         error pending) when the path is outside every root.
 */

const char *workspace_containing_root(const struct workspace *self, const char *resolved)
{
	size_t i;

	if (sp_path_is_relative_to(resolved, self->root))
		return self->root;

	for (i = 0; i < self->extra_roots->len; i++) {
		if (sp_path_is_relative_to(resolved, self->extra_roots->items[i]))
			return self->extra_roots->items[i];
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

static const char *anchored(const struct workspace *self, const char *candidate)
{
	if (sp_path_isabs(candidate))
		return candidate;

	return sp_path_div(self->root, candidate, NULL);
}

/**
 * @brief A /tmp path, resolved inside the session's scratch.
 *
 * The commands see the scratch at /tmp, so the file tools accept the same
 * name for the same file. Containment is checked after symbolic links are
 * followed: a link out of the scratch is an escape like any other.
 *
 * @param self       The workspace.
 * @param candidate  Path in normal form, ~ expanded.
 * @return The canonical host path; NULL without a pending error when the
 *         path does not name the scratch, NULL with one on refusal.
 * @exception PathPolicyError when the path leaves the scratch through a link.
 */

static char *scratch_path(const struct workspace *self, const char *candidate)
{
	const char *host = session_scratch_to_host(candidate);
	char *lexical = sp_path_pure(sp_path_normpath(candidate));
	const char *root;
	char *resolved;

	if (!host)
		return NULL;

	/*
	 * A declared tree that itself lives under the host's /tmp keeps its
	 * own path: the sandbox mounts it there, over the scratch.
	 */

	if (workspace_containing_root(self, lexical))
		return NULL;

	root = session_scratch_directory(true);
	resolved = sp_path_resolve(host, false);

	if (!resolved)
		return NULL;

	if (!root || !(sp_streq(resolved, root) || sp_path_is_relative_to(resolved, root)))
		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the session's /tmp"));

	return resolved;
}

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

char *workspace_resolve(const struct workspace *self, const char *raw_path, bool must_exist)
{
	char *value = sp_strip(raw_path);
	char *scratch, *resolved, *shown;
	const char *candidate, *containing;
	bool from_mount = false;

	if (!*value)
		return static_cast<char*>(sp_raise(&PathPolicyError, "path is empty"));

	scratch = scratch_path(self, expanded(value));

	if (scratch) {
		if (must_exist && !sp_fs_exists(scratch))
			return static_cast<char*>(sp_raise(&PathNotFoundError, "path does not exist: %s", value));

		return scratch;
	}

	if (sp_err())
		return NULL;

	candidate = workspace_from_mount_path(self, expanded(value), &from_mount);

	if (!candidate)
		return NULL;

	resolved = sp_path_resolve(anchored(self, candidate), false);

	if (!resolved)
		return NULL;

	if (sp_path_isabs(candidate)) {
		/*
		 * An absolute path is how a secondary root is reached at all.
		 * Into the primary root it stays gated by the flag, so
		 * declaring extra roots never silently widens what the launch
		 * directory accepts.
		 */

		containing = workspace_containing_root(self, resolved);

		if (!containing)
			return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace.%s",
					workspace_boundary_hint(self, true)));

		/*
		 * The flag gates host absolute paths into the launch
		 * directory. A mount path is the sandbox's own naming, which
		 * the harness itself told the model to use.
		 */

		if (sp_streq(containing, self->root) && !self->allow_absolute_paths &&
		    !from_mount) {
			shown = sp_path_relative_to(resolved, self->root);

			return static_cast<char*>(sp_raise(&PathPolicyError,
					"absolute paths are not allowed for the launch directory — "
					"pass it relative to %s, e.g. '%s'",
					self->root, sp_empty(shown) ? "." : shown));
		}
	} else if (!sp_path_is_relative_to(resolved, self->root)) {
		/* Relative paths resolve against the primary root only. */

		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace.%s",
				workspace_boundary_hint(self, true)));
	}

	if (must_exist && !sp_fs_exists(resolved))
		return static_cast<char*>(sp_raise(&PathNotFoundError, "path does not exist: %s", value));

	return resolved;
}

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

char *workspace_relative(const struct workspace *self, const char *path)
{
	char *candidate = expanded(path);
	char *resolved, *label;
	const char *scratch, *containing;

	/*
	 * Audit callers may hold an already-resolved absolute path even when
	 * user-supplied absolute paths are disabled. This only formats a
	 * checked label; it never grants access.
	 */

	resolved = sp_path_resolve(anchored(self, candidate), false);

	if (!resolved)
		return NULL;

	scratch = session_scratch_label(resolved);
	containing = workspace_containing_root(self, resolved);

	if (scratch && !containing)
		return sp_strdup(scratch);

	if (!containing)
		return static_cast<char*>(sp_raise(&PathPolicyError, "path escapes the workspace"));

	label = sp_path_relative_to(resolved, containing);

	if (sp_empty(label))
		label = (char*)".";

	/*
	 * Secondary roots are qualified so a label can never be mistaken for
	 * a file of the launch directory, in the audit trail above all.
	 */

	if (sp_streq(containing, self->root))
		return label;

	return sp_fmt("%s:%s", sp_path_name(containing), label);
}
