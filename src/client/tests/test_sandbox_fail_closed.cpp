/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the sandbox's fail-closed refusals: a contract that cannot be
 * honoured yields a "failed" result and nothing is run unconfined.
 *
 * Stand-ins replace bwrap, slirp4netns, prlimit, systemd-run and systemctl.
 * Each records its name in a calls file when it runs, so a test can show
 * that a refusal happened before anything was spawned.
 */

#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <client/harness/sandbox/sandbox.h>
#include <common/sp_fs.h>
#include <common/sp_shlex.h>
#include <common/sp_test.h>

/**
 * @brief A workspace, its stand-in programs and the file they record into.
 */

struct fixture {
	char *dir;                   /**< Scratch directory holding everything. */
	char *calls;                 /**< One line per stand-in run. */
	Workspace *workspace; /**< Primary root under dir. */
};

/**
 * @brief Writes a stand-in program that records its name, then runs a body.
 *
 * @param fx    The fixture.
 * @param name  File name, recorded on each run.
 * @param body  Shell lines run after the record, or "" for none.
 * @param mode  File mode: 0755 for a runnable one, 0644 for one that is not.
 * @return The program's absolute path.
 */

static char *stand_in(struct fixture *fx, const char *name, const char *body, int mode)
{
	char *path = sp_path_div(fx->dir, "bin", name, NULL);

	sp_fs_makedirs(sp_path_div(fx->dir, "bin", NULL), 0755, true);
	sp_fs_write_text(path, sp_fmt("#!/bin/sh\necho %s >> %s\n%s\n", name,
				      sp_shlex_quote(fx->calls), body));
	sp_fs_chmod(path, mode);

	return path;
}

/**
 * @brief The stand-ins' runs so far.
 *
 * @param fx  The fixture.
 * @return Their names, one per line; "" when none ran.
 */

static char *calls(const struct fixture *fx)
{
	char *text = sp_fs_exists(fx->calls) ? sp_fs_read_text(fx->calls) : NULL;

	return const_cast<char*>(text ? text : "");
}

/**
 * @brief A fresh workspace and calls file; no cgroup delegation.
 *
 * @return The fixture.
 */

static struct fixture fixture(void)
{
	struct fixture fx;
	char *root;

	unsetenv("SPEAR_RESOURCE_CONTROL");
	fx.dir = sp_fs_mkdtemp("sandbox-fc.", NULL, NULL);
	fx.calls = sp_path_div(fx.dir, "calls", NULL);
	root = sp_path_div(fx.dir, "ws", NULL);
	sp_fs_makedirs(root, 0755, true);
	fx.workspace = Workspace::from_path(root, false, NULL);

	return fx;
}

/**
 * @brief A sandbox whose bwrap is the given program.
 *
 * @param bwrap   The bwrap binary.
 * @param runner  Scope runner, or NULL for the default one.
 * @return The sandbox.
 */

static BubblewrapSandbox *sandbox(const char *bwrap, SystemdScopeRunner *runner)
{
	struct bubblewrap_sandbox_opts opts = { 0 };

	opts.binary = bwrap;
	opts.timeout_seconds = 10;
	opts.scope_runner = runner;

	return BubblewrapSandbox::create(&opts);
}

/**
 * @brief Runs /bin/true through the sandbox on the closed backend.
 *
 * @param sb       The sandbox.
 * @param fx       The fixture.
 * @param profile  Execution contract, or NULL.
 * @param opts     Limits, or NULL.
 * @return The result, never NULL.
 */

static ToolResult *run_closed(BubblewrapSandbox *sb, const struct fixture *fx,
				      const ExecutionProfile *profile,
				      const struct bubblewrap_sandbox_run_opts *opts)
{
	ToolResult *result = sb->run(fx->workspace, Strv::of("/bin/true", NULL), profile, NETWORK_BACKEND_CLOSED,
		opts);

	SP_EXPECT(result != NULL);

	return result ? result : ToolResult::create("error", sp_err_msg());
}

/**
 * @brief A profile granting the workspace and the given capability.
 *
 * @param capability  Further capability, or -1 for none.
 * @return The profile.
 */

static ExecutionProfile *profile_with(int capability)
{
	Set *caps = Set::of(
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE), NULL);

	if (capability >= 0)
		Set::add(caps, tool_primitives_capability_str(static_cast<tool_primitives_capability>(capability)));

	return ExecutionProfile::create(caps, true, true, false);
}

/**
 * @brief The stand-in bwrap does run when nothing stands in the way.
 *
 * Without this control every "nothing ran" check below would pass for a
 * stand-in that never records.
 */

static void test_control_runs(void)
{
	struct fixture fx = fixture();
	BubblewrapSandbox *sb = sandbox(stand_in(&fx, "bwrap", "", 0755), NULL);
	ToolResult *result = run_closed(sb, &fx, NULL, NULL);

	SP_EXPECT_STR(result->status, "ok");
	SP_EXPECT_STR(calls(&fx), "bwrap\n");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief A missing or non-executable bwrap is reported and remembered.
 */

static void test_bwrap_unavailable(void)
{
	struct fixture fx = fixture();
	char *bwrap = sp_path_div(fx.dir, "bin", "bwrap", NULL);
	BubblewrapSandbox *sb = sandbox(bwrap, NULL);
	ToolResult *result = run_closed(sb, &fx, NULL, NULL);

	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, "bubblewrap sandbox unavailable: bwrap is absent");
	SP_EXPECT_INT(sb->availability, SANDBOX_AVAILABILITY_ABSENT);

	/* Terminal: a later check does not try again, even once bwrap appears. */

	stand_in(&fx, "bwrap", "", 0755);
	result = sb->ensure_available(fx.workspace);
	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, "bubblewrap sandbox unavailable");
	SP_EXPECT_STR(calls(&fx), "");

	sb = sandbox(stand_in(&fx, "bwrap", "", 0644), NULL);
	result = run_closed(sb, &fx, NULL, NULL);
	SP_EXPECT_STR(result->summary, "bubblewrap sandbox unavailable: bwrap is not executable");
	SP_EXPECT_INT(sb->availability, SANDBOX_AVAILABILITY_INEXECUTABLE);
	SP_EXPECT_STR(calls(&fx), "");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief A sandbox the kernel refuses stays refused without a second try.
 */

static void test_preflight_refused(void)
{
	struct fixture fx = fixture();
	BubblewrapSandbox *sb = sandbox(stand_in(&fx, "bwrap", "exit 1", 0755), NULL);
	ToolResult *result = sb->ensure_available(fx.workspace);

	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, "bubblewrap sandbox refused by kernel or runtime");
	SP_EXPECT_INT(sb->availability, SANDBOX_AVAILABILITY_REFUSED);

	result = sb->ensure_available(fx.workspace);
	SP_EXPECT_STR(result->summary, "bubblewrap sandbox unavailable");
	SP_EXPECT_STR(calls(&fx), "bwrap\n");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief Active per-process limits without a runnable prlimit run nothing.
 */

static void test_prlimit_unavailable(void)
{
	struct fixture fx = fixture();
	BubblewrapSandbox *sb = sandbox(stand_in(&fx, "bwrap", "", 0755), NULL);
	struct bubblewrap_sandbox_run_opts opts = { 0 };
	ToolResult *result;

	opts.resource_limits = ResourceLimits::create(NULL, NULL, spv_int(10), NULL);
	sb->prlimit_binary = sp_path_div(fx.dir, "bin", "prlimit", NULL);
	result = run_closed(sb, &fx, NULL, &opts);
	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, "resource limits unavailable: prlimit is absent");

	sb->prlimit_binary = stand_in(&fx, "prlimit", "", 0644);
	result = run_closed(sb, &fx, NULL, &opts);
	SP_EXPECT_STR(result->summary, "resource limits unavailable: prlimit is not executable");
	SP_EXPECT_STR(calls(&fx), "");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief Runs with a memory contract through a runner and checks the refusal.
 *
 * @param fx       The fixture; its bwrap stand-in must not run.
 * @param runner   The scope runner.
 * @param summary  Expected summary.
 * @param state    Expected availability of the runner.
 */

static void expect_cgroup_refusal(struct fixture *fx, SystemdScopeRunner *runner,
				  const char *summary, enum cgroup_availability state)
{
	BubblewrapSandbox *sb = sandbox(stand_in(fx, "bwrap", "", 0755), runner);
	struct bubblewrap_sandbox_run_opts opts = { 0 };
	ToolResult *result;

	opts.cgroup_limits = CgroupLimits::create(spv_int(256 << 20), NULL, NULL, NULL);
	result = run_closed(sb, fx, NULL, &opts);
	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, summary);
	SP_EXPECT_INT(runner->availability, state);
	SP_EXPECT_STR(calls(fx), "");
}

/**
 * @brief A cgroup contract never degrades to an unlimited run.
 */

static void test_cgroup_unavailable(void)
{
	struct fixture fx = fixture();
	struct systemd_scope_runner_opts ro = { 0 };
	char *runtime = sp_path_div(fx.dir, "run", NULL);

	ro.systemd_run_binary = sp_path_div(fx.dir, "bin", "systemd-run", NULL);
	ro.systemctl_binary = stand_in(&fx, "systemctl", "", 0755);
	ro.runtime_dir = runtime;
	expect_cgroup_refusal(&fx, SystemdScopeRunner::create(&ro),
			      "resource control unavailable: systemd-run is absent",
			      CGROUP_AVAILABILITY_SYSTEMD_RUN_ABSENT);

	ro.systemd_run_binary = stand_in(&fx, "systemd-run", "", 0755);
	ro.systemctl_binary = stand_in(&fx, "systemctl", "", 0644);
	expect_cgroup_refusal(&fx, SystemdScopeRunner::create(&ro),
			      "resource control unavailable: systemctl is absent",
			      CGROUP_AVAILABILITY_SYSTEMCTL_ABSENT);

	ro.systemctl_binary = stand_in(&fx, "systemctl", "", 0755);
	expect_cgroup_refusal(&fx, SystemdScopeRunner::create(&ro),
			      "resource control unavailable: XDG_RUNTIME_DIR is invalid",
			      CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE);

	sp_fs_makedirs(runtime, 0700, true);
	expect_cgroup_refusal(&fx, SystemdScopeRunner::create(&ro),
			      "resource control unavailable: user bus is absent",
			      CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE);

	sp_fs_write_text(sp_path_div(runtime, "bus", NULL), "");
	expect_cgroup_refusal(&fx, SystemdScopeRunner::create(&ro),
			      "resource control unavailable: user bus is not a socket",
			      CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE);
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief A cgroup owned by the container runtime is honoured, not refused.
 */

static void test_cgroup_delegated(void)
{
	struct fixture fx = fixture();
	struct systemd_scope_runner_opts ro = { 0 };
	SystemdScopeRunner *runner;
	BubblewrapSandbox *sb;
	struct bubblewrap_sandbox_run_opts opts = { 0 };
	ToolResult *result;

	ro.systemd_run_binary = sp_path_div(fx.dir, "bin", "systemd-run", NULL);
	ro.systemctl_binary = ro.systemd_run_binary;
	runner = SystemdScopeRunner::create(&ro);
	sb = sandbox(stand_in(&fx, "bwrap", "", 0755), runner);
	opts.cgroup_limits = CgroupLimits::create(spv_int(256 << 20), NULL, NULL, NULL);
	setenv("SPEAR_RESOURCE_CONTROL", "delegated", 1);
	result = run_closed(sb, &fx, NULL, &opts);
	unsetenv("SPEAR_RESOURCE_CONTROL");
	SP_EXPECT_STR(result->status, "ok");
	SP_EXPECT_INT(runner->availability, CGROUP_AVAILABILITY_DELEGATED);
	SP_EXPECT_STR(calls(&fx), "bwrap\n");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief Capabilities the sandbox does not implement are refused, not ignored.
 */

static void test_unimplemented_capabilities(void)
{
	static const struct {
		int capability;
		const char *name;
	} cases[] = {
		{ TOOL_PRIMITIVES_CAPABILITY_GPU, "gpu" },
		{ TOOL_PRIMITIVES_CAPABILITY_SSH, "ssh" },
		{ TOOL_PRIMITIVES_CAPABILITY_CONTAINER_RUNTIME, "container-runtime" },
		{ TOOL_PRIMITIVES_CAPABILITY_SECRETS, "secrets" },
		{ TOOL_PRIMITIVES_CAPABILITY_BROWSER, "browser" },
	};
	struct fixture fx = fixture();
	BubblewrapSandbox *sb = sandbox(stand_in(&fx, "bwrap", "", 0755), NULL);
	ExecutionProfile *network;
	ToolResult *result;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		result = run_closed(sb, &fx, profile_with(cases[i].capability), NULL);
		SP_EXPECT_STR(result->status, "failed");
		SP_EXPECT_STR(result->summary,
			      sp_cat("could not build bubblewrap sandbox command: "
				     "capability/profile not implemented: ",
				     cases[i].name, NULL));
	}

	/* A network grant is never run on the backend without network. */

	network = profile_with(TOOL_PRIMITIVES_CAPABILITY_NETWORK);
	network->network = true;
	result = run_closed(sb, &fx, network, NULL);
	SP_EXPECT_STR(result->summary, "could not build bubblewrap sandbox command: "
				       "network execution profile requires slirp4netns backend");
	SP_EXPECT_STR(calls(&fx), "");
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief Runs /bin/true on the slirp4netns backend and checks the refusal.
 *
 * @param sb       The sandbox.
 * @param fx       The fixture.
 * @param profile  Execution contract, or NULL.
 * @param summary  Expected summary.
 */

static void expect_network_refusal(BubblewrapSandbox *sb, const struct fixture *fx,
				   const ExecutionProfile *profile, const char *summary)
{
	ToolResult *result = sb->run(fx->workspace, Strv::of("/bin/true", NULL), profile,
		NETWORK_BACKEND_SLIRP4NETNS, NULL);

	SP_EXPECT(result != NULL);

	if (!result)
		return;

	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT_STR(result->summary, summary);
}

/**
 * @brief The network backend refuses rather than run without its guarantees.
 */

static void test_network_unavailable(void)
{
	struct fixture fx = fixture();
	BubblewrapSandbox *sb = sandbox(stand_in(&fx, "bwrap", "", 0755), NULL);
	ExecutionProfile *network = profile_with(TOOL_PRIMITIVES_CAPABILITY_NETWORK);
	const char *pinned_help = "echo '  --netns-type=TYPE --userns-path=PATH'";

	network->network = true;
	sb->slirp_binary = sp_path_div(fx.dir, "bin", "slirp4netns", NULL);
	expect_network_refusal(sb, &fx, network,
			       "slirp4netns network backend unavailable: helper is absent");

	sb->slirp_binary = stand_in(&fx, "slirp4netns", pinned_help, 0644);
	expect_network_refusal(sb, &fx, network,
			       "slirp4netns network backend unavailable: helper is not executable");

	/* Attachment by pid is race-prone: a helper without the pinned form is refused. */

	sb->slirp_binary = stand_in(&fx, "slirp4netns", "echo '  --netns-type=TYPE'", 0755);
	expect_network_refusal(sb, &fx, network,
			       "slirp4netns network backend unavailable: pinned namespace "
			       "attachment requires --netns-type and --userns-path");

	sb = sandbox(stand_in(&fx, "bwrap", "", 0755), NULL);
	sb->slirp_binary = stand_in(&fx, "slirp4netns", pinned_help, 0755);
	expect_network_refusal(sb, &fx, NULL,
			       "slirp4netns backend requires a network execution profile");
	expect_network_refusal(sb, &fx, profile_with(TOOL_PRIMITIVES_CAPABILITY_GPU),
			       "capability/profile not implemented: gpu");

	/* Once a child was not proven dead, the network stays off for the session. */

	sb->network_containment_failed = true;
	expect_network_refusal(sb, &fx, network,
			       "slirp4netns network backend unavailable: containment failure");

	SP_EXPECT(!sp_contains(calls(&fx), "bwrap"));
	sp_fs_rmtree(fx.dir, true);
}

/**
 * @brief A remote:write grant gets the same narrow ssh-agent plumbing as the
 *        validated push forms, and a chained shell still gets none of it.
 */

static void test_remote_write_agent_plumbing(void)
{
	const char *saved_sock = sp_env_get("SSH_AUTH_SOCK", NULL);
	const char *saved_hosts = sp_env_get("SPEAR_GIT_KNOWN_HOSTS", NULL);
	struct fixture fx = fixture();
	char *dump = sp_path_div(fx.dir, "argv.txt", NULL);
	char *agent = sp_path_div(fx.dir, "a.sock", NULL);
	char *known_hosts = sp_path_div(fx.dir, "known_hosts", NULL);
	const char *pinned_help = "echo '  --netns-type=TYPE --userns-path=PATH'";
	struct bubblewrap_sandbox_run_opts opts = { 0 };
	struct sockaddr_un addr = { 0 };
	ExecutionProfile *remote_write;
	BubblewrapSandbox *sb;
	char *recorded;
	ToolResult *result;
	int sock_fd;

	/* The stand-in records its argv: printf's %s is escaped as %%, so
	 * only the dump path is an interpolation argument. */

	stand_in(&fx, "bwrap",
		sp_fmt("printf '%%s\\n' \"$@\" > %s", sp_shlex_quote(dump)),
		0755);
	stand_in(&fx, "slirp4netns", pinned_help, 0755);
	sp_fs_write_text(known_hosts, "host key\n");

	/*
	 * The agent must be a socket. A bound Unix-domain socket stands in
	 * for ssh-agent: no fork, no daemon, no external program.
	 */

	if (strlen(agent) >= sizeof(addr.sun_path)) {
		sp_fs_rmtree(fx.dir, true);

		if (saved_sock)
			sp_env_set("SSH_AUTH_SOCK", saved_sock);
		else
			sp_env_unset("SSH_AUTH_SOCK");

		if (saved_hosts)
			sp_env_set("SPEAR_GIT_KNOWN_HOSTS", saved_hosts);
		else
			sp_env_unset("SPEAR_GIT_KNOWN_HOSTS");

		return;
	}

	sock_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	SP_EXPECT(sock_fd >= 0);
	if (sock_fd < 0) {
		sp_fs_rmtree(fx.dir, true);

		if (saved_sock)
			sp_env_set("SSH_AUTH_SOCK", saved_sock);
		else
			sp_env_unset("SSH_AUTH_SOCK");

		if (saved_hosts)
			sp_env_set("SPEAR_GIT_KNOWN_HOSTS", saved_hosts);
		else
			sp_env_unset("SPEAR_GIT_KNOWN_HOSTS");

		return;
	}

	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, agent, sizeof(addr.sun_path) - 1);

	if (bind(sock_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
		sp_raise(&OSError, "bind on the agent socket failed");
		close(sock_fd);
		sp_fs_rmtree(fx.dir, true);

		if (saved_sock)
			sp_env_set("SSH_AUTH_SOCK", saved_sock);
		else
			sp_env_unset("SSH_AUTH_SOCK");

		if (saved_hosts)
			sp_env_set("SPEAR_GIT_KNOWN_HOSTS", saved_hosts);
		else
			sp_env_unset("SPEAR_GIT_KNOWN_HOSTS");

		return;
	}

	sp_env_set("SSH_AUTH_SOCK", agent);
	sp_env_set("SPEAR_GIT_KNOWN_HOSTS", known_hosts);

	remote_write = profile_with(TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE);
	remote_write->network = true;
	sb = sandbox(sp_path_div(fx.dir, "bin", "bwrap", NULL), NULL);
	sb->slirp_binary = sp_path_div(fx.dir, "bin", "slirp4netns", NULL);
	/*
	 * The stand-ins cannot complete network containment, so the run does
	 * not report "ok"; the test checks the recorded argv, not successful
	 * execution.
	 */

	result = sb->run(fx.workspace, Strv::of("/bin/true", NULL), remote_write,
			 NETWORK_BACKEND_SLIRP4NETNS, &opts);
	SP_EXPECT(result != NULL);
	recorded = sp_fs_exists(dump) ? sp_fs_read_text(dump) : NULL;
	SP_EXPECT(recorded != NULL);
	if (recorded) {
		/* The same mounts and overrides the validated push gets. */

		SP_EXPECT(sp_contains(recorded, BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET));
		SP_EXPECT(sp_contains(recorded, known_hosts));
		SP_EXPECT(sp_contains(recorded, BUBBLEWRAP_SANDBOX_GIT_KNOWN_HOSTS));
		SP_EXPECT(sp_contains(recorded, "GIT_SSH_COMMAND"));
		SP_EXPECT(sp_contains(recorded, "core.hooksPath"));
	}

	/* A chained shell never gets the agent, whatever the grant. */

	{
		ExecutionProfile *complex =
			ExecutionProfile::create(remote_write->capabilities, true, true, true);

		complex->network = true;
		unlink(dump);
		result = sb->run(fx.workspace, Strv::of("/bin/true", NULL), complex,
				 NETWORK_BACKEND_SLIRP4NETNS, &opts);
		SP_EXPECT(result != NULL);
		recorded = sp_fs_exists(dump) ? sp_fs_read_text(dump) : NULL;
		SP_EXPECT(recorded != NULL);
		if (recorded)
			SP_EXPECT(!sp_contains(recorded, BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET));
	}

	/*
	 * The agent's presence, not the grant, decides: unsetting SSH_AUTH_SOCK
	 * removes the plumbing even with remote:write still granted.
	 */

	sp_env_unset("SSH_AUTH_SOCK");
	unlink(dump);
	result = sb->run(fx.workspace, Strv::of("/bin/true", NULL), remote_write,
			 NETWORK_BACKEND_SLIRP4NETNS, &opts);
	SP_EXPECT(result != NULL);
	recorded = sp_fs_exists(dump) ? sp_fs_read_text(dump) : NULL;
	SP_EXPECT(recorded != NULL);
	if (recorded)
		SP_EXPECT(!sp_contains(recorded, BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET));

	close(sock_fd);
	sp_fs_rmtree(fx.dir, true);

	if (saved_sock)
		sp_env_set("SSH_AUTH_SOCK", saved_sock);
	else
		sp_env_unset("SSH_AUTH_SOCK");

	if (saved_hosts)
		sp_env_set("SPEAR_GIT_KNOWN_HOSTS", saved_hosts);
	else
		sp_env_unset("SPEAR_GIT_KNOWN_HOSTS");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_control_runs);
	SP_RUN(test_bwrap_unavailable);
	SP_RUN(test_preflight_refused);
	SP_RUN(test_prlimit_unavailable);
	SP_RUN(test_cgroup_unavailable);
	SP_RUN(test_cgroup_delegated);
	SP_RUN(test_unimplemented_capabilities);
	SP_RUN(test_network_unavailable);
	SP_RUN(test_remote_write_agent_plumbing);

	return sp_test_report();
}
