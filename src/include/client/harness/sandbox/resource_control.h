/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Resource control for sandboxed commands.
 *
 * The execution profile derived from granted capabilities, the per-process
 * rlimits and cgroup limits a command runs under, and the transient systemd
 * user scope that enforces the cgroup ones.
 */

#ifndef HARNESS_SANDBOX_RESOURCE_CONTROL_H
#define HARNESS_SANDBOX_RESOURCE_CONTROL_H

#include <common/sp.h>

struct tool_result;

/**
 * @brief Observed state of the transient-scope resource-control mechanism.
 */

enum cgroup_availability {
	CGROUP_AVAILABILITY_UNKNOWN,                 /**< "unknown" */
	CGROUP_AVAILABILITY_AVAILABLE,               /**< "available" */
	CGROUP_AVAILABILITY_SYSTEMD_RUN_ABSENT,      /**< "systemd_run_absent" */
	CGROUP_AVAILABILITY_DELEGATED,               /**< "delegated" */
	CGROUP_AVAILABILITY_SYSTEMCTL_ABSENT,        /**< "systemctl_absent" */
	CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE,    /**< "user_bus_unavailable" */
	CGROUP_AVAILABILITY_CONTROLLERS_UNAVAILABLE, /**< "controllers_unavailable" */
	CGROUP_AVAILABILITY_REFUSED,                 /**< "refused" */
};

/**
 * @brief The value of a cgroup availability state.
 *
 * @param availability  The state.
 * @return The string given with each enumerator.
 */

const char *cgroup_availability_str(enum cgroup_availability availability);

/**
 * @brief Pure execution contract derived from already-granted capabilities.
 *
 * Immutable once built. Capabilities are held by their value, the string of
 * enum tool_primitives_capability ("filesystem:read", "network", ...).
 */

struct execution_profile {
	struct sp_set *capabilities;     /**< Granted capability values. */
	bool workspace_read;
	bool workspace_write;
	bool shell_complex;
	bool network;
	bool gpu;
	bool ssh;
	bool container_runtime;
	bool secrets_allowed;
	struct sp_strv *host_read_paths; /**< Host paths exposed read-only at their own path. */
	struct sp_strv *git_dirs;        /**< Git directories the command's git may write. */
	bool guard_outputs;              /**< Not a build or a test: generated trees read-only. */
	struct sp_strv *protected_paths; /**< Further protected host paths the command reaches. */
	struct sp_strv *cleanup_paths;   /**< What a session-cleanup command removes. */
};

/**
 * @brief Builds a profile from its required fields, without any check.
 *
 * The other booleans are false and the path lists empty; the caller sets
 * them on the result before sharing it.
 *
 * @param capabilities     Granted capability values; copied, NULL for none.
 * @param workspace_read   The workspace is visible.
 * @param workspace_write  The workspace is writable.
 * @param shell_complex    The command is a shell script, not a plain argv.
 * @return The profile.
 */

struct execution_profile *execution_profile_new(const struct sp_set *capabilities,
						bool workspace_read, bool workspace_write,
						bool shell_complex);

/**
 * @brief Optional arguments of execution_profile_from_capabilities().
 */

struct execution_profile_from_capabilities_opts {
	const struct sp_strv *git_dirs;        /**< Default: none. */
	bool guard_outputs;                    /**< Default: false. */
	const struct sp_strv *protected_paths; /**< Default: none. */
	const struct sp_strv *cleanup_paths;   /**< Default: none. */
};

/**
 * @brief Derives the execution contract from a set of granted capabilities.
 *
 * @param capabilities     Granted capability values; NULL for none.
 * @param host_read_paths  Outside paths to expose read-only; NULL for none.
 * @param opts             Write-protection inputs; NULL for the defaults.
 * @return The profile; NULL with a pending error when the grant is incoherent.
 * @exception ValueError when workspace:write comes without filesystem:read,
 *            when ssh, remote:write, git:publish or git:fetch-verify comes
 *            without network, or when outside paths come without host:read.
 */

struct execution_profile *
execution_profile_from_capabilities(const struct sp_set *capabilities,
				    const struct sp_strv *host_read_paths,
				    const struct execution_profile_from_capabilities_opts *opts);

/**
 * @brief The booleans of a profile, for the audit log.
 *
 * @param self  The profile.
 * @return A dict of bools with the keys "host_read", "workspace_read",
 *         "workspace_write", "shell_complex", "network", "gpu", "ssh",
 *         "container_runtime" and "secrets_allowed", in that order.
 */

sp_val *execution_profile_audit_metadata(const struct execution_profile *self);

/**
 * @brief Per-process resource contract of a sandboxed workload.
 *
 * Active limits are applied by prlimit inside Bubblewrap, hard and soft
 * values equal so that a child cannot raise its own soft limit again. Each
 * field is an int, or NULL for no limit.
 */

struct resource_limits {
	sp_val *nofile;          /**< Open descriptors; never 0. */
	sp_val *core_bytes;      /**< Core dump size. */
	sp_val *cpu_seconds;     /**< CPU time. */
	sp_val *file_size_bytes; /**< Size of a written file. */
};

/**
 * @brief Builds and validates a per-process resource contract.
 *
 * @param nofile           Int or NULL.
 * @param core_bytes       Int or NULL.
 * @param cpu_seconds      Int or NULL.
 * @param file_size_bytes  Int or NULL.
 * @return The limits; NULL with a pending error when a value is invalid.
 * @exception ValueError when a value is not an int (a bool is not one), is
 *            negative, or when `nofile` is 0.
 */

struct resource_limits *resource_limits_new(sp_val *nofile, sp_val *core_bytes,
					    sp_val *cpu_seconds, sp_val *file_size_bytes);

/**
 * @brief Tells whether at least one limit is set.
 *
 * @param self  The limits.
 * @return true when a field is not NULL.
 */

bool resource_limits_active(const struct resource_limits *self);

/**
 * @brief The util-linux prlimit options of the set limits, in a stable order.
 *
 * @param self  The limits.
 * @return "--nofile=N:N", "--core=N:N", "--cpu=N:N", "--fsize=N:N", each
 *         present only when its limit is set.
 */

struct sp_strv *resource_limits_prlimit_options(const struct resource_limits *self);

/**
 * @brief The default per-process contract: 4096 descriptors, no core dump.
 *
 * CPU and file-size limits stay opt-in: the wall timeout already exists, and
 * a file-size limit is not a workspace quota and breaks legitimate links.
 *
 * @return The shared default limits; do not modify.
 */

const struct resource_limits *resource_control_default_resource_limits(void);

/**
 * @brief Kernel-enforced resource contract for a whole sandboxed process tree.
 *
 * Applied to bwrap, the command and every descendant at once through a
 * transient systemd user scope, and restricted to the controllers delegated
 * to a regular user session (memory, pids, cpu). Swap is not implied by the
 * memory cap: both knobs stay explicit. Each field is an int, or NULL for no
 * limit.
 */

struct cgroup_limits {
	sp_val *memory_max_bytes;      /**< MemoryMax, at least 1. */
	sp_val *memory_swap_max_bytes; /**< MemorySwapMax, at least 0. */
	sp_val *tasks_max;             /**< TasksMax, at least 1. */
	sp_val *cpu_quota_percent;     /**< CPUQuota in percent of one CPU, at least 1. */
};

/**
 * @brief Builds and validates a process-tree resource contract.
 *
 * @param memory_max_bytes       Int or NULL.
 * @param memory_swap_max_bytes  Int or NULL.
 * @param tasks_max              Int or NULL.
 * @param cpu_quota_percent      Int or NULL.
 * @return The limits; NULL with a pending error when a value is invalid.
 * @exception ValueError when a value is not an int (a bool is not one) or is
 *            below its minimum.
 */

struct cgroup_limits *cgroup_limits_new(sp_val *memory_max_bytes, sp_val *memory_swap_max_bytes,
					sp_val *tasks_max, sp_val *cpu_quota_percent);

/**
 * @brief Tells whether at least one limit is set.
 *
 * @param self  The limits.
 * @return true when a field is not NULL.
 */

bool cgroup_limits_active(const struct cgroup_limits *self);

/**
 * @brief Only the controllers the set fields actually need.
 *
 * @param self  The limits.
 * @return A subset of "memory", "pids", "cpu".
 */

struct sp_set *cgroup_limits_required_controllers(const struct cgroup_limits *self);

/**
 * @brief The unit properties of the set limits, in a stable order.
 *
 * @param self  The limits.
 * @return "MemoryMax=N", "MemorySwapMax=N", "TasksMax=N", "CPUQuota=N%", each
 *         present only when its limit is set.
 */

struct sp_strv *cgroup_limits_systemd_properties(const struct cgroup_limits *self);

/**
 * @brief The production contract: 6 GiB of memory, no swap, 256 tasks, 800% CPU.
 *
 * Swap is pinned to zero on purpose: a memory cap a workload can escape into
 * swap is not a cap. The values are relative to the host they were chosen on.
 *
 * @return The shared default limits; do not modify.
 */

const struct cgroup_limits *resource_control_default_cgroup_limits(void);

/**
 * @brief Prefix of every transient unit a scope runner creates.
 */

#define SYSTEMD_SCOPE_RUNNER_UNIT_PREFIX "spear-tool-"

/**
 * @brief Wraps an argv in a transient systemd user scope.
 *
 * Knows nothing of command policy, capabilities or execution modes: it takes
 * an argv and cgroup limits and produces an argv. One scope is created per
 * sandboxed command and systemd releases it as soon as it finishes.
 */

struct systemd_scope_runner {
	const char *systemd_run_binary;        /**< Default "/usr/bin/systemd-run". */
	const char *systemctl_binary;          /**< Default "/usr/bin/systemctl". */
	double terminate_timeout_seconds;      /**< Bound on a terminate call; default 5.0. */
	const char *runtime_dir;               /**< Forced runtime directory; NULL to detect. */
	enum cgroup_availability availability; /**< Last state observed by availability_for. */
};

/**
 * @brief Optional arguments of systemd_scope_runner_new().
 *
 * A NULL or zero member keeps its default; set the field of the returned
 * runner to force a literal zero.
 */

struct systemd_scope_runner_opts {
	const char *systemd_run_binary;
	const char *systemctl_binary;
	const char *runtime_dir;
	double terminate_timeout_seconds;
};

/**
 * @brief Creates a scope runner whose availability is still unknown.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The runner.
 */

struct systemd_scope_runner *systemd_scope_runner_new(const struct systemd_scope_runner_opts *opts);

/**
 * @brief Generates a unique unit name, never built from caller data.
 *
 * @return "spear-tool-<32 random hex digits>.scope".
 */

char *systemd_scope_runner_unit_name(void);

/**
 * @brief The runtime directory of the user's systemd manager.
 *
 * @param self  The runner.
 * @return The forced directory, else XDG_RUNTIME_DIR when set and not empty,
 *         else "/run/user/<uid>".
 */

const char *systemd_scope_runner_runtime_dir(const struct systemd_scope_runner *self);

/**
 * @brief Minimal environment letting systemd-run reach the user manager.
 *
 * This is the supervisor's environment, never the sandboxed command's:
 * Bubblewrap's --clearenv remains the boundary.
 *
 * @param self  The runner.
 * @return Map with the single key "XDG_RUNTIME_DIR" (values are `const char *`).
 */

struct sp_map *systemd_scope_runner_supervisor_env(const struct systemd_scope_runner *self);

/**
 * @brief Tells whether the limits can be applied, and records the state seen.
 *
 * Fail-closed: there is no degraded mode. An unusable mechanism with an
 * active contract is an error, never plain Bubblewrap. A contract enforced
 * one level up by the container runtime counts as honoured (see
 * systemd_scope_runner_delegated()).
 *
 * @param self    The runner; its availability field is updated.
 * @param limits  The contract to apply.
 * @return NULL (no error pending) when the limits are inactive or can be
 *         applied; otherwise a "failed" result naming what is missing.
 */

struct tool_result *systemd_scope_runner_availability_for(struct systemd_scope_runner *self,
							  const struct cgroup_limits *limits);

/**
 * @brief Tells whether an outer runtime owns the cgroup.
 *
 * @return true when SPEAR_RESOURCE_CONTROL is exactly "delegated".
 */

bool systemd_scope_runner_delegated(void);

/**
 * @brief Returns the argv unchanged, or wrapped in a transient scope.
 *
 * @param self    The runner.
 * @param argv    Command to run; not modified.
 * @param limits  The contract; inactive limits or a delegated cgroup leave
 *                the argv as it is.
 * @param unit    Unit name from systemd_scope_runner_unit_name().
 * @return A fresh argv; NULL with a pending error on failure.
 * @exception ValueError when `argv` is empty.
 */

struct sp_strv *systemd_scope_runner_wrap(const struct systemd_scope_runner *self,
					  const struct sp_strv *argv,
					  const struct cgroup_limits *limits, const char *unit);

/**
 * @brief Kills every process of a unit and lets systemd collect it.
 *
 * The unit is addressed by its unique generated name, so there is no PID
 * reuse race. The call is bounded by terminate_timeout_seconds.
 *
 * @param self  The runner.
 * @param unit  Unit name the scope was created with.
 * @return true when systemctl exited 0; false when it failed, could not be
 *         run or timed out. Never leaves an error pending.
 */

bool systemd_scope_runner_terminate(const struct systemd_scope_runner *self, const char *unit);

#endif
