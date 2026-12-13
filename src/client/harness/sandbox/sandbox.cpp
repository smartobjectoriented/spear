/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Bubblewrap sandbox that runs authorized commands.
 *
 * struct bubblewrap_sandbox confines an already-authorized argv: its mounts,
 * its optional slirp4netns network and the resource limits it applies. It is
 * fail-closed: a contract that cannot be honoured yields a "failed" result,
 * never an unconfined execution.
 */

#include <client/harness/sandbox/sandbox.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/write_protection.h>
#include <client/harness/sandbox/session_scratch.h>
#include <client/runtime/cancellation.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_shlex.h>

/**
 * @brief The value of a sandbox availability state.
 *
 * @param availability  The state.
 * @return The string given with each enumerator.
 */

const char *sandbox_availability_str(enum sandbox_availability availability)
{
	switch (availability) {
	case SANDBOX_AVAILABILITY_UNKNOWN:
		return "unknown";
	case SANDBOX_AVAILABILITY_AVAILABLE:
		return "available";
	case SANDBOX_AVAILABILITY_ABSENT:
		return "absent";
	case SANDBOX_AVAILABILITY_INEXECUTABLE:
		return "inexecutable";
	case SANDBOX_AVAILABILITY_REFUSED:
		return "refused";
	}

	return "unknown";
}

/**
 * @brief Seconds since the epoch, as the clock on the wall reads them.
 *
 * @return The time, with sub-second precision.
 */

static double wall_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Seconds of a clock that never goes backwards, for deadlines.
 *
 * @return The time, with sub-second precision.
 */

static double monotonic_time(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Builds a result with its output and exit code.
 *
 * @param status     Status of the result.
 * @param summary    One-line account.
 * @param out        stdout; NULL for "".
 * @param err        stderr; NULL for "".
 * @param exit_code  Int, or NULL when nothing exited.
 * @return The result.
 */

static struct tool_result *result_with(const char *status, const char *summary, const char *out,
				       const char *err, sp_val *exit_code)
{
	struct tool_result *result = tool_result_new(status, summary);

	result->stdout = out ? out : "";
	result->stderr = err ? err : "";
	result->exit_code = exit_code;

	return result;
}

/**
 * @brief The first `n` code points of a text, as a slice [:n] takes them.
 *
 * @param text  Text; NULL reads as "".
 * @param n     Bound; negative drops that many code points from the end.
 * @return The slice.
 */

static char *head(const char *text, int64_t n)
{
	return sp_cpslice(text ? text : "", 0, n);
}

/**
 * @brief Decodes captured bytes and keeps the first `max` code points.
 *
 * @param data  Bytes; NULL for none.
 * @param len   Number of bytes.
 * @param max   Bound in code points.
 * @return The text.
 */

static char *decoded_head(const char *data, size_t len, int64_t max)
{
	return head(tool_primitives_decode_command_output((const uint8_t *)data, len), max);
}

/**
 * @brief Creates a sandbox whose availability is still unknown.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The sandbox.
 */

struct bubblewrap_sandbox *bubblewrap_sandbox_new(const struct bubblewrap_sandbox_opts *opts)
{
	struct bubblewrap_sandbox *self = SP_NEW(struct bubblewrap_sandbox);
	static const struct bubblewrap_sandbox_opts defaults = {};

	if (!opts)
		opts = &defaults;

	self->binary = opts->binary ? opts->binary : "bwrap";
	self->slirp_binary = opts->slirp_binary ? opts->slirp_binary : "slirp4netns";
	self->prlimit_binary = opts->prlimit_binary ? opts->prlimit_binary : "/usr/bin/prlimit";
	self->timeout_seconds = opts->timeout_seconds ? opts->timeout_seconds : 45;
	self->max_output_chars = opts->max_output_chars ? opts->max_output_chars : 10000;
	self->network_ready_timeout_seconds =
		opts->network_ready_timeout_seconds ? opts->network_ready_timeout_seconds : 5;
	self->spec = opts->spec ? opts->spec : sandbox_spec_new();
	self->scope_runner = opts->scope_runner ? opts->scope_runner
						: systemd_scope_runner_new(NULL);
	self->availability = SANDBOX_AVAILABILITY_UNKNOWN;
	self->network_containment_failed = false;

	/* NULL until the helper's option set has been probed once. */

	self->slirp_pinned_namespaces = NULL;

	/* Set on first use: one /tmp for the whole session. */

	self->session_tmpdir = NULL;

	return self;
}

/**
 * @brief Checks that a profile and a network backend fit together.
 *
 * GPU, ssh, container runtime and secrets profiles are refused: the sandbox
 * does not implement them.
 *
 * @param profile  Execution contract; NULL for none.
 * @param backend  Network backend the run is for.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when they do not fit.
 */

static int validate_profile(const struct execution_profile *profile, enum network_backend backend)
{
	static const enum tool_primitives_capability unimplemented[] = {
		TOOL_PRIMITIVES_CAPABILITY_GPU,
		TOOL_PRIMITIVES_CAPABILITY_SSH,
		TOOL_PRIMITIVES_CAPABILITY_CONTAINER_RUNTIME,
		TOOL_PRIMITIVES_CAPABILITY_SECRETS,
	};
	struct sp_strv *unsupported = sp_strv_new();
	size_t i;

	if (!profile) {
		if (backend != NETWORK_BACKEND_CLOSED)
			return SP_RAISE_INT(
				&ValueError,
				"slirp4netns backend requires a network execution profile");

		return 0;
	}

	for (i = 0; i < SP_ARRAY_LEN(unimplemented); i++) {
		const char *value = tool_primitives_capability_str(unimplemented[i]);

		if (sp_set_has(profile->capabilities, value))
			sp_strv_push(unsupported, value);
	}

	if (unsupported->len) {
		sp_strv_sort(unsupported);

		return SP_RAISE_INT(&ValueError, "capability/profile not implemented: %s",
				    sp_join(", ", unsupported));
	}

	if (profile->network && backend != NETWORK_BACKEND_SLIRP4NETNS)
		return SP_RAISE_INT(&ValueError,
				    "network execution profile requires slirp4netns backend");

	if (!profile->network && backend != NETWORK_BACKEND_CLOSED)
		return SP_RAISE_INT(&ValueError, "slirp4netns backend requires network capability");

	return 0;
}

/**
 * @brief Preflights once and retains both success and terminal failures.
 *
 * @param self       The sandbox; its availability is updated.
 * @param workspace  Workspace the preflight command runs in.
 * @return An "ok" result when the sandbox is usable, a "failed" one when it
 *         is not; NULL with a pending error on failure of the preflight run.
 * @exception OSError as bubblewrap_sandbox_run().
 */

struct tool_result *bubblewrap_sandbox_ensure_available(struct bubblewrap_sandbox *self,
							const struct workspace *workspace)
{
	struct tool_result *result;

	if (self->availability == SANDBOX_AVAILABILITY_AVAILABLE)
		return tool_result_new("ok", "bubblewrap sandbox available");

	if (self->availability == SANDBOX_AVAILABILITY_ABSENT ||
	    self->availability == SANDBOX_AVAILABILITY_INEXECUTABLE ||
	    self->availability == SANDBOX_AVAILABILITY_REFUSED)
		return tool_result_new("failed", "bubblewrap sandbox unavailable");

	result = bubblewrap_sandbox_preflight(self, workspace);

	if (!result)
		return NULL;

	if (tool_result_ok(result))
		self->availability = SANDBOX_AVAILABILITY_AVAILABLE;
	else if (self->availability == SANDBOX_AVAILABILITY_UNKNOWN)
		self->availability = SANDBOX_AVAILABILITY_REFUSED;

	return result;
}

/**
 * @brief Gives the session one /tmp instead of a fresh one per command.
 *
 * A tmpfs lives and dies with each bwrap invocation, so a binary compiled to
 * /tmp would vanish before the next command could run it. The session's
 * scratch is bound instead: one per process, outside the workspace, private
 * to the session, and the directory the file tools map /tmp onto.
 *
 * @param self  The sandbox; session_tmpdir is recorded.
 * @return The mount options; a fresh tmpfs when there is no scratch.
 */

static struct sp_strv *tmpdir_argv(struct bubblewrap_sandbox *self)
{
	const char *scratch = session_scratch_directory(true);

	/* Degrade, never fail. */

	if (!scratch)
		return sp_strv_of("--tmpfs", self->spec->tmpdir, NULL);

	self->session_tmpdir = scratch;

	return sp_strv_of("--bind", self->session_tmpdir, self->spec->tmpdir, NULL);
}

/**
 * @brief The host directory bound at /tmp, once the first command made it.
 *
 * @param self  The sandbox.
 * @return The directory; NULL (no error pending) before the first argv, or
 *         when the session has no scratch and a tmpfs is used instead.
 */

const char *bubblewrap_sandbox_session_tmpdir(const struct bubblewrap_sandbox *self)
{
	return self->session_tmpdir;
}

/**
 * @brief Tells whether a profile grants no workspace access at all.
 *
 * @param profile  Execution contract; NULL for the legacy read/write bind.
 * @return true when the profile neither reads nor writes the workspace.
 */

static bool no_workspace_access(const struct execution_profile *profile)
{
	return profile && !profile->workspace_read && !profile->workspace_write;
}

/**
 * @brief The path the primary workspace answers to inside the sandbox.
 *
 * The tree's own host path by default, so a build tree configured outside
 * keeps working inside; the neutral mount when that path is unsafe, when
 * SPEAR_SANDBOX_IDENTITY_MOUNT=0, or when the profile grants no workspace
 * access at all.
 *
 * @param self       The sandbox.
 * @param workspace  The workspace.
 * @param profile    Execution contract; NULL for the legacy read/write bind.
 * @return The mount path.
 */

const char *bubblewrap_sandbox_mount_root(const struct bubblewrap_sandbox *self,
					  const struct workspace *workspace,
					  const struct execution_profile *profile)
{
	/* An empty directory: nothing to name. */

	if (no_workspace_access(profile))
		return self->spec->workspace_mount;

	return workspace_effective_mount_root(workspace->root, self->spec);
}

static struct sp_strv *protection_argv(const struct workspace *workspace,
				       const struct execution_profile *profile,
				       const struct sp_map *mounts);

/**
 * @brief Materialises exactly the workspace access the profile grants.
 *
 * A NULL profile is kept only for legacy direct callers and gives the
 * read/write bind; command paths pass an explicit profile.
 *
 * @param self       The sandbox.
 * @param workspace  The workspace.
 * @param profile    Execution contract, or NULL.
 * @return The mount options; NULL with a pending error.
 * @exception OSError when the workspace root no longer resolves.
 */

static struct sp_strv *workspace_mount_argv(const struct bubblewrap_sandbox *self,
					    const struct workspace *workspace,
					    const struct execution_profile *profile)
{
	const char *flag, *root_mount;
	struct sp_strv *argv;
	struct sp_map *mounts;
	char *root;
	size_t i;

	/* No read access at all: an empty directory, and no secondary tree either. */

	if (no_workspace_access(profile))
		return sp_strv_of("--dir", self->spec->workspace_mount, NULL);

	flag = (!profile || profile->workspace_write) ? "--bind" : "--ro-bind";
	root_mount = bubblewrap_sandbox_mount_root(self, workspace, profile);

	if (!root_mount)
		return NULL;

	mounts = workspace_mount_map(workspace, root_mount,
				     !sp_streq(root_mount, self->spec->workspace_mount));

	if (!mounts)
		return NULL;

	root = sp_path_resolve(workspace->root, true);

	if (!root)
		return NULL;

	/* Primary first, so the argv of a single-root workspace is unchanged. */

	argv = sp_strv_of(flag, root, root_mount, NULL);

	for (i = 0; i < workspace->extra_roots->len; i++) {
		const char *extra = workspace->extra_roots->items[i];

		sp_strv_push(argv, flag);
		sp_strv_push(argv, extra);
		sp_strv_push(argv, static_cast<const char*>(sp_map_get(mounts, extra)));
	}

	if (profile && profile->workspace_write)
		sp_strv_extend(argv, protection_argv(workspace, profile, mounts));

	return argv;
}

/**
 * @brief Canonical path, falling back to the absolute normal form.
 *
 * @param path  Path to resolve; never fails.
 * @return The canonical path.
 */

static char *real(const char *path)
{
	char *resolved = sp_path_realpath(path);

	if (resolved)
		return resolved;

	sp_err_clear();
	resolved = sp_path_abspath(path);

	if (resolved)
		return resolved;

	sp_err_clear();

	return sp_path_normpath(path);
}

/**
 * @brief One host path bound again over a writable tree.
 */

struct protected_bind {
	const char *path; /**< Host path. */
	bool writable;    /**< Bound writable again rather than read-only. */
};

/**
 * @brief Host paths under the writable trees bound again, outermost first.
 *
 * Read-only, what the command may not write. Writable again, the git
 * directories its own git commands keep their records in when one lies under
 * a path bound read-only, and the directories a session cleanup removes
 * from. A path bound the way the nearest bound one around it already is
 * adds nothing.
 *
 * @param workspace  The workspace.
 * @param profile    Execution contract with workspace write access.
 * @return The binds, as struct protected_bind, in sorted path order.
 */

static struct sp_vec *protected_paths(const struct workspace *workspace,
				      const struct execution_profile *profile)
{
	struct sp_strv *roots = workspace_roots(workspace);
	struct sp_strv *git_unlocked = sp_strv_new();
	struct sp_set *unlocked = sp_set_new();
	struct sp_map *found = sp_map_new();
	struct sp_vec *kept = sp_vec_new();
	struct sp_strv *paths, *unlocked_paths;
	static int ro, rw;
	size_t i, j;

	for (i = 0; i < profile->git_dirs->len; i++) {
		char *path = real(profile->git_dirs->items[i]);

		if (!sp_strv_contains(git_unlocked, path))
			sp_strv_push(git_unlocked, path);

		sp_set_add(unlocked, path);
	}

	/*
	 * A cleanup removes what the session created; the directory it sits
	 * in may lie in a tree bound read-only, and removing needs it writable.
	 */

	for (i = 0; i < profile->cleanup_paths->len; i++) {
		const char *path = sp_rstrip_chars(profile->cleanup_paths->items[i], "/");

		sp_set_add(unlocked, sp_path_dirname(path));
	}

	for (i = 0; i < roots->len; i++) {
		struct protected_trees *trees = write_protection_trees(roots->items[i]);

		for (j = 0; j < trees->git->len; j++) {
			if (!sp_set_has(unlocked, real(trees->git->items[j])))
				sp_map_set(found, trees->git->items[j], &ro);
		}

		if (profile->guard_outputs) {
			for (j = 0; j < trees->outputs->len; j++)
				sp_map_set(found, trees->outputs->items[j], &ro);

			for (j = 0; j < trees->control->len; j++)
				sp_map_set(found, trees->control->items[j], &ro);
		}
	}

	/*
	 * Previously refused git metadata comes back here too. A validated git
	 * command must replace its index, refs and lock files atomically, and a
	 * separate bind on one of them defeats the repository-level grant
	 * (rename fails with EBUSY), so the unlocked repositories are skipped.
	 * Cleanup grants do not get this exception.
	 */

	for (i = 0; i < profile->protected_paths->len; i++) {
		const char *path = profile->protected_paths->items[i];

		if (sp_empty(write_protection_within(real(path), git_unlocked)))
			sp_map_set(found, path, &ro);
	}

	unlocked_paths = sp_set_items(unlocked);

	for (i = 0; i < unlocked_paths->len; i++)
		sp_map_set(found, unlocked_paths->items[i], &rw);

	paths = sp_map_keys(found);
	sp_strv_sort(paths);

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		bool writable = sp_map_get(found, path) == &rw;
		bool around = true;
		struct protected_bind *bind;

		if (sp_empty(write_protection_within(path, roots)) || sp_strv_contains(roots, path))
			continue;

		for (j = 0; j < kept->len; j++) {
			struct protected_bind *parent = SP_VEC_AT(struct protected_bind, kept, j);

			if (sp_startswith(path, sp_cat(sp_rstrip_chars(parent->path, "/"), "/",
						       NULL)))
				around = parent->writable;
		}

		if (writable == around)
			continue;

		bind = SP_NEW(struct protected_bind);
		bind->path = path;
		bind->writable = writable;
		sp_vec_push(kept, bind);
	}

	return kept;
}

/**
 * @brief Binds what may not be written back read-only, over the writable trees.
 *
 * After the workspace binds, since in bwrap the later bind is the one in
 * force, and at the path the tree has inside. "-try": a path gone by then
 * has nothing left to protect.
 *
 * @param workspace  The workspace.
 * @param profile    Execution contract with workspace write access.
 * @param mounts     Host root to mount path, values `const char *`.
 * @return The mount options.
 */

static struct sp_strv *protection_argv(const struct workspace *workspace,
				       const struct execution_profile *profile,
				       const struct sp_map *mounts)
{
	struct sp_strv *argv = sp_strv_new();
	struct sp_strv *roots = workspace_roots(workspace);
	struct sp_vec *binds = protected_paths(workspace, profile);
	size_t i;

	for (i = 0; i < binds->len; i++) {
		struct protected_bind *bind = SP_VEC_AT(struct protected_bind, binds, i);
		const char *root = write_protection_within(bind->path, roots);
		char *inside = sp_cat(static_cast<const char*>(sp_map_get(mounts, root)), bind->path + strlen(root), NULL);

		sp_strv_push(argv, bind->writable ? "--bind-try" : "--ro-bind-try");
		sp_strv_push(argv, bind->path);
		sp_strv_push(argv, inside);
	}

	return argv;
}

/**
 * @brief The toolchain directories to bind: the spec's, and the launcher's.
 *
 * The launcher names in SPEAR_TOOLCHAINS each directory it bound into the
 * container; one the sandbox did not bind would leave its compilers on the
 * PATH and unreachable.
 *
 * @param self  The sandbox.
 * @return The existing directories, each once, the spec's first.
 */

static struct sp_strv *toolchain_dirs(const struct bubblewrap_sandbox *self)
{
	struct sp_strv *candidates = sp_strv_copy(self->spec->toolchain_dirs);
	struct sp_strv *found = sp_strv_new();
	size_t i;

	sp_strv_extend(candidates, sp_split(sp_env_get("SPEAR_TOOLCHAINS", ""), ":"));

	for (i = 0; i < candidates->len; i++) {
		const char *extra = candidates->items[i];

		if (*extra && !sp_strv_contains(found, extra) && sp_fs_is_dir(extra))
			sp_strv_push(found, extra);
	}

	return found;
}

/**
 * @brief The sandbox PATH: the caller's toolchain entries, then the spec's.
 *
 * --clearenv drops the PATH the launcher built, and with it every
 * cross-compiler it put there. An entry is kept only when it lies under a
 * bound toolchain directory, in the caller's order, so the toolchain the
 * operator named first still wins.
 *
 * @param self  The sandbox.
 * @return The PATH value.
 */

static char *command_path(const struct bubblewrap_sandbox *self)
{
	struct sp_strv *dirs = toolchain_dirs(self);
	struct sp_strv *entries = sp_split(sp_env_get("PATH", ""), ":");
	struct sp_strv *kept = sp_strv_new();
	size_t i, j;

	for (i = 0; i < dirs->len; i++)
		dirs->items[i] = sp_cat(sp_rstrip_chars(dirs->items[i], "/"), "/", NULL);

	for (i = 0; i < entries->len; i++) {
		const char *entry = entries->items[i];
		bool under = false;

		for (j = 0; j < dirs->len; j++) {
			if (sp_startswith(entry, dirs->items[j]))
				under = true;
		}

		if (*entry && !sp_strv_contains(kept, entry) && under)
			sp_strv_push(kept, entry);
	}

	sp_strv_push(kept, self->spec->path);

	return sp_join(":", kept);
}

/**
 * @brief Exposes the vetted outside paths, read-only, at their own path.
 *
 * "--ro-bind-try": the path was checked when the command was classified, and
 * a file that disappears in between must make the command report ENOENT,
 * not make bwrap fail to start. What lies under a bound directory was not
 * vetted, so the credentials it holds are masked.
 *
 * @param profile  Execution contract, or NULL.
 * @return The mount options.
 */

static struct sp_strv *host_read_argv(const struct execution_profile *profile)
{
	struct sp_strv *argv = sp_strv_new();
	struct sp_strv *secrets;
	size_t i, j;

	if (!profile || !profile->host_read_paths->len)
		return argv;

	for (i = 0; i < profile->host_read_paths->len; i++) {
		const char *path = profile->host_read_paths->items[i];

		sp_strv_push(argv, "--ro-bind-try");
		sp_strv_push(argv, path);
		sp_strv_push(argv, path);
	}

	secrets = command_policy_credential_paths();

	for (i = 0; i < secrets->len; i++) {
		const char *secret = secrets->items[i];
		bool covered = false;

		for (j = 0; j < profile->host_read_paths->len; j++) {
			const char *path = profile->host_read_paths->items[j];

			if (sp_startswith(secret, sp_cat(sp_rstrip_chars(path, "/"), "/", NULL)))
				covered = true;
		}

		if (!covered)
			continue;

		if (sp_fs_is_dir(secret)) {
			sp_strv_push(argv, "--tmpfs");
			sp_strv_push(argv, secret);
		} else {
			sp_strv_push(argv, "--ro-bind");
			sp_strv_push(argv, "/dev/null");
			sp_strv_push(argv, secret);
		}
	}

	return argv;
}

/**
 * @brief Lets the validated push and the one verification fetch use the
 *        launcher's ssh agent, and nothing else.
 *
 * They get the agent socket and its known_hosts, never a key. Host keys are
 * checked strictly against that file, and the repository's own hooks and ssh
 * command are overridden, since both could otherwise run with the agent. A
 * chained command never gets the agent: a complex shell can run anything.
 *
 * @param profile  Execution contract, or NULL.
 * @return The bwrap options; empty when the agent is not granted or absent.
 */

static struct sp_strv *git_publish_argv(const struct execution_profile *profile)
{
	const char *publish, *fetch, *agent;
	char *known_hosts, *ssh;
	struct sp_stat st;

	if (!profile || profile->shell_complex)
		return sp_strv_new();

	publish = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH);
	fetch = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY);

	if (!sp_set_has(profile->capabilities, publish) &&
	    !sp_set_has(profile->capabilities, fetch))
		return sp_strv_new();

	agent = sp_env_get("SSH_AUTH_SOCK", "");
	known_hosts = sp_path_expanduser(sp_env_get("SPEAR_GIT_KNOWN_HOSTS", "~/.ssh/known_hosts"));

	if (!*agent)
		return sp_strv_new();

	if (sp_fs_stat(agent, &st) < 0) {
		sp_err_clear();

		return sp_strv_new();
	}

	if (!S_ISSOCK(st.mode))
		return sp_strv_new();

	if (!sp_fs_is_file(known_hosts))
		return sp_strv_new();

	ssh = sp_fmt("ssh -F /dev/null -o BatchMode=yes -o StrictHostKeyChecking=yes "
		     "-o UserKnownHostsFile=/dev/null -o GlobalKnownHostsFile=%s",
		     BUBBLEWRAP_SANDBOX_GIT_KNOWN_HOSTS);

	return sp_strv_of("--bind", agent, BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET,
			  "--dir", "/etc/ssh",
			  "--ro-bind", known_hosts, BUBBLEWRAP_SANDBOX_GIT_KNOWN_HOSTS,
			  "--setenv", "SSH_AUTH_SOCK", BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET,
			  "--setenv", "GIT_SSH_COMMAND", ssh,
			  "--setenv", "GIT_CONFIG_COUNT", "1",
			  "--setenv", "GIT_CONFIG_KEY_0", "core.hooksPath",
			  "--setenv", "GIT_CONFIG_VALUE_0", "/dev/null",
			  NULL);
}

/**
 * @brief Appends a descriptor option when the descriptor is given.
 *
 * @param argv  Argv to extend.
 * @param flag  Option name.
 * @param fd    Int, or NULL for none.
 */

static void push_fd(struct sp_strv *argv, const char *flag, const sp_val *fd)
{
	if (!fd)
		return;

	sp_strv_push(argv, flag);
	sp_strv_push(argv, sp_fmt("%lld", (long long)spv_as_int(fd, 0)));
}

/**
 * @brief Tells whether some bind of the argv reaches a host path.
 *
 * @param argv  Argv built so far.
 * @param path  Path that a bind destination may contain.
 * @return true when a bind's destination is the path or one of its parents.
 */

static bool bind_reaches(const struct sp_strv *argv, const char *path)
{
	size_t i;

	for (i = 0; i + 2 < argv->len; i++) {
		const char *flag = argv->items[i];

		if ((sp_streq(flag, "--bind") || sp_streq(flag, "--ro-bind") ||
		     sp_streq(flag, "--bind-try") || sp_streq(flag, "--ro-bind-try")) &&
		    sp_path_is_relative_to(path, argv->items[i + 2]))
			return true;
	}

	return false;
}

/**
 * @brief Builds a structured Bubblewrap argv; never invokes a host shell.
 *
 * The first call binds the session's scratch at /tmp and records it in
 * session_tmpdir.
 *
 * @param self          The sandbox.
 * @param workspace     Workspace to mount as the profile grants.
 * @param command_argv  Command to confine; not modified.
 * @param profile       Execution contract; NULL for the legacy read/write
 *                      bind without network.
 * @param backend       Network backend the argv is built for.
 * @param opts          Limits, network files and control descriptors; NULL
 *                      for none of them.
 * @return The complete argv, starting with the bwrap binary; NULL with a
 *         pending error on failure.
 * @exception ValueError when `command_argv` is empty, when the profile holds
 *            a capability the sandbox does not implement, or when profile
 *            and backend disagree about the network.
 * @exception OSError when the workspace root no longer resolves.
 */

struct sp_strv *
bubblewrap_sandbox_build_argv(struct bubblewrap_sandbox *self, const struct workspace *workspace,
			      const struct sp_strv *command_argv,
			      const struct execution_profile *profile, enum network_backend backend,
			      const struct bubblewrap_sandbox_build_argv_opts *opts)
{
	static const struct bubblewrap_sandbox_build_argv_opts defaults = {};
	struct sp_strv *argv, *mounts;
	const char *scratch_parent, *chdir_to;
	size_t i;

	if (!opts)
		opts = &defaults;

	if (!command_argv || !command_argv->len)
		return static_cast<struct sp_strv*>(sp_raise(&ValueError, "sandbox command argv is empty"));

	if (validate_profile(profile, backend) < 0)
		return NULL;

	argv = sp_strv_of(self->binary,
			  "--die-with-parent",
			  "--new-session",
			  "--unshare-user",
			  "--unshare-pid",
			  "--unshare-ipc",
			  "--unshare-uts",
			  "--unshare-net",
			  "--clearenv",
			  "--setenv", "PATH", command_path(self),
			  "--setenv", "HOME", self->spec->home,
			  "--setenv", "TMPDIR", self->spec->tmpdir,
			  "--setenv", "LANG", self->spec->locale,
			  "--setenv", "LC_ALL", self->spec->locale,
			  "--ro-bind", "/usr", "/usr",
			  "--symlink", "usr/bin", "/bin",
			  "--symlink", "usr/lib", "/lib",
			  "--symlink", "usr/lib64", "/lib64",
			  "--proc", "/proc",
			  "--dev", "/dev",
			  NULL);
	sp_strv_extend(argv, tmpdir_argv(self));
	sp_strv_push(argv, "--dir");
	sp_strv_push(argv, "/home");
	sp_strv_push(argv, "--dir");
	sp_strv_push(argv, self->spec->home);

	/*
	 * A tmpfs rather than a plain --dir: a real mount point, so that it
	 * can be remounted read-only once everything is in place. A writable
	 * /etc would weaken "nothing outside the workspace is writable".
	 */

	sp_strv_push(argv, "--tmpfs");
	sp_strv_push(argv, "/etc");

	/*
	 * cc, awk, editor and friends are symlinks into /etc/alternatives;
	 * without it a plain make fails with "cc: No such file or directory".
	 * Every entry is a link into /usr, already visible read-only.
	 */

	if (sp_fs_is_dir(self->spec->alternatives)) {
		sp_strv_push(argv, "--ro-bind");
		sp_strv_push(argv, self->spec->alternatives);
		sp_strv_push(argv, "/etc/alternatives");
	}

	/*
	 * Identity files, read-only: build tools resolve uids through them.
	 * They carry no secret; shadow and gshadow stay out.
	 */

	for (i = 0; i < self->spec->identity_files->len; i++) {
		const char *identity = self->spec->identity_files->items[i];

		if (sp_fs_is_file(identity)) {
			sp_strv_push(argv, "--ro-bind");
			sp_strv_push(argv, identity);
			sp_strv_push(argv, identity);
		}
	}

	/*
	 * The cross-toolchains the /usr/local/bin links point into, read-only:
	 * a toolchain is something the build reads, never writes.
	 */

	mounts = toolchain_dirs(self);

	for (i = 0; i < mounts->len; i++) {
		sp_strv_push(argv, "--ro-bind");
		sp_strv_push(argv, mounts->items[i]);
		sp_strv_push(argv, mounts->items[i]);
	}

	sp_strv_extend(argv, host_read_argv(profile));

	/*
	 * After the outside reads on purpose: a declared tree nested under one
	 * of them keeps the access the workspace grants it, the later bind
	 * being the one in force.
	 */

	mounts = workspace_mount_argv(self, workspace, profile);

	if (!mounts)
		return NULL;

	sp_strv_extend(argv, mounts);

	/*
	 * A bind that reaches the sessions' scratch gets an empty tmpfs laid
	 * over it, so no session's /tmp shows through.
	 */

	scratch_parent = session_scratch_parent();

	if (self->session_tmpdir && scratch_parent && bind_reaches(argv, scratch_parent)) {
		sp_strv_push(argv, "--tmpfs");
		sp_strv_push(argv, scratch_parent);
	}

	chdir_to = bubblewrap_sandbox_mount_root(self, workspace, profile);

	if (!chdir_to)
		return NULL;

	sp_strv_push(argv, "--chdir");
	sp_strv_push(argv, chdir_to);

	if (opts->network_files) {
		const struct sandbox_network_files *files = opts->network_files;

		/* /etc itself is already created above. */

		sp_strv_extend(argv, sp_strv_of("--ro-bind", files->resolv_conf, "/etc/resolv.conf",
						"--ro-bind", files->nsswitch_conf,
						"/etc/nsswitch.conf", NULL));

		if (files->ca_bundle)
			sp_strv_extend(argv, sp_strv_of("--dir", "/etc/ssl",
							"--dir", "/etc/ssl/certs",
							"--ro-bind", files->ca_bundle,
							"/etc/ssl/certs/ca-certificates.crt",
							NULL));
	}

	sp_strv_extend(argv, git_publish_argv(profile));

	/* Everything under /etc is placed, network files included: seal it. */

	sp_strv_push(argv, "--remount-ro");
	sp_strv_push(argv, "/etc");
	push_fd(argv, "--info-fd", opts->info_fd);
	push_fd(argv, "--block-fd", opts->block_fd);
	push_fd(argv, "--sync-fd", opts->sync_fd);

	if (opts->resource_limits && resource_limits_active(opts->resource_limits)) {
		sp_strv_push(argv, self->prlimit_binary);
		sp_strv_extend(argv, resource_limits_prlimit_options(opts->resource_limits));
		sp_strv_push(argv, "--");
	}

	sp_strv_extend(argv, command_argv);

	return argv;
}

/**
 * @brief Tells whether a helper can be run, by path or through a search path.
 *
 * @param binary     Path with a slash, or a name searched in `path`.
 * @param path       Search path for a bare name.
 * @param not_found  Set when the helper does not exist.
 * @return true when the helper exists, is a regular file and is executable.
 */

static bool runnable(const char *binary, const char *path, bool *not_found)
{
	*not_found = false;

	if (strchr(binary, '/')) {
		if (!sp_fs_exists(binary)) {
			*not_found = true;

			return false;
		}

		return sp_fs_is_file(binary) && sp_fs_access(binary, X_OK);
	}

	if (!sp_fs_which(binary, path)) {
		*not_found = true;

		return false;
	}

	return true;
}

/**
 * @brief A terminal availability result for bwrap, or NULL when runnable.
 *
 * @param self  The sandbox; its availability is set on failure.
 * @return The failed result, or NULL.
 */

static struct tool_result *binary_status(struct bubblewrap_sandbox *self)
{
	bool absent;

	if (runnable(self->binary, self->spec->path, &absent))
		return NULL;

	if (absent) {
		self->availability = SANDBOX_AVAILABILITY_ABSENT;

		return tool_result_new("failed", "bubblewrap sandbox unavailable: bwrap is absent");
	}

	self->availability = SANDBOX_AVAILABILITY_INEXECUTABLE;

	return tool_result_new("failed", "bubblewrap sandbox unavailable: bwrap is not executable");
}

/**
 * @brief A terminal result when slirp4netns cannot be run, or NULL.
 *
 * @param self  The sandbox.
 * @return The failed result, or NULL.
 */

static struct tool_result *slirp_status(const struct bubblewrap_sandbox *self)
{
	bool absent;

	if (runnable(self->slirp_binary, self->spec->path, &absent))
		return NULL;

	if (absent)
		return tool_result_new("failed",
				       "slirp4netns network backend unavailable: helper is absent");

	return tool_result_new("failed",
			       "slirp4netns network backend unavailable: helper is not executable");
}

/**
 * @brief Fails closed unless the helper can attach through pinned namespaces.
 *
 * Probed once, outside the sandbox setup, never between the info-fd read and
 * the helper spawn. There is no fallback to the attachment by pid: that form
 * is race-prone by construction.
 *
 * @param self  The sandbox; the probe's answer is kept.
 * @return The failed result, or NULL when the helper is suitable.
 */

static struct tool_result *slirp_pinned_namespace_status(struct bubblewrap_sandbox *self)
{
	struct tool_result *unsupported = tool_result_new(
		"failed", "slirp4netns network backend unavailable: "
			  "pinned namespace attachment requires --netns-type and --userns-path");
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed;
	char *options;
	bool pinned;

	if (self->slirp_pinned_namespaces)
		return spv_truthy(self->slirp_pinned_namespaces) ? NULL : unsupported;

	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	opts.timeout = 5;
	opts.env = sp_strv_new();
	completed = sp_proc_run(sp_strv_of(self->slirp_binary, "--help", NULL), &opts);

	if (!completed && !sp_err_is(&OSError))
		return NULL;

	if (!completed || completed->timed_out) {
		sp_err_clear();
		self->slirp_pinned_namespaces = spv_bool(false);

		return unsupported;
	}

	options = sp_cat(completed->out ? completed->out : "",
			 completed->err ? completed->err : "", NULL);
	pinned = strstr(options, "--netns-type") && strstr(options, "--userns-path");
	self->slirp_pinned_namespaces = spv_bool(pinned);

	return pinned ? NULL : unsupported;
}

/**
 * @brief Fails closed rather than silently dropping an active resource contract.
 *
 * @param self             The sandbox.
 * @param resource_limits  Per-process limits, or NULL.
 * @return The failed result, or NULL when prlimit is not needed or runnable.
 */

static struct tool_result *prlimit_status(const struct bubblewrap_sandbox *self,
					  const struct resource_limits *resource_limits)
{
	bool absent;

	if (!resource_limits || !resource_limits_active(resource_limits))
		return NULL;

	if (runnable(self->prlimit_binary, self->spec->path, &absent))
		return NULL;

	if (absent)
		return tool_result_new("failed", "resource limits unavailable: prlimit is absent");

	return tool_result_new("failed", "resource limits unavailable: prlimit is not executable");
}

/**
 * @brief Fails when the system interface for process descriptors is missing.
 *
 * @return The failed result, or NULL when pidfd_open and pidfd_send_signal
 *         are both available.
 */

static struct tool_result *pidfd_status(void)
{
#ifndef SYS_pidfd_open
	return tool_result_new("failed",
			       "slirp4netns network backend unavailable: pidfd_open is required");
#endif
#ifndef SYS_pidfd_send_signal
	return tool_result_new("failed",
			       "slirp4netns network backend unavailable: "
			       "pidfd_send_signal is required");
#endif
	return NULL;
}

/**
 * @brief What a killed command had written so far, from the session /tmp.
 *
 * The session wrapper writes the command's output to a file under /tmp, a
 * host directory bound for the whole session: a sandbox the cgroup killed
 * takes its processes, not that file.
 *
 * @param self     The sandbox.
 * @param started  Wall time the command started at.
 * @return The last output bytes, decoded; "" when there are none; NULL with
 *         a pending error when the file cannot be read.
 * @exception OSError when the newest output file cannot be read.
 */

static char *output_left_since(const struct bubblewrap_sandbox *self, double started)
{
	struct sp_strv *paths;
	const char *best = NULL;
	double best_mtime = 0;
	struct sp_bytes *data;
	int64_t start, len;
	size_t i;

	if (!self->session_tmpdir)
		return (char*)"";

	paths = sp_fs_glob(self->session_tmpdir, "*/out");

	if (!paths)
		return NULL;

	for (i = 0; i < paths->len; i++) {
		struct sp_stat st;

		if (sp_fs_stat(paths->items[i], &st) < 0) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();

			continue;
		}

		if (st.mtime < started - 1)
			continue;

		if (!best || st.mtime > best_mtime ||
		    (st.mtime == best_mtime && strcmp(paths->items[i], best) > 0)) {
			best = paths->items[i];
			best_mtime = st.mtime;
		}
	}

	if (!best)
		return (char*)"";

	data = sp_fs_read_bytes(best);

	if (!data)
		return NULL;

	/* The last max_output_chars bytes, a bound of 0 keeping them all. */

	len = (int64_t)data->len;
	start = -self->max_output_chars;

	if (start < 0) {
		start += len;

		if (start < 0)
			start = 0;
	} else if (start > len) {
		start = len;
	}

	return tool_primitives_decode_command_output(data->data + start, (size_t)(len - start));
}

/**
 * @brief Turns a finished bwrap run into a result.
 *
 * A sandbox ended by SIGKILL or SIGTERM while a cgroup contract was active is
 * the cgroup's doing: the kernel kills over the memory cap and systemd then
 * stops the scope. The output the session wrapper left and the limits are
 * then the evidence given.
 *
 * @param self           The sandbox.
 * @param completed      The finished run.
 * @param cgroup_limits  Contract the run was under, or NULL.
 * @param started        Wall time of the start; negative when unknown.
 * @return The result; NULL with a pending error.
 * @exception OSError when the output left by a killed command cannot be read.
 */

static struct tool_result *result_from_completed(const struct bubblewrap_sandbox *self,
						 const struct sp_proc_result *completed,
						 const struct cgroup_limits *cgroup_limits,
						 double started)
{
	char *out = decoded_head(completed->out, completed->out_len, self->max_output_chars);
	char *err = decoded_head(completed->err, completed->err_len, self->max_output_chars);
	int rc = completed->returncode;
	char *left;

	if (rc == 0)
		return result_with("ok", "bubblewrap sandbox command completed", out, err,
				   spv_int(rc));

	if ((-rc == SIGKILL || -rc == SIGTERM || rc - 128 == SIGKILL || rc - 128 == SIGTERM) &&
	    cgroup_limits && cgroup_limits_active(cgroup_limits)) {
		left = const_cast<char*>(started >= 0 ? output_left_since(self, started) : "");

		if (!left)
			return NULL;

		return result_with(
			"failed",
			sp_fmt("bubblewrap sandbox command killed: it most likely exceeded the "
			       "sandbox's resource limits (%s); %sRun less in parallel or a "
			       "smaller step.",
			       sp_join(", ", cgroup_limits_systemd_properties(cgroup_limits)),
			       *left ? "its output up to the kill follows. "
				     : "no output was kept. "),
			*left ? left : out, err, spv_int(rc));
	}

	return result_with("failed", "bubblewrap sandbox command failed", out, err, spv_int(rc));
}

/**
 * @brief Turns an environment map into the "KEY=VALUE" list a spawn takes.
 *
 * @param env  Variable to value, values `const char *`.
 * @return The list; empty for an empty map.
 */

static struct sp_strv *env_list(const struct sp_map *env)
{
	struct sp_strv *out = sp_strv_new();
	const char *key;
	void *value;

	SP_MAP_FOREACH(env, key, value)
		sp_strv_push(out, sp_fmt("%s=%s", key, (const char *)value));

	return out;
}

static struct sp_proc_result *stop_process(struct sp_popen *process, bool reap_output);
static struct tool_result *run_with_slirp(struct bubblewrap_sandbox *self,
					  const struct workspace *workspace,
					  const struct sp_strv *command_argv,
					  const struct execution_profile *profile,
					  const struct resource_limits *limits,
					  const struct cgroup_limits *cgroup_limits);

/**
 * @brief Waits for a closed-backend run, polling a cancellation token.
 *
 * @param self          The sandbox.
 * @param process       The running child.
 * @param cancellation  Token, or NULL to wait for the whole timeout at once.
 * @param cancelled     Set when the token was cancelled.
 * @return The finished or timed-out run; NULL when cancelled (no error
 *         pending) or with a pending error.
 * @exception OSError, KeyboardInterrupt from the wait.
 */

static struct sp_proc_result *wait_closed(const struct bubblewrap_sandbox *self,
					  struct sp_popen *process,
					  const struct cancellation_token *cancellation,
					  bool *cancelled)
{
	struct sp_proc_result *completed;
	double deadline, remaining;

	*cancelled = false;

	if (!cancellation)
		return sp_popen_communicate(process, NULL, 0, (double)self->timeout_seconds);

	deadline = monotonic_time() + (double)self->timeout_seconds;

	for (;;) {
		if (cancellation_token_is_cancelled(cancellation)) {
			*cancelled = true;

			return NULL;
		}

		remaining = deadline - monotonic_time();

		if (remaining <= 0) {
			completed = SP_NEW(struct sp_proc_result);
			completed->timed_out = true;

			return completed;
		}

		if (remaining > 0.1)
			remaining = 0.1;

		completed = sp_popen_communicate(process, NULL, 0, remaining);

		if (!completed || !completed->timed_out)
			return completed;
	}
}

/**
 * @brief Executes an argv in Bubblewrap and contains ordinary execution errors.
 *
 * The cgroup limits default to no contract: the sandbox is a mechanism, and
 * the production contract belongs to struct tool_runtime_command_runner. An
 * active contract that cannot be honoured fails before anything is spawned.
 * On timeout or cancellation the scope, then the process, are stopped with
 * bounded waits only.
 *
 * @param self          The sandbox.
 * @param workspace     Workspace to mount as the profile grants.
 * @param command_argv  Command to confine.
 * @param profile       Execution contract; NULL for the legacy read/write
 *                      bind without network.
 * @param backend       NETWORK_BACKEND_CLOSED, or NETWORK_BACKEND_SLIRP4NETNS
 *                      for the pidfd and slirp4netns coordinated run.
 * @param opts          Limits and cancellation; NULL for none of them.
 * @return The result: "ok", "failed", "timeout" or "cancelled", with the
 *         decoded and bounded output; NULL with a pending error on failure.
 * @exception OSError when the workspace root no longer resolves while the
 *            argv is built for the closed backend.
 */

struct tool_result *bubblewrap_sandbox_run(struct bubblewrap_sandbox *self,
					   const struct workspace *workspace,
					   const struct sp_strv *command_argv,
					   const struct execution_profile *profile,
					   enum network_backend backend,
					   const struct bubblewrap_sandbox_run_opts *opts)
{
	static const struct bubblewrap_sandbox_run_opts defaults = {};
	struct bubblewrap_sandbox_build_argv_opts build = { 0 };
	const struct cgroup_limits *cgroup_limits;
	struct tool_result *unavailable, *failed;
	struct sp_proc_opts spawn = { 0 };
	struct sp_proc_result *completed;
	struct sp_strv *bwrap_argv, *argv;
	struct sp_popen *process;
	const char *unit = NULL;
	bool cancelled;
	double started;

	if (!opts)
		opts = &defaults;

	cgroup_limits = opts->cgroup_limits ? opts->cgroup_limits
					    : cgroup_limits_new(NULL, NULL, NULL, NULL);
	unavailable = binary_status(self);

	if (unavailable)
		return unavailable;

	unavailable = prlimit_status(self, opts->resource_limits);

	if (unavailable)
		return unavailable;

	/*
	 * Fail closed before anything is spawned: an active contract that
	 * cannot be honoured never degrades to unlimited execution.
	 */

	unavailable = systemd_scope_runner_availability_for(self->scope_runner, cgroup_limits);

	if (unavailable)
		return unavailable;

	if (backend == NETWORK_BACKEND_SLIRP4NETNS) {
		if (self->network_containment_failed)
			return tool_result_new("failed", "slirp4netns network backend unavailable: "
							 "containment failure");

		unavailable = slirp_status(self);

		if (unavailable)
			return unavailable;

		unavailable = slirp_pinned_namespace_status(self);

		if (unavailable || sp_err())
			return unavailable;

		unavailable = pidfd_status();

		if (unavailable)
			return unavailable;

		if (validate_profile(profile, backend) < 0) {
			failed = tool_result_new("failed", sp_err_msg());
			sp_err_clear();

			return failed;
		}

		return run_with_slirp(self, workspace, command_argv, profile, opts->resource_limits,
				      cgroup_limits);
	}

	build.resource_limits = opts->resource_limits;
	bwrap_argv = bubblewrap_sandbox_build_argv(self, workspace, command_argv, profile, backend,
						   &build);

	if (!bwrap_argv) {
		if (!sp_err_is(&ValueError))
			return NULL;

		failed = tool_result_new("failed",
					 sp_fmt("could not build bubblewrap sandbox command: %s",
						sp_err_msg()));
		sp_err_clear();

		return failed;
	}

	/*
	 * The unit name is made before the spawn and kept for the whole run:
	 * cleanup never has to discover or guess a scope.
	 */

	if (cgroup_limits_active(cgroup_limits))
		unit = systemd_scope_runner_unit_name();

	if (unit) {
		argv = systemd_scope_runner_wrap(self->scope_runner, bwrap_argv, cgroup_limits,
						 unit);

		if (!argv)
			return NULL;

		spawn.env = env_list(systemd_scope_runner_supervisor_env(self->scope_runner));
	} else {
		argv = bwrap_argv;
		spawn.env = sp_strv_new();
	}

	spawn.stdout_mode = SP_PROC_PIPE;
	spawn.stderr_mode = SP_PROC_PIPE;
	started = wall_time();
	process = sp_popen_new(argv, &spawn);

	if (!process)
		goto os_error;

	completed = wait_closed(self, process, opts->cancellation, &cancelled);

	if (cancelled) {
		if (unit)
			systemd_scope_runner_terminate(self->scope_runner, unit);

		stop_process(process, false);

		return tool_result_new("cancelled", "bubblewrap sandbox command cancelled");
	}

	if (!completed)
		goto os_error;

	if (completed->timed_out) {
		/*
		 * systemd kills the whole scope first: it reaches descendants
		 * the process handle cannot. The pipes are then only closed,
		 * never read to EOF: a descendant may still hold them, and
		 * every wait here stays bounded.
		 */

		if (unit)
			systemd_scope_runner_terminate(self->scope_runner, unit);

		stop_process(process, false);

		return tool_result_new("timeout", sp_fmt("bubblewrap sandbox timed out after %llds",
							 (long long)self->timeout_seconds));
	}

	return result_from_completed(self, completed, cgroup_limits, started);

os_error:
	if (!sp_err_is(&OSError))
		return NULL;

	self->availability = SANDBOX_AVAILABILITY_INEXECUTABLE;
	failed = tool_result_new("failed", sp_fmt("bubblewrap sandbox unavailable: %s",
						  sp_err_msg()));
	sp_err_clear();

	return failed;
}

/**
 * @brief Closes a descriptor when it is open, ignoring errors.
 *
 * @param fd  Descriptor, or -1 for none.
 */

static void safe_close(int fd)
{
	if (fd >= 0)
		close(fd);
}

/**
 * @brief Stops a child with bounded waits: SIGTERM, then SIGKILL.
 *
 * Without reaping the output the pipes are only closed: bwrap may have
 * exited while its blocked child still holds them, and no EOF may be waited
 * for before that child is proven dead. Otherwise the pipes are read to
 * their end so that no descriptor leaks.
 *
 * @param process      The child, or NULL.
 * @param reap_output  Read the pipes to their end after the stop.
 * @return The output read when reaping, else NULL. Never leaves an error
 *         pending.
 */

static struct sp_proc_result *stop_process(struct sp_popen *process, bool reap_output)
{
	struct sp_proc_result *result;

	if (!process)
		return NULL;

	if (!sp_popen_poll(process)) {
		sp_popen_terminate(process);
		sp_err_clear();

		if (!sp_popen_wait(process, 1)) {
			sp_err_clear();
			sp_popen_kill(process);
			sp_err_clear();
			sp_popen_wait(process, 1);
			sp_err_clear();
		}
	}

	if (!reap_output) {
		sp_popen_stdout_close(process);
		sp_popen_stderr_close(process);

		return NULL;
	}

	result = sp_popen_communicate(process, NULL, 0, 1);

	if (result && result->timed_out) {
		sp_popen_kill(process);
		sp_err_clear();
		result = sp_popen_communicate(process, NULL, 0, SP_NO_TIMEOUT);
	}

	sp_err_clear();

	return result;
}

/**
 * @brief Signals the authenticated bwrap child without a pid-reuse race.
 *
 * @param pidfd  Descriptor of the child, or -1 for none.
 * @return true when the child was killed or had already exited; false when
 *         the signal could not be sent twice in a row.
 */

static bool stop_namespace_child(int pidfd)
{
	int attempt;

	if (pidfd < 0)
		return true;

	/* Retried once through the same pidfd; never by pid, which may be reused. */

	for (attempt = 0; attempt < 2; attempt++) {
		if (sp_proc_pidfd_send_signal(pidfd, SIGKILL) == 0)
			return true;

		if (sp_err_is(&ProcessLookupError)) {
			sp_err_clear();

			return true;
		}

		sp_err_clear();
	}

	return false;
}

/**
 * @brief Observes the child's end through its pidfd, never its pid.
 *
 * @param pidfd            Descriptor of the child, or -1 for none.
 * @param timeout_seconds  Bound on the wait.
 * @return true when the child is seen to have exited in time.
 */

static bool wait_pidfd_exit(int pidfd, double timeout_seconds)
{
	bool readable;

	if (pidfd < 0)
		return false;

	readable = sp_proc_fd_readable(pidfd, timeout_seconds);
	sp_err_clear();

	return readable;
}

/**
 * @brief Reads what a descriptor has, waiting for it a bounded time.
 *
 * @param fd               Descriptor.
 * @param timeout_seconds  Bound on the wait.
 * @param len              Receives the number of bytes read.
 * @return The bytes (none at the end of the stream); NULL without a pending
 *         error on timeout, NULL with one on failure.
 * @exception OSError from poll(2) or read(2).
 */

static char *wait_fd(int fd, double timeout_seconds, size_t *len)
{
	*len = 0;

	if (!sp_proc_fd_readable(fd, timeout_seconds))
		return NULL;

	return sp_proc_fd_read(fd, 8192, len);
}

/**
 * @brief Tells whether bytes form a complete UTF-8 JSON document.
 *
 * @param data  Bytes.
 * @param len   Number of bytes.
 * @return true when they decode and parse.
 */

static bool complete_json(const char *data, size_t len)
{
	sp_val *value;

	if (memchr(data, '\0', len) || !sp_utf8_valid(data, len))
		return false;

	value = sp_json_loads(sp_strndup(data, len));

	if (!value && sp_err()) {
		sp_err_clear();

		return false;
	}

	return true;
}

/**
 * @brief Reads Bubblewrap's info JSON, written in several pieces, until it parses.
 *
 * Pipe atomicity is not assumed.
 *
 * @param fd               Reading end of the info pipe.
 * @param timeout_seconds  Bound on the whole read.
 * @param out_len          Receives the number of bytes.
 * @return The bytes once they parse, or what was read when the stream ended;
 *         NULL without a pending error on timeout or an empty stream, NULL
 *         with one on failure.
 * @exception OSError from poll(2) or read(2).
 */

static char *wait_json_fd(int fd, double timeout_seconds, size_t *out_len)
{
	double deadline = monotonic_time() + timeout_seconds;
	struct sp_buf *data = sp_buf_new();

	*out_len = 0;

	while (monotonic_time() < deadline) {
		double remaining = deadline - monotonic_time();
		size_t len;
		char *chunk;

		if (remaining < 0)
			remaining = 0;

		if (!sp_proc_fd_readable(fd, remaining))
			return NULL;

		chunk = sp_proc_fd_read(fd, 8192, &len);

		if (!chunk)
			return NULL;

		if (!len) {
			if (!data->len)
				return NULL;

			*out_len = data->len;

			return data->data;
		}

		sp_buf_addn(data, chunk, len);

		if (complete_json(data->data, data->len)) {
			*out_len = data->len;

			return data->data;
		}
	}

	return NULL;
}

/**
 * @brief Creates the minimal resolver configuration for slirp's DNS proxy.
 *
 * @param directory  Private directory to write the files in.
 * @param files      Receives the paths; the CA bundle only when the host has one.
 * @return 0, or -1 with a pending error.
 * @exception OSError when a file cannot be written.
 */

static int network_files(const char *directory, struct sandbox_network_files *files)
{
	files->resolv_conf = sp_path_div(directory, "resolv.conf", NULL);
	files->nsswitch_conf = sp_path_div(directory, "nsswitch.conf", NULL);

	if (sp_fs_write_text(files->resolv_conf, "nameserver 10.0.2.3\n") < 0)
		return -1;

	if (sp_fs_write_text(files->nsswitch_conf, "hosts: files dns\n") < 0)
		return -1;

	files->ca_bundle = sp_fs_is_file("/etc/ssl/certs/ca-certificates.crt")
				   ? "/etc/ssl/certs/ca-certificates.crt" : NULL;

	return 0;
}

/**
 * @brief Everything a network run holds, for its cleanup to release.
 *
 * Descriptors are -1 when not open. The namespace descriptors pin the
 * namespaces handed to slirp4netns; the pidfd pins the process.
 */

struct slirp_run {
	struct sp_popen *bwrap_process;
	struct sp_popen *slirp_process;
	int sandbox_child_pidfd;
	int namespace_net_fd;
	int namespace_user_fd;
	int info_read, info_write, block_read, release_write;
	int ready_read, ready_write, exit_read, exit_write;
	bool command_released;
	const char *scope_unit;   /**< Scope this run created, or NULL. */
	const char *temporary;    /**< Private directory of the network files, or NULL. */
};

/**
 * @brief Reads one namespace kind through NS_GET_NSTYPE.
 *
 * @param fd  Namespace descriptor.
 * @return The CLONE_NEW* kind, or -1 with a pending error.
 * @exception OSError from ioctl(2).
 */

static int namespace_type(int fd)
{
	int kind = ioctl(fd, SANDBOX_NS_GET_NSTYPE, 0);

	if (kind < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return kind;
}

/**
 * @brief Checks the info JSON and pins the namespaces and the process it names.
 *
 * The network namespace is pinned first, before the pidfd and any other
 * work: bwrap moves its child into a nested user namespace right after
 * writing the info, so /proc/<pid>/ns/user is only right for a few
 * milliseconds. The netns inode is stable and checked against what bwrap
 * reported, and the owning user namespace is derived from the netns itself.
 *
 * @param run        The run; the descriptors are recorded in it.
 * @param info_data  The info JSON bytes.
 * @param len        Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception ValueError, UnicodeDecodeError, JSONDecodeError, OSError when
 *            the info is not usable.
 */

static int pin_namespaces(struct slirp_run *run, const char *info_data, size_t len)
{
	sp_val *info, *child_pid, *reported_netns;
	struct sp_stat st;
	int64_t pid;

	if (memchr(info_data, '\0', len) || !sp_utf8_valid(info_data, len))
		return SP_RAISE_INT(&UnicodeDecodeError,
				    "'utf-8' codec can't decode the namespace info");

	info = sp_json_loads(sp_strndup(info_data, len));

	if (!info && sp_err())
		return -1;

	if (!spv_is_dict(info))
		return SP_RAISE_INT(&ValueError, "namespace info is not an object");

	child_pid = spv_get(info, "child-pid");

	if (!spv_is_int(child_pid) || spv_as_int(child_pid, 0) <= 0)
		return SP_RAISE_INT(&ValueError, "namespace info child-pid is invalid");

	reported_netns = spv_get(info, "net-namespace");

	if (!spv_is_int(reported_netns) || spv_as_int(reported_netns, 0) <= 0)
		return SP_RAISE_INT(&ValueError, "namespace info net-namespace is invalid");

	pid = spv_as_int(child_pid, 0);
	run->namespace_net_fd = sp_fd_open(sp_fmt("/proc/%lld/ns/net", (long long)pid),
					   O_RDONLY | O_CLOEXEC, 0);

	if (run->namespace_net_fd < 0)
		return -1;

	if (sp_fd_stat(run->namespace_net_fd, &st) < 0)
		return -1;

	if ((int64_t)st.ino != spv_as_int(reported_netns, 0))
		return SP_RAISE_INT(&ValueError,
				    "pinned network namespace does not match namespace info");

	switch (namespace_type(run->namespace_net_fd)) {
	case -1:
		return -1;
	case SANDBOX_CLONE_NEWNET:
		break;
	default:
		return SP_RAISE_INT(&ValueError, "pinned namespace is not a network namespace");
	}

	run->namespace_user_fd = ioctl(run->namespace_net_fd, SANDBOX_NS_GET_USERNS, 0);

	if (run->namespace_user_fd < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	switch (namespace_type(run->namespace_user_fd)) {
	case -1:
		return -1;
	case SANDBOX_CLONE_NEWUSER:
		break;
	default:
		return SP_RAISE_INT(&ValueError, "owning namespace is not a user namespace");
	}

	if ((pid_t)pid != pid)
		return SP_RAISE_INT(&OverflowError, "signed integer is greater than maximum");

	run->sandbox_child_pidfd = sp_proc_pidfd_open((pid_t)pid);

	return run->sandbox_child_pidfd < 0 ? -1 : 0;
}

/**
 * @brief The body of a network run, inside its cleanup.
 *
 * @param self           The sandbox.
 * @param run            Resources of the run, released by the caller.
 * @param workspace      The workspace.
 * @param command_argv   Command to confine.
 * @param profile        Execution contract with network.
 * @param limits         Per-process limits, or NULL.
 * @param cgroup_limits  Process-tree contract.
 * @return The result; NULL with a pending error, which the caller reports.
 */

static struct tool_result *slirp_body(struct bubblewrap_sandbox *self, struct slirp_run *run,
				      const struct workspace *workspace,
				      const struct sp_strv *command_argv,
				      const struct execution_profile *profile,
				      const struct resource_limits *limits,
				      const struct cgroup_limits *cgroup_limits)
{
	struct bubblewrap_sandbox_build_argv_opts build = { 0 };
	struct sandbox_network_files files;
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed, *slirp_output;
	struct sp_strv *bwrap_argv, *scoped_argv, *scope_env;
	struct tool_result *invalid;
	int bwrap_fds[3], slirp_fds[4];
	char *info_data, *ready_data;
	size_t info_len, ready_len;
	double started;

	run->temporary = sp_fs_mkdtemp("spear-slirp-", NULL, NULL);

	if (!run->temporary)
		return NULL;

	if (network_files(run->temporary, &files) < 0)
		return NULL;

	if (sp_proc_pipe(&run->info_read, &run->info_write) < 0)
		return NULL;

	if (sp_proc_pipe(&run->block_read, &run->release_write) < 0)
		return NULL;

	build.network_files = &files;
	build.info_fd = spv_int(run->info_write);
	build.block_fd = spv_int(run->block_read);
	build.sync_fd = spv_int(run->release_write);
	build.resource_limits = limits;
	bwrap_argv = bubblewrap_sandbox_build_argv(self, workspace, command_argv, profile,
						   NETWORK_BACKEND_SLIRP4NETNS, &build);

	if (!bwrap_argv)
		return NULL;

	/*
	 * Only bwrap and its descendants enter the scope: slirp4netns stays
	 * outside, so a limit hit inside the sandbox never kills the helper.
	 */

	if (cgroup_limits_active(cgroup_limits)) {
		run->scope_unit = systemd_scope_runner_unit_name();
		scoped_argv = systemd_scope_runner_wrap(self->scope_runner, bwrap_argv,
							cgroup_limits, run->scope_unit);

		if (!scoped_argv)
			return NULL;

		scope_env = env_list(systemd_scope_runner_supervisor_env(self->scope_runner));
	} else {
		scoped_argv = bwrap_argv;
		scope_env = sp_strv_new();
	}

	started = wall_time();
	bwrap_fds[0] = run->info_write;
	bwrap_fds[1] = run->block_read;
	bwrap_fds[2] = run->release_write;
	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_PIPE;
	opts.env = scope_env;
	opts.pass_fds = bwrap_fds;
	opts.pass_fds_len = SP_ARRAY_LEN(bwrap_fds);
	run->bwrap_process = sp_popen_new(scoped_argv, &opts);

	if (!run->bwrap_process)
		return NULL;

	safe_close(run->info_write);
	run->info_write = -1;
	safe_close(run->block_read);
	run->block_read = -1;
	info_data = wait_json_fd(run->info_read, (double)self->network_ready_timeout_seconds,
				 &info_len);

	if (!info_data && sp_err())
		return NULL;

	if (!info_data || !info_len) {
		completed = sp_popen_communicate(run->bwrap_process, NULL, 0, 1);

		if (!completed)
			return NULL;

		if (completed->timed_out)
			return static_cast<struct tool_result*>(sp_proc_raise_timeout(completed));

		return result_with("failed", "network sandbox setup failed before slirp4netns",
				   decoded_head(completed->out, completed->out_len,
						self->max_output_chars),
				   decoded_head(completed->err, completed->err_len,
						self->max_output_chars),
				   spv_int(completed->returncode));
	}

	if (pin_namespaces(run, info_data, info_len) < 0) {
		if (!sp_err_is(&UnicodeDecodeError) && !sp_err_is(&JSONDecodeError) &&
		    !sp_err_is(&ValueError) && !sp_err_is(&OSError))
			return NULL;

		invalid = tool_result_new(
			"failed", sp_fmt("network sandbox returned invalid namespace info: %s",
					 sp_err_msg()));

		sp_err_clear();

		return invalid;
	}

	if (sp_proc_pipe(&run->ready_read, &run->ready_write) < 0)
		return NULL;

	if (sp_proc_pipe(&run->exit_read, &run->exit_write) < 0)
		return NULL;

	memset(&opts, 0, sizeof(opts));
	slirp_fds[0] = run->ready_write;
	slirp_fds[1] = run->exit_read;
	slirp_fds[2] = run->namespace_net_fd;
	slirp_fds[3] = run->namespace_user_fd;
	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_PIPE;
	opts.text = true;
	opts.env = sp_strv_new();
	opts.pass_fds = slirp_fds;
	opts.pass_fds_len = SP_ARRAY_LEN(slirp_fds);
	run->slirp_process = sp_popen_new(
		sp_strv_of(self->slirp_binary,
			   "--configure",
			   "--disable-host-loopback",
			   "--netns-type=path",
			   sp_fmt("--userns-path=/proc/self/fd/%d", run->namespace_user_fd),
			   "--ready-fd", sp_fmt("%d", run->ready_write),
			   "--exit-fd", sp_fmt("%d", run->exit_read),
			   sp_fmt("/proc/self/fd/%d", run->namespace_net_fd),
			   "tap0",
			   NULL),
		&opts);

	if (!run->slirp_process)
		return NULL;

	safe_close(run->ready_write);
	run->ready_write = -1;
	safe_close(run->exit_read);
	run->exit_read = -1;
	ready_data = wait_fd(run->ready_read, (double)self->network_ready_timeout_seconds,
			     &ready_len);

	if (!ready_data && sp_err())
		return NULL;

	if (!ready_data || !ready_len) {
		slirp_output = stop_process(run->slirp_process, true);

		return result_with("failed", "slirp4netns failed to become ready",
				   head(slirp_output ? slirp_output->out : "",
					self->max_output_chars),
				   head(slirp_output ? slirp_output->err : "",
					self->max_output_chars),
				   NULL);
	}

	/* slirp has entered the namespaces: the handles must not outlive the attachment. */

	safe_close(run->namespace_net_fd);
	run->namespace_net_fd = -1;
	safe_close(run->namespace_user_fd);
	run->namespace_user_fd = -1;

	/*
	 * The only release primitive: bwrap keeps its own sync-fd writer, so
	 * closing our copy cannot manufacture an EOF release on the block fd.
	 */

	if (sp_proc_fd_write(run->release_write, "x", 1) < 0)
		return NULL;

	run->command_released = true;
	safe_close(run->release_write);
	run->release_write = -1;
	completed = sp_popen_communicate(run->bwrap_process, NULL, 0,
					 (double)self->timeout_seconds);

	if (!completed)
		return NULL;

	if (completed->timed_out) {
		/*
		 * systemd owns the scope and reaches the whole tree; the pidfd
		 * sequence of the cleanup still authenticates the namespace
		 * child. Both are bounded.
		 */

		if (run->scope_unit)
			systemd_scope_runner_terminate(self->scope_runner, run->scope_unit);

		stop_process(run->bwrap_process, false);

		return tool_result_new("timeout", sp_fmt("bubblewrap sandbox timed out after %llds",
							 (long long)self->timeout_seconds));
	}

	return result_from_completed(self, completed, cgroup_limits, started);
}

/**
 * @brief Coordinates bwrap's private netns with slirp's ready and exit protocol.
 *
 * Whatever happens, the cleanup stops the namespace child through its pidfd,
 * the scope, bwrap and slirp, and closes every descriptor. When the command
 * was never released and the child cannot be proven dead, the network
 * backend is disabled for the rest of the session.
 *
 * @param self           The sandbox.
 * @param workspace      The workspace.
 * @param command_argv   Command to confine.
 * @param profile        Execution contract with network.
 * @param limits         Per-process limits, or NULL.
 * @param cgroup_limits  Process-tree contract; NULL for none.
 * @return The result; NULL with a pending error only for an interruption.
 * @exception KeyboardInterrupt when Ctrl-C arrives during a wait.
 */

static struct tool_result *run_with_slirp(struct bubblewrap_sandbox *self,
					  const struct workspace *workspace,
					  const struct sp_strv *command_argv,
					  const struct execution_profile *profile,
					  const struct resource_limits *limits,
					  const struct cgroup_limits *cgroup_limits)
{
	struct slirp_run run = {
		.sandbox_child_pidfd = -1, .namespace_net_fd = -1, .namespace_user_fd = -1,
		.info_read = -1, .info_write = -1, .block_read = -1, .release_write = -1,
		.ready_read = -1, .ready_write = -1, .exit_read = -1, .exit_write = -1,
	};
	struct sp_err_state *pending = NULL;
	struct tool_result *result;
	bool verified = false;

	if (!cgroup_limits)
		cgroup_limits = cgroup_limits_new(NULL, NULL, NULL, NULL);

	result = slirp_body(self, &run, workspace, command_argv, profile, limits, cgroup_limits);

	if (run.temporary)
		sp_fs_rmtree(run.temporary, true);

	if (!result) {
		if (sp_err_is(&Exception)) {
			result = tool_result_new(
				"failed", sp_fmt("network sandbox setup failed: %s", sp_err_msg()));
			sp_err_clear();
		} else {
			pending = sp_err_fetch();
		}
	}

	if (!run.command_released && run.sandbox_child_pidfd >= 0) {
		/*
		 * A pid-reuse-safe stop first, then bwrap's supervisor, then the
		 * child is observed. --sync-fd keeps the pipe writer anchored in
		 * bwrap, so closing ours below cannot release the command.
		 */

		stop_namespace_child(run.sandbox_child_pidfd);

		if (run.scope_unit)
			systemd_scope_runner_terminate(self->scope_runner, run.scope_unit);

		stop_process(run.bwrap_process, false);
		stop_process(run.slirp_process, true);
		verified = wait_pidfd_exit(run.sandbox_child_pidfd,
					   (double)self->network_ready_timeout_seconds);

		if (!verified)
			self->network_containment_failed = true;
	} else {
		stop_namespace_child(run.sandbox_child_pidfd);
		stop_process(run.bwrap_process, false);
		stop_process(run.slirp_process, true);
	}

	safe_close(run.sandbox_child_pidfd);
	safe_close(run.namespace_net_fd);
	safe_close(run.namespace_user_fd);
	safe_close(run.info_read);
	safe_close(run.info_write);
	safe_close(run.block_read);
	safe_close(run.release_write);
	safe_close(run.ready_read);
	safe_close(run.ready_write);
	safe_close(run.exit_read);

	/* Closing the exit fd asks slirp to terminate before forced cleanup. */

	safe_close(run.exit_write);

	if (!run.command_released && run.sandbox_child_pidfd >= 0 && !verified)
		return tool_result_new("failed", "network sandbox cleanup could not verify "
						 "child termination");

	if (pending) {
		sp_err_restore(pending);

		return NULL;
	}

	return result;
}

/**
 * @brief Runs a real, minimal sandbox rather than probing Bubblewrap's version.
 *
 * The command checks the working directory, its writability, HOME and
 * TMPDIR. The availability becomes available or refused accordingly.
 *
 * @param self       The sandbox; its availability is updated.
 * @param workspace  Workspace the preflight command runs in.
 * @return An "ok" or "failed" result carrying the command's output; NULL
 *         with a pending error on failure.
 * @exception OSError as bubblewrap_sandbox_run().
 */

struct tool_result *bubblewrap_sandbox_preflight(struct bubblewrap_sandbox *self,
						 const struct workspace *workspace)
{
	struct tool_result *unavailable = binary_status(self);
	struct tool_result *result;
	const char *mount;
	char *check;

	if (unavailable)
		return unavailable;

	/* The mount is wherever mount_root() puts it, usually the tree's own path. */

	mount = bubblewrap_sandbox_mount_root(self, workspace, NULL);

	if (!mount)
		return NULL;

	check = sp_fmt("test \"$PWD\" = %s && test -w %s && test \"$HOME\" = %s "
		       "&& test \"$TMPDIR\" = %s",
		       sp_shlex_quote(mount), sp_shlex_quote(mount),
		       sp_shlex_quote(self->spec->home), sp_shlex_quote(self->spec->tmpdir));
	result = bubblewrap_sandbox_run(self, workspace, sp_strv_of("/bin/sh", "-lc", check, NULL),
					NULL, NETWORK_BACKEND_CLOSED, NULL);

	if (!result)
		return NULL;

	if (tool_result_ok(result)) {
		self->availability = SANDBOX_AVAILABILITY_AVAILABLE;

		return result_with("ok", "bubblewrap sandbox preflight completed", result->stdout,
				   result->stderr, NULL);
	}

	self->availability = SANDBOX_AVAILABILITY_REFUSED;

	return result_with("failed", "bubblewrap sandbox refused by kernel or runtime",
			   result->stdout, result->stderr, result->exit_code);
}

/**
 * @brief Exercises the complete pidfd and slirp path before a network use.
 *
 * @param self       The sandbox.
 * @param workspace  Workspace the probe command runs in.
 * @return An "ok" result, or the status of the failed run with its summary
 *         prefixed; NULL with a pending error on failure.
 */

struct tool_result *bubblewrap_sandbox_preflight_network(struct bubblewrap_sandbox *self,
							 const struct workspace *workspace)
{
	struct execution_profile *profile;
	struct tool_result *result;

	profile = execution_profile_from_capabilities(
		sp_set_of(tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_NETWORK), NULL),
		NULL, NULL);

	if (!profile)
		return NULL;

	result = bubblewrap_sandbox_run(self, workspace, sp_strv_of("/bin/true", NULL), profile,
					NETWORK_BACKEND_SLIRP4NETNS, NULL);

	if (!result)
		return NULL;

	if (tool_result_ok(result))
		return tool_result_new("ok", "slirp4netns network sandbox preflight completed");

	return result_with(result->status,
			   sp_fmt("slirp4netns network sandbox preflight failed: %s",
				  result->summary),
			   result->stdout, result->stderr, result->exit_code);
}
