/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The Bubblewrap sandbox that runs authorized commands.
 *
 * BubblewrapSandbox confines an already-authorized argv: its mounts,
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

static ToolResult *result_with(const char *status, const char *summary, const char *out,
				       const char *err, sp_val *exit_code)
{
	ToolResult *result = ToolResult::create(status, summary);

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

BubblewrapSandbox *BubblewrapSandbox::create(const struct bubblewrap_sandbox_opts *opts)
{
	BubblewrapSandbox *self = SP_NEW(BubblewrapSandbox);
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
	self->spec = opts->spec ? opts->spec : SandboxSpec::create();
	self->scope_runner = opts->scope_runner ? opts->scope_runner
						: SystemdScopeRunner::create(NULL);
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

static int validate_profile(const ExecutionProfile *profile, enum network_backend backend)
{
	static const enum tool_primitives_capability unimplemented[] = {
		TOOL_PRIMITIVES_CAPABILITY_GPU,
		TOOL_PRIMITIVES_CAPABILITY_SSH,
		TOOL_PRIMITIVES_CAPABILITY_CONTAINER_RUNTIME,
		TOOL_PRIMITIVES_CAPABILITY_SECRETS,
		TOOL_PRIMITIVES_CAPABILITY_BROWSER,
	};
	Strv *unsupported = Strv::create();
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

		if (Set::has(profile->capabilities, value))
			unsupported->push(value);
	}

	if (unsupported->len) {
		unsupported->sort();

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
 * @param workspace  Workspace the preflight command runs in.
 * @return An "ok" result when the sandbox is usable, a "failed" one when it
 *         is not; NULL with a pending error on failure of the preflight run.
 * @exception OSError as BubblewrapSandbox::run().
 */

ToolResult *BubblewrapSandbox::ensure_available(const Workspace *workspace)
{
	ToolResult *result;

	if (this->availability == SANDBOX_AVAILABILITY_AVAILABLE)
		return ToolResult::create("ok", "bubblewrap sandbox available");

	if (this->availability == SANDBOX_AVAILABILITY_ABSENT ||
	    this->availability == SANDBOX_AVAILABILITY_INEXECUTABLE ||
	    this->availability == SANDBOX_AVAILABILITY_REFUSED)
		return ToolResult::create("failed", "bubblewrap sandbox unavailable");

	result = this->preflight(workspace);

	if (!result)
		return NULL;

	if (result->ok())
		this->availability = SANDBOX_AVAILABILITY_AVAILABLE;
	else if (this->availability == SANDBOX_AVAILABILITY_UNKNOWN)
		this->availability = SANDBOX_AVAILABILITY_REFUSED;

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

static Strv *tmpdir_argv(BubblewrapSandbox *self)
{
	const char *scratch = session_scratch_directory(true);

	/* Degrade, never fail. */

	if (!scratch)
		return Strv::of("--tmpfs", self->spec->tmpdir, NULL);

	self->session_tmpdir = scratch;

	return Strv::of("--bind", self->session_tmpdir, self->spec->tmpdir, NULL);
}

/**
 * @brief The host directory bound at /tmp, once the first command made it.
 *
 * @return The directory; NULL (no error pending) before the first argv, or
 *         when the session has no scratch and a tmpfs is used instead.
 */

const char *BubblewrapSandbox::get_session_tmpdir() const
{
	return this->session_tmpdir;
}

/**
 * @brief Tells whether a profile grants no workspace access at all.
 *
 * @param profile  Execution contract; NULL for the legacy read/write bind.
 * @return true when the profile neither reads nor writes the workspace.
 */

static bool no_workspace_access(const ExecutionProfile *profile)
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
 * @param workspace  The workspace.
 * @param profile    Execution contract; NULL for the legacy read/write bind.
 * @return The mount path.
 */

const char *BubblewrapSandbox::mount_root(const Workspace *workspace,
					  const ExecutionProfile *profile) const
{
	/* An empty directory: nothing to name. */

	if (no_workspace_access(profile))
		return this->spec->workspace_mount;

	return Workspace::effective_mount_root(workspace->root, this->spec);
}

static Strv *protection_argv(const Workspace *workspace,
				       const ExecutionProfile *profile,
				       const Map *mounts);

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

static Strv *workspace_mount_argv(const BubblewrapSandbox *self,
					    const Workspace *workspace,
					    const ExecutionProfile *profile)
{
	const char *flag, *root_mount;
	Strv *argv;
	Map *mounts;
	char *root;
	size_t i;

	/* No read access at all: an empty directory, and no secondary tree either. */

	if (no_workspace_access(profile))
		return Strv::of("--dir", self->spec->workspace_mount, NULL);

	flag = (!profile || profile->workspace_write) ? "--bind" : "--ro-bind";
	root_mount = self->mount_root(workspace, profile);

	if (!root_mount)
		return NULL;

	mounts = workspace->mount_map(root_mount,
				     !sp_streq(root_mount, self->spec->workspace_mount));

	if (!mounts)
		return NULL;

	root = sp_path_resolve(workspace->root, true);

	if (!root)
		return NULL;

	/* Primary first, so the argv of a single-root workspace is unchanged. */

	argv = Strv::of(flag, root, root_mount, NULL);

	for (i = 0; i < workspace->extra_roots->len; i++) {
		const char *extra = workspace->extra_roots->items[i];

		argv->push(flag);
		argv->push(extra);
		argv->push(static_cast<const char*>(mounts->get(extra)));
	}

	if (profile && profile->workspace_write)
		argv->extend(protection_argv(workspace, profile, mounts));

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

static Vec *protected_paths(const Workspace *workspace,
				      const ExecutionProfile *profile)
{
	Strv *roots = workspace->roots();
	Strv *git_unlocked = Strv::create();
	Set *unlocked = Set::create();
	Map *found = Map::create();
	Vec *kept = Vec::create();
	Strv *paths, *unlocked_paths;
	static int ro, rw;
	size_t i, j;

	for (i = 0; i < profile->git_dirs->len; i++) {
		char *path = real(profile->git_dirs->items[i]);

		if (!git_unlocked->contains(path))
			git_unlocked->push(path);

		Set::add(unlocked, path);
	}

	/*
	 * A cleanup removes what the session created; the directory it sits
	 * in may lie in a tree bound read-only, and removing needs it writable.
	 */

	for (i = 0; i < profile->cleanup_paths->len; i++) {
		const char *path = sp_rstrip_chars(profile->cleanup_paths->items[i], "/");

		Set::add(unlocked, sp_path_dirname(path));
	}

	for (i = 0; i < roots->len; i++) {
		ProtectedTrees *trees = write_protection_trees(roots->items[i]);

		for (j = 0; j < trees->git->len; j++) {
			if (!Set::has(unlocked, real(trees->git->items[j])))
				found->set(trees->git->items[j], &ro);
		}

		if (profile->guard_outputs) {
			for (j = 0; j < trees->outputs->len; j++)
				found->set(trees->outputs->items[j], &ro);

			for (j = 0; j < trees->control->len; j++)
				found->set(trees->control->items[j], &ro);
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
			found->set(path, &ro);
	}

	unlocked_paths = Set::items(unlocked);

	for (i = 0; i < unlocked_paths->len; i++)
		found->set(unlocked_paths->items[i], &rw);

	paths = Map::keys(found);
	paths->sort();

	for (i = 0; i < paths->len; i++) {
		const char *path = paths->items[i];
		bool writable = found->get(path) == &rw;
		bool around = true;
		struct protected_bind *bind;

		if (sp_empty(write_protection_within(path, roots)) || roots->contains(path))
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
		kept->push(bind);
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

static Strv *protection_argv(const Workspace *workspace,
				       const ExecutionProfile *profile,
				       const Map *mounts)
{
	Strv *argv = Strv::create();
	Strv *roots = workspace->roots();
	Vec *binds = protected_paths(workspace, profile);
	size_t i;

	for (i = 0; i < binds->len; i++) {
		struct protected_bind *bind = SP_VEC_AT(struct protected_bind, binds, i);
		const char *root = write_protection_within(bind->path, roots);
		char *inside = sp_cat(static_cast<const char*>(mounts->get(root)), bind->path + strlen(root), NULL);

		argv->push(bind->writable ? "--bind-try" : "--ro-bind-try");
		argv->push(bind->path);
		argv->push(inside);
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

static Strv *toolchain_dirs(const BubblewrapSandbox *self)
{
	Strv *candidates = self->spec->toolchain_dirs->copy();
	Strv *found = Strv::create();
	size_t i;

	candidates->extend(sp_split(sp_env_get("SPEAR_TOOLCHAINS", ""), ":"));

	for (i = 0; i < candidates->len; i++) {
		const char *extra = candidates->items[i];

		if (*extra && !found->contains(extra) && sp_fs_is_dir(extra))
			found->push(extra);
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

static char *command_path(const BubblewrapSandbox *self)
{
	Strv *dirs = toolchain_dirs(self);
	Strv *entries = sp_split(sp_env_get("PATH", ""), ":");
	Strv *kept = Strv::create();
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

		if (*entry && !kept->contains(entry) && under)
			kept->push(entry);
	}

	kept->push(self->spec->path);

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

static Strv *host_read_argv(const ExecutionProfile *profile)
{
	Strv *argv = Strv::create();
	Strv *secrets;
	size_t i, j;

	if (!profile || !profile->host_read_paths->len)
		return argv;

	for (i = 0; i < profile->host_read_paths->len; i++) {
		const char *path = profile->host_read_paths->items[i];

		argv->push("--ro-bind-try");
		argv->push(path);
		argv->push(path);
	}

	secrets = CommandPolicy::credential_paths();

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
			argv->push("--tmpfs");
			argv->push(secret);
		} else {
			argv->push("--ro-bind");
			argv->push("/dev/null");
			argv->push(secret);
		}
	}

	return argv;
}

/**
 * @brief Lets the validated push, a general remote write and the one
 *        verification fetch use the launcher's ssh agent, and nothing else.
 *
 * They get the agent socket and its known_hosts, never a key. Host keys are
 * checked strictly against that file, and the repository's own hooks and ssh
 * command are overridden, since both could otherwise run with the agent. A
 * chained command never gets the agent: a complex shell can run anything.
 *
 * @param profile  Execution contract, or NULL.
 * @return The bwrap options; empty when the command is complex, no grant is
 *         held, or the agent socket and known_hosts are not usable.
 */

static Strv *git_publish_argv(const ExecutionProfile *profile)
{
	const char *publish, *fetch, *write, *agent;
	char *known_hosts, *ssh;
	struct sp_stat st;

	if (!profile || profile->shell_complex)
		return Strv::create();

	publish = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH);
	fetch = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY);
	write = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE);

	if (!Set::has(profile->capabilities, publish) &&
	    !Set::has(profile->capabilities, fetch) &&
	    !Set::has(profile->capabilities, write))
		return Strv::create();

	agent = sp_env_get("SSH_AUTH_SOCK", "");
	known_hosts = sp_path_expanduser(sp_env_get("SPEAR_GIT_KNOWN_HOSTS", "~/.ssh/known_hosts"));

	if (!*agent)
		return Strv::create();

	if (sp_fs_stat(agent, &st) < 0) {
		sp_err_clear();

		return Strv::create();
	}

	if (!S_ISSOCK(st.mode))
		return Strv::create();

	if (!sp_fs_is_file(known_hosts))
		return Strv::create();

	ssh = sp_fmt("ssh -F /dev/null -o BatchMode=yes -o StrictHostKeyChecking=yes "
		     "-o UserKnownHostsFile=/dev/null -o GlobalKnownHostsFile=%s",
		     BUBBLEWRAP_SANDBOX_GIT_KNOWN_HOSTS);

	return Strv::of("--bind", agent, BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET,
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

static void push_fd(Strv *argv, const char *flag, const sp_val *fd)
{
	if (!fd)
		return;

	argv->push(flag);
	argv->push(sp_fmt("%lld", (long long)spv_as_int(fd, 0)));
}

/**
 * @brief Tells whether some bind of the argv reaches a host path.
 *
 * @param argv  Argv built so far.
 * @param path  Path that a bind destination may contain.
 * @return true when a bind's destination is the path or one of its parents.
 */

static bool bind_reaches(const Strv *argv, const char *path)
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

Strv *BubblewrapSandbox::build_argv(const Workspace *workspace, const Strv *command_argv,
				    const ExecutionProfile *profile, enum network_backend backend,
				    const struct bubblewrap_sandbox_build_argv_opts *opts)
{
	static const struct bubblewrap_sandbox_build_argv_opts defaults = {};
	Strv *argv, *mounts;
	const char *scratch_parent, *chdir_to;
	size_t i;

	if (!opts)
		opts = &defaults;

	if (!command_argv || !command_argv->len)
		return static_cast<Strv*>(sp_raise(&ValueError, "sandbox command argv is empty"));

	if (validate_profile(profile, backend) < 0)
		return NULL;

	argv = Strv::of(this->binary,
			  "--die-with-parent",
			  "--new-session",
			  "--unshare-user",
			  "--unshare-pid",
			  "--unshare-ipc",
			  "--unshare-uts",
			  "--unshare-net",
			  "--clearenv",
			  "--setenv", "PATH", command_path(this),
			  "--setenv", "HOME", this->spec->home,
			  "--setenv", "TMPDIR", this->spec->tmpdir,
			  "--setenv", "LANG", this->spec->locale,
			  "--setenv", "LC_ALL", this->spec->locale,
			  "--ro-bind", "/usr", "/usr",
			  "--symlink", "usr/bin", "/bin",
			  "--symlink", "usr/lib", "/lib",
			  "--symlink", "usr/lib64", "/lib64",
			  "--proc", "/proc",
			  "--dev", "/dev",
			  NULL);
	argv->extend(tmpdir_argv(this));
	argv->push("--dir");
	argv->push("/home");
	argv->push("--dir");
	argv->push(this->spec->home);

	/*
	 * A tmpfs rather than a plain --dir: a real mount point, so that it
	 * can be remounted read-only once everything is in place. A writable
	 * /etc would weaken "nothing outside the workspace is writable".
	 */

	argv->push("--tmpfs");
	argv->push("/etc");

	/*
	 * cc, awk, editor and friends are symlinks into /etc/alternatives;
	 * without it a plain make fails with "cc: No such file or directory".
	 * Every entry is a link into /usr, already visible read-only.
	 */

	if (sp_fs_is_dir(this->spec->alternatives)) {
		argv->push("--ro-bind");
		argv->push(this->spec->alternatives);
		argv->push("/etc/alternatives");
	}

	/*
	 * Identity files, read-only: build tools resolve uids through them.
	 * They carry no secret; shadow and gshadow stay out.
	 */

	for (i = 0; i < this->spec->identity_files->len; i++) {
		const char *identity = this->spec->identity_files->items[i];

		if (sp_fs_is_file(identity)) {
			argv->push("--ro-bind");
			argv->push(identity);
			argv->push(identity);
		}
	}

	/*
	 * The cross-toolchains the /usr/local/bin links point into, read-only:
	 * a toolchain is something the build reads, never writes.
	 */

	mounts = toolchain_dirs(this);

	for (i = 0; i < mounts->len; i++) {
		argv->push("--ro-bind");
		argv->push(mounts->items[i]);
		argv->push(mounts->items[i]);
	}

	argv->extend(host_read_argv(profile));

	/*
	 * After the outside reads on purpose: a declared tree nested under one
	 * of them keeps the access the workspace grants it, the later bind
	 * being the one in force.
	 */

	mounts = workspace_mount_argv(this, workspace, profile);

	if (!mounts)
		return NULL;

	argv->extend(mounts);

	/*
	 * A bind that reaches the sessions' scratch gets an empty tmpfs laid
	 * over it, so no session's /tmp shows through.
	 */

	scratch_parent = session_scratch_parent();

	if (this->session_tmpdir && scratch_parent && bind_reaches(argv, scratch_parent)) {
		argv->push("--tmpfs");
		argv->push(scratch_parent);
	}

	chdir_to = this->mount_root(workspace, profile);

	if (!chdir_to)
		return NULL;

	argv->push("--chdir");
	argv->push(chdir_to);

	if (opts->network_files) {
		const struct sandbox_network_files *files = opts->network_files;

		/* /etc itself is already created above. */

		argv->extend(Strv::of("--ro-bind", files->resolv_conf, "/etc/resolv.conf",
						"--ro-bind", files->nsswitch_conf,
						"/etc/nsswitch.conf", NULL));

		if (files->ca_bundle)
			argv->extend(Strv::of("--dir", "/etc/ssl",
							"--dir", "/etc/ssl/certs",
							"--ro-bind", files->ca_bundle,
							"/etc/ssl/certs/ca-certificates.crt",
							NULL));
	}

	argv->extend(git_publish_argv(profile));

	/*
	 * The browser socket is a controller capability, not a filesystem
	 * read. Refuse any bind of it or its enclosing tree, even under an
	 * alias and even read-only. Check after all mount sources are known.
	 */
	for (i = 0; i + 2 < argv->len; i++) {
		const char *flag = argv->items[i];
		if (sp_streq(flag, "--bind") || sp_streq(flag, "--ro-bind") ||
		    sp_streq(flag, "--bind-try") || sp_streq(flag, "--ro-bind-try")) {
			const char *source = real(argv->items[i + 1]);
			const char *private_dir = "/run/spear-browser";
			if (sp_streq(source, private_dir) ||
			    sp_path_is_relative_to(source, private_dir) ||
			    sp_path_is_relative_to(private_dir, source))
				return static_cast<Strv*>(sp_raise(&ValueError,
					"browser controller directory may not be bound into a terminal sandbox"));
			i += 2;
		}
	}

	/* Everything under /etc is placed, network files included: seal it. */

	argv->push("--remount-ro");
	argv->push("/etc");
	push_fd(argv, "--info-fd", opts->info_fd);
	push_fd(argv, "--block-fd", opts->block_fd);
	push_fd(argv, "--sync-fd", opts->sync_fd);

	if (opts->resource_limits && opts->resource_limits->active()) {
		argv->push(this->prlimit_binary);
		argv->extend(opts->resource_limits->prlimit_options());
		argv->push("--");
	}

	argv->extend(command_argv);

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

static ToolResult *binary_status(BubblewrapSandbox *self)
{
	bool absent;

	if (runnable(self->binary, self->spec->path, &absent))
		return NULL;

	if (absent) {
		self->availability = SANDBOX_AVAILABILITY_ABSENT;

		return ToolResult::create("failed", "bubblewrap sandbox unavailable: bwrap is absent");
	}

	self->availability = SANDBOX_AVAILABILITY_INEXECUTABLE;

	return ToolResult::create("failed", "bubblewrap sandbox unavailable: bwrap is not executable");
}

/**
 * @brief A terminal result when slirp4netns cannot be run, or NULL.
 *
 * @param self  The sandbox.
 * @return The failed result, or NULL.
 */

static ToolResult *slirp_status(const BubblewrapSandbox *self)
{
	bool absent;

	if (runnable(self->slirp_binary, self->spec->path, &absent))
		return NULL;

	if (absent)
		return ToolResult::create("failed",
				       "slirp4netns network backend unavailable: helper is absent");

	return ToolResult::create("failed",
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

static ToolResult *slirp_pinned_namespace_status(BubblewrapSandbox *self)
{
	ToolResult *unsupported = ToolResult::create(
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
	opts.env = Strv::create();
	completed = sp_proc_run(Strv::of(self->slirp_binary, "--help", NULL), &opts);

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

static ToolResult *prlimit_status(const BubblewrapSandbox *self,
					  const ResourceLimits *resource_limits)
{
	bool absent;

	if (!resource_limits || !resource_limits->active())
		return NULL;

	if (runnable(self->prlimit_binary, self->spec->path, &absent))
		return NULL;

	if (absent)
		return ToolResult::create("failed", "resource limits unavailable: prlimit is absent");

	return ToolResult::create("failed", "resource limits unavailable: prlimit is not executable");
}

/**
 * @brief Fails when the system interface for process descriptors is missing.
 *
 * @return The failed result, or NULL when pidfd_open and pidfd_send_signal
 *         are both available.
 */

static ToolResult *pidfd_status(void)
{
#ifndef SYS_pidfd_open
	return ToolResult::create("failed",
			       "slirp4netns network backend unavailable: pidfd_open is required");
#endif
#ifndef SYS_pidfd_send_signal
	return ToolResult::create("failed",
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

static char *output_left_since(const BubblewrapSandbox *self, double started)
{
	Strv *paths;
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

static ToolResult *result_from_completed(const BubblewrapSandbox *self,
						 const struct sp_proc_result *completed,
						 const CgroupLimits *cgroup_limits,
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
	    cgroup_limits && cgroup_limits->active()) {
		left = const_cast<char*>(started >= 0 ? output_left_since(self, started) : "");

		if (!left)
			return NULL;

		return result_with(
			"failed",
			sp_fmt("bubblewrap sandbox command killed: it most likely exceeded the "
			       "sandbox's resource limits (%s); %sRun less in parallel or a "
			       "smaller step.",
			       sp_join(", ", cgroup_limits->systemd_properties()),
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

static Strv *env_list(const Map *env)
{
	Strv *out = Strv::create();
	const char *key;
	void *value;

	SP_MAP_FOREACH(env, key, value)
		out->push(sp_fmt("%s=%s", key, (const char *)value));

	return out;
}

static struct sp_proc_result *stop_process(Popen *process, bool reap_output);
static ToolResult *run_with_slirp(BubblewrapSandbox *self,
					  const Workspace *workspace,
					  const Strv *command_argv,
					  const ExecutionProfile *profile,
					  const ResourceLimits *limits,
					  const CgroupLimits *cgroup_limits);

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

static struct sp_proc_result *wait_closed(const BubblewrapSandbox *self,
					  Popen *process,
					  const CancellationToken *cancellation,
					  bool *cancelled)
{
	struct sp_proc_result *completed;
	double deadline, remaining;

	*cancelled = false;

	if (!cancellation)
		return Popen::communicate(process, NULL, 0, (double)self->timeout_seconds);

	deadline = monotonic_time() + (double)self->timeout_seconds;

	for (;;) {
		if (CancellationToken::is_cancelled(cancellation)) {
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

		completed = Popen::communicate(process, NULL, 0, remaining);

		if (!completed || !completed->timed_out)
			return completed;
	}
}

/**
 * @brief Executes an argv in Bubblewrap and contains ordinary execution errors.
 *
 * The cgroup limits default to no contract: the sandbox is a mechanism, and
 * the production contract belongs to ToolRuntimeCommandRunner. An
 * active contract that cannot be honoured fails before anything is spawned.
 * On timeout or cancellation the scope, then the process, are stopped with
 * bounded waits only.
 *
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

ToolResult *BubblewrapSandbox::run(const Workspace *workspace,
					   const Strv *command_argv,
					   const ExecutionProfile *profile,
					   enum network_backend backend,
					   const struct bubblewrap_sandbox_run_opts *opts)
{
	static const struct bubblewrap_sandbox_run_opts defaults = {};
	struct bubblewrap_sandbox_build_argv_opts build = { 0 };
	const CgroupLimits *cgroup_limits;
	ToolResult *unavailable, *failed;
	struct sp_proc_opts spawn = { 0 };
	struct sp_proc_result *completed;
	Strv *bwrap_argv, *argv;
	Popen *process;
	const char *unit = NULL;
	bool cancelled;
	double started;

	if (!opts)
		opts = &defaults;

	cgroup_limits = opts->cgroup_limits ? opts->cgroup_limits
					    : CgroupLimits::create(NULL, NULL, NULL, NULL);
	unavailable = binary_status(this);

	if (unavailable)
		return unavailable;

	unavailable = prlimit_status(this, opts->resource_limits);

	if (unavailable)
		return unavailable;

	/*
	 * Fail closed before anything is spawned: an active contract that
	 * cannot be honoured never degrades to unlimited execution.
	 */

	unavailable = this->scope_runner->availability_for(cgroup_limits);

	if (unavailable)
		return unavailable;

	if (backend == NETWORK_BACKEND_SLIRP4NETNS) {
		if (this->network_containment_failed)
			return ToolResult::create("failed", "slirp4netns network backend unavailable: "
							 "containment failure");

		unavailable = slirp_status(this);

		if (unavailable)
			return unavailable;

		unavailable = slirp_pinned_namespace_status(this);

		if (unavailable || sp_err())
			return unavailable;

		unavailable = pidfd_status();

		if (unavailable)
			return unavailable;

		if (validate_profile(profile, backend) < 0) {
			failed = ToolResult::create("failed", sp_err_msg());
			sp_err_clear();

			return failed;
		}

		return run_with_slirp(this, workspace, command_argv, profile, opts->resource_limits,
				      cgroup_limits);
	}

	build.resource_limits = opts->resource_limits;
	bwrap_argv = this->build_argv(workspace, command_argv, profile, backend, &build);

	if (!bwrap_argv) {
		if (!sp_err_is(&ValueError))
			return NULL;

		failed = ToolResult::create("failed",
					 sp_fmt("could not build bubblewrap sandbox command: %s",
						sp_err_msg()));
		sp_err_clear();

		return failed;
	}

	/*
	 * The unit name is made before the spawn and kept for the whole run:
	 * cleanup never has to discover or guess a scope.
	 */

	if (cgroup_limits->active())
		unit = SystemdScopeRunner::unit_name();

	if (unit) {
		argv = this->scope_runner->wrap(bwrap_argv, cgroup_limits,
						 unit);

		if (!argv)
			return NULL;

		spawn.env = env_list(this->scope_runner->supervisor_env());
	} else {
		argv = bwrap_argv;
		spawn.env = Strv::create();
	}

	spawn.stdout_mode = SP_PROC_PIPE;
	spawn.stderr_mode = SP_PROC_PIPE;
	started = wall_time();
	process = Popen::create(argv, &spawn);

	if (!process)
		goto os_error;

	completed = wait_closed(this, process, opts->cancellation, &cancelled);

	if (cancelled) {
		if (unit)
			this->scope_runner->terminate(unit);

		stop_process(process, false);

		return ToolResult::create("cancelled", "bubblewrap sandbox command cancelled");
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
			this->scope_runner->terminate(unit);

		stop_process(process, false);

		return ToolResult::create("timeout", sp_fmt("bubblewrap sandbox timed out after %llds",
							 (long long)this->timeout_seconds));
	}

	return result_from_completed(this, completed, cgroup_limits, started);

os_error:
	if (!sp_err_is(&OSError))
		return NULL;

	this->availability = SANDBOX_AVAILABILITY_INEXECUTABLE;
	failed = ToolResult::create("failed", sp_fmt("bubblewrap sandbox unavailable: %s",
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

static struct sp_proc_result *stop_process(Popen *process, bool reap_output)
{
	struct sp_proc_result *result;

	if (!process)
		return NULL;

	if (!Popen::poll(process)) {
		process->terminate();
		sp_err_clear();

		if (!process->wait(1)) {
			sp_err_clear();
			process->kill();
			sp_err_clear();
			process->wait(1);
			sp_err_clear();
		}
	}

	if (!reap_output) {
		Popen::stdout_close(process);
		Popen::stderr_close(process);

		return NULL;
	}

	result = Popen::communicate(process, NULL, 0, 1);

	if (result && result->timed_out) {
		process->kill();
		sp_err_clear();
		result = Popen::communicate(process, NULL, 0, SP_NO_TIMEOUT);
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
	Buf *data = Buf::create();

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

		data->addn(chunk, len);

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
	Popen *bwrap_process;
	Popen *slirp_process;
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

static ToolResult *slirp_body(BubblewrapSandbox *self, struct slirp_run *run,
				      const Workspace *workspace,
				      const Strv *command_argv,
				      const ExecutionProfile *profile,
				      const ResourceLimits *limits,
				      const CgroupLimits *cgroup_limits)
{
	struct bubblewrap_sandbox_build_argv_opts build = { 0 };
	struct sandbox_network_files files;
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed, *slirp_output;
	Strv *bwrap_argv, *scoped_argv, *scope_env;
	ToolResult *invalid;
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
	bwrap_argv = self->build_argv(workspace, command_argv, profile, NETWORK_BACKEND_SLIRP4NETNS, &build);

	if (!bwrap_argv)
		return NULL;

	/*
	 * Only bwrap and its descendants enter the scope: slirp4netns stays
	 * outside, so a limit hit inside the sandbox never kills the helper.
	 */

	if (cgroup_limits->active()) {
		run->scope_unit = SystemdScopeRunner::unit_name();
		scoped_argv = self->scope_runner->wrap(bwrap_argv,
							cgroup_limits, run->scope_unit);

		if (!scoped_argv)
			return NULL;

		scope_env = env_list(self->scope_runner->supervisor_env());
	} else {
		scoped_argv = bwrap_argv;
		scope_env = Strv::create();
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
	run->bwrap_process = Popen::create(scoped_argv, &opts);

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
		completed = Popen::communicate(run->bwrap_process, NULL, 0, 1);

		if (!completed)
			return NULL;

		if (completed->timed_out)
			return static_cast<ToolResult*>(sp_proc_raise_timeout(completed));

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

		invalid = ToolResult::create(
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
	opts.env = Strv::create();
	opts.pass_fds = slirp_fds;
	opts.pass_fds_len = SP_ARRAY_LEN(slirp_fds);
	run->slirp_process = Popen::create(
		Strv::of(self->slirp_binary,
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
	completed = Popen::communicate(run->bwrap_process, NULL, 0,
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
			self->scope_runner->terminate(run->scope_unit);

		stop_process(run->bwrap_process, false);

		return ToolResult::create("timeout", sp_fmt("bubblewrap sandbox timed out after %llds",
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

static ToolResult *run_with_slirp(BubblewrapSandbox *self,
					  const Workspace *workspace,
					  const Strv *command_argv,
					  const ExecutionProfile *profile,
					  const ResourceLimits *limits,
					  const CgroupLimits *cgroup_limits)
{
	struct slirp_run run = {
		.sandbox_child_pidfd = -1, .namespace_net_fd = -1, .namespace_user_fd = -1,
		.info_read = -1, .info_write = -1, .block_read = -1, .release_write = -1,
		.ready_read = -1, .ready_write = -1, .exit_read = -1, .exit_write = -1,
	};
	struct sp_err_state *pending = NULL;
	ToolResult *result;
	bool verified = false;

	if (!cgroup_limits)
		cgroup_limits = CgroupLimits::create(NULL, NULL, NULL, NULL);

	result = slirp_body(self, &run, workspace, command_argv, profile, limits, cgroup_limits);

	if (run.temporary)
		sp_fs_rmtree(run.temporary, true);

	if (!result) {
		if (sp_err_is(&Exception)) {
			result = ToolResult::create(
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
			self->scope_runner->terminate(run.scope_unit);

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
		return ToolResult::create("failed", "network sandbox cleanup could not verify "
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
 * @param workspace  Workspace the preflight command runs in.
 * @return An "ok" or "failed" result carrying the command's output; NULL
 *         with a pending error on failure.
 * @exception OSError as BubblewrapSandbox::run().
 */

ToolResult *BubblewrapSandbox::preflight(const Workspace *workspace)
{
	ToolResult *unavailable = binary_status(this);
	ToolResult *result;
	const char *mount;
	char *check;

	if (unavailable)
		return unavailable;

	/* The mount is wherever mount_root() puts it, usually the tree's own path. */

	mount = this->mount_root(workspace, NULL);

	if (!mount)
		return NULL;

	check = sp_fmt("test \"$PWD\" = %s && test -w %s && test \"$HOME\" = %s "
		       "&& test \"$TMPDIR\" = %s",
		       sp_shlex_quote(mount), sp_shlex_quote(mount),
		       sp_shlex_quote(this->spec->home), sp_shlex_quote(this->spec->tmpdir));
	result = this->run(workspace, Strv::of("/bin/sh", "-lc", check, NULL),
					NULL, NETWORK_BACKEND_CLOSED, NULL);

	if (!result)
		return NULL;

	if (result->ok()) {
		this->availability = SANDBOX_AVAILABILITY_AVAILABLE;

		return result_with("ok", "bubblewrap sandbox preflight completed", result->stdout,
				   result->stderr, NULL);
	}

	this->availability = SANDBOX_AVAILABILITY_REFUSED;

	return result_with("failed", "bubblewrap sandbox refused by kernel or runtime",
			   result->stdout, result->stderr, result->exit_code);
}

/**
 * @brief Exercises the complete pidfd and slirp path before a network use.
 *
 * @param workspace  Workspace the probe command runs in.
 * @return An "ok" result, or the status of the failed run with its summary
 *         prefixed; NULL with a pending error on failure.
 */

ToolResult *BubblewrapSandbox::preflight_network(const Workspace *workspace)
{
	ExecutionProfile *profile;
	ToolResult *result;

	profile = execution_profile_from_capabilities(
		Set::of(tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_NETWORK), NULL),
		NULL, NULL);

	if (!profile)
		return NULL;

	result = this->run(workspace, Strv::of("/bin/true", NULL), profile,
					NETWORK_BACKEND_SLIRP4NETNS, NULL);

	if (!result)
		return NULL;

	if (result->ok())
		return ToolResult::create("ok", "slirp4netns network sandbox preflight completed");

	return result_with(result->status,
			   sp_fmt("slirp4netns network sandbox preflight failed: %s",
				  result->summary),
			   result->stdout, result->stderr, result->exit_code);
}
