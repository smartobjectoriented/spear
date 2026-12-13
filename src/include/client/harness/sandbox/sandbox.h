/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Bubblewrap sandbox that runs authorized commands.
 *
 * struct bubblewrap_sandbox confines an already-authorized argv: its mounts,
 * its optional slirp4netns network and the resource limits it applies. It is
 * fail-closed: a contract that cannot be honoured yields a "failed" result,
 * never an unconfined execution.
 */

#ifndef HARNESS_SANDBOX_SANDBOX_H
#define HARNESS_SANDBOX_SANDBOX_H

#include <common/sp.h>

#include <client/harness/sandbox/resource_control.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>

struct cancellation_token;
struct tool_result;

/**
 * @brief ioctl returning a descriptor for the user namespace that owns a
 *        namespace descriptor.
 *
 * Deriving the owner from the network namespace object makes the slirp
 * attachment independent of timing: the owner of a netns never changes.
 */

#define SANDBOX_NS_GET_USERNS 0xB701

/**
 * @brief ioctl reporting which kind of namespace a descriptor refers to.
 */

#define SANDBOX_NS_GET_NSTYPE 0xB703

/**
 * @brief Namespace kind of a network namespace, as SANDBOX_NS_GET_NSTYPE gives it.
 */

#define SANDBOX_CLONE_NEWNET 0x40000000

/**
 * @brief Namespace kind of a user namespace, as SANDBOX_NS_GET_NSTYPE gives it.
 */

#define SANDBOX_CLONE_NEWUSER 0x10000000

/**
 * @brief Observed Bubblewrap state, populated by the preflight.
 */

enum sandbox_availability {
	SANDBOX_AVAILABILITY_UNKNOWN,      /**< "unknown" */
	SANDBOX_AVAILABILITY_AVAILABLE,    /**< "available" */
	SANDBOX_AVAILABILITY_ABSENT,       /**< "absent" */
	SANDBOX_AVAILABILITY_INEXECUTABLE, /**< "inexecutable" */
	SANDBOX_AVAILABILITY_REFUSED,      /**< "refused" */
};

/**
 * @brief The value of a sandbox availability state.
 *
 * @param availability  The state.
 * @return The string given with each enumerator.
 */

const char *sandbox_availability_str(enum sandbox_availability availability);

/**
 * @brief Where the sandbox binds the launcher's ssh agent socket.
 */

#define BUBBLEWRAP_SANDBOX_GIT_AGENT_SOCKET "/run/spear/ssh-agent.sock"

/**
 * @brief Where the sandbox binds the known_hosts file the agent is used with.
 */

#define BUBBLEWRAP_SANDBOX_GIT_KNOWN_HOSTS "/etc/ssh/ssh_known_hosts"

/**
 * @brief Runs a pre-classified argv in a confined Bubblewrap environment.
 *
 * Has no command-policy knowledge: callers supply an argv they have already
 * classified and authorized. The workspace is the sole writable host mount.
 * The runtime mount set assumes a merged-/usr layout: programs and shared
 * libraries live under /usr, and /bin, /lib and /lib64 are links into it.
 *
 * The timeout and the output bound may be changed between two runs. The
 * last two fields are the sandbox's own state: read them, do not set them.
 */

struct bubblewrap_sandbox {
	const char *binary;                        /**< Default "bwrap". */
	const char *slirp_binary;                  /**< Default "slirp4netns". */
	const char *prlimit_binary;                /**< Default "/usr/bin/prlimit". */
	int64_t timeout_seconds;                   /**< Wall timeout of a command; default 45. */
	int64_t max_output_chars;                  /**< Kept per stream; default 10000. */
	int64_t network_ready_timeout_seconds;     /**< Bound on a network setup wait; default 5. */
	struct sandbox_spec *spec;                 /**< Filesystem and environment contract. */
	struct systemd_scope_runner *scope_runner; /**< Enforces the cgroup limits. */
	enum sandbox_availability availability;    /**< Starts unknown. */
	bool network_containment_failed;           /**< A child was not proven dead: no network. */
	sp_val *slirp_pinned_namespaces;           /**< Bool once probed, NULL before. */
	const char *session_tmpdir;                /**< Host directory bound at /tmp, or NULL. */
};

/**
 * @brief Optional arguments of bubblewrap_sandbox_new().
 *
 * A NULL or zero member keeps its default; set the field of the returned
 * sandbox to force a literal zero.
 */

struct bubblewrap_sandbox_opts {
	const char *binary;
	const char *slirp_binary;
	const char *prlimit_binary;
	int64_t timeout_seconds;
	int64_t max_output_chars;
	int64_t network_ready_timeout_seconds;
	struct sandbox_spec *spec;                 /**< Default: sandbox_spec_new(). */
	struct systemd_scope_runner *scope_runner; /**< Default: a runner with its defaults. */
};

/**
 * @brief Creates a sandbox whose availability is still unknown.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The sandbox.
 */

struct bubblewrap_sandbox *bubblewrap_sandbox_new(const struct bubblewrap_sandbox_opts *opts);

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
							const struct workspace *workspace);

/**
 * @brief The host directory bound at /tmp, once the first command made it.
 *
 * @param self  The sandbox.
 * @return The directory; NULL (no error pending) before the first argv, or
 *         when the session has no scratch and a tmpfs is used instead.
 */

const char *bubblewrap_sandbox_session_tmpdir(const struct bubblewrap_sandbox *self);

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
					  const struct execution_profile *profile);

/**
 * @brief Resolver and certificate files bound under /etc for a network run.
 */

struct sandbox_network_files {
	const char *resolv_conf;   /**< Host file bound at /etc/resolv.conf. */
	const char *nsswitch_conf; /**< Host file bound at /etc/nsswitch.conf. */
	const char *ca_bundle;     /**< Host CA bundle, or NULL to bind none. */
};

/**
 * @brief Optional arguments of bubblewrap_sandbox_build_argv().
 */

struct bubblewrap_sandbox_build_argv_opts {
	const struct resource_limits *resource_limits;     /**< Through prlimit when active. */
	const struct sandbox_network_files *network_files; /**< NULL: no network files. */
	sp_val *info_fd;                                   /**< Int for --info-fd, or NULL. */
	sp_val *block_fd;                                  /**< Int for --block-fd, or NULL. */
	sp_val *sync_fd;                                   /**< Int for --sync-fd, or NULL. */
};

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
			      const struct bubblewrap_sandbox_build_argv_opts *opts);

/**
 * @brief Optional arguments of bubblewrap_sandbox_run().
 */

struct bubblewrap_sandbox_run_opts {
	const struct resource_limits *resource_limits; /**< NULL: no per-process limit. */
	const struct cgroup_limits *cgroup_limits;     /**< NULL: no contract, hence no scope. */
	struct cancellation_token *cancellation;       /**< Polled during the run; NULL: never. */
};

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
					   const struct bubblewrap_sandbox_run_opts *opts);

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
						 const struct workspace *workspace);

/**
 * @brief Exercises the complete pidfd and slirp path before a network use.
 *
 * @param self       The sandbox.
 * @param workspace  Workspace the probe command runs in.
 * @return An "ok" result, or the status of the failed run with its summary
 *         prefixed; NULL with a pending error on failure.
 */

struct tool_result *bubblewrap_sandbox_preflight_network(struct bubblewrap_sandbox *self,
							 const struct workspace *workspace);

#endif
