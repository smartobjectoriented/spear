/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Resource control for sandboxed commands.
 *
 * The execution profile derived from granted capabilities, the per-process
 * rlimits and cgroup limits a command runs under, and the transient systemd
 * user scope that enforces the cgroup ones.
 */

#include <client/harness/sandbox/resource_control.h>

#include <sys/stat.h>
#include <unistd.h>

#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>

/**
 * @brief The value of a cgroup availability state.
 *
 * @param availability  The state.
 * @return The string given with each enumerator.
 */

const char *cgroup_availability_str(enum cgroup_availability availability)
{
	switch (availability) {
	case CGROUP_AVAILABILITY_UNKNOWN:
		return "unknown";
	case CGROUP_AVAILABILITY_AVAILABLE:
		return "available";
	case CGROUP_AVAILABILITY_SYSTEMD_RUN_ABSENT:
		return "systemd_run_absent";
	case CGROUP_AVAILABILITY_DELEGATED:
		return "delegated";
	case CGROUP_AVAILABILITY_SYSTEMCTL_ABSENT:
		return "systemctl_absent";
	case CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE:
		return "user_bus_unavailable";
	case CGROUP_AVAILABILITY_CONTROLLERS_UNAVAILABLE:
		return "controllers_unavailable";
	case CGROUP_AVAILABILITY_REFUSED:
		return "refused";
	}

	return "unknown";
}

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
						bool shell_complex)
{
	struct execution_profile *self = SP_NEW(struct execution_profile);

	self->capabilities = capabilities ? sp_set_copy(capabilities) : sp_set_new();
	self->workspace_read = workspace_read;
	self->workspace_write = workspace_write;
	self->shell_complex = shell_complex;
	self->host_read_paths = sp_strv_new();
	self->git_dirs = sp_strv_new();
	self->protected_paths = sp_strv_new();
	self->cleanup_paths = sp_strv_new();

	return self;
}

/**
 * @brief Tells whether a capability is in a granted set.
 *
 * @param granted     Capability values.
 * @param capability  Capability to look up.
 * @return true when its value is in the set.
 */

static bool has_capability(const struct sp_set *granted, enum tool_primitives_capability capability)
{
	return sp_set_has(granted, tool_primitives_capability_str(capability));
}

/**
 * @brief Copies an optional list.
 *
 * @param v  List; NULL for none.
 * @return A fresh list, empty for NULL.
 */

static struct sp_strv *copy_or_empty(const struct sp_strv *v)
{
	return v ? sp_strv_copy(v) : sp_strv_new();
}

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
				    const struct execution_profile_from_capabilities_opts *opts)
{
	static const struct execution_profile_from_capabilities_opts defaults = {};
	struct sp_set *granted = capabilities ? sp_set_copy(capabilities) : sp_set_new();
	bool workspace_read = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ);
	bool workspace_write = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE);
	bool network = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_NETWORK);
	bool ssh = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_SSH);
	struct execution_profile *self;

	if (!opts)
		opts = &defaults;

	if (workspace_write && !workspace_read)
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "workspace:write requires filesystem:read"));

	if (ssh && !network)
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "ssh requires network"));

	if (has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_REMOTE_WRITE) && !network)
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "remote:write requires network"));

	/*
	 * Publishing a branch, and the one verification fetch, are network
	 * acts: routed to a closed sandbox they would report a success that
	 * never reached a remote.
	 */

	if (has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_GIT_PUBLISH) && !network)
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "git:publish requires network"));

	if (has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_GIT_FETCH_VERIFY) && !network)
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "git:fetch-verify requires network"));

	if (host_read_paths && host_read_paths->len &&
	    !has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_HOST_READ))
		return static_cast<struct execution_profile*>(sp_raise(&ValueError, "outside paths require host:read"));

	self = execution_profile_new(
		granted, workspace_read, workspace_write,
		has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_SHELL_COMPLEX));
	self->network = network;
	self->gpu = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_GPU);
	self->ssh = ssh;
	self->container_runtime =
		has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_CONTAINER_RUNTIME);
	self->secrets_allowed = has_capability(granted, TOOL_PRIMITIVES_CAPABILITY_SECRETS);
	self->host_read_paths = copy_or_empty(host_read_paths);
	self->git_dirs = copy_or_empty(opts->git_dirs);
	self->guard_outputs = opts->guard_outputs;
	self->protected_paths = copy_or_empty(opts->protected_paths);
	self->cleanup_paths = copy_or_empty(opts->cleanup_paths);

	return self;
}

/**
 * @brief The booleans of a profile, for the audit log.
 *
 * @param self  The profile.
 * @return A dict of bools with the keys "host_read", "workspace_read",
 *         "workspace_write", "shell_complex", "network", "gpu", "ssh",
 *         "container_runtime" and "secrets_allowed", in that order.
 */

sp_val *execution_profile_audit_metadata(const struct execution_profile *self)
{
	bool host_read = self->host_read_paths && self->host_read_paths->len;

	return spv_dict_of("host_read", spv_bool(host_read),
			   "workspace_read", spv_bool(self->workspace_read),
			   "workspace_write", spv_bool(self->workspace_write),
			   "shell_complex", spv_bool(self->shell_complex),
			   "network", spv_bool(self->network),
			   "gpu", spv_bool(self->gpu),
			   "ssh", spv_bool(self->ssh),
			   "container_runtime", spv_bool(self->container_runtime),
			   "secrets_allowed", spv_bool(self->secrets_allowed),
			   NULL);
}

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
					    sp_val *cpu_seconds, sp_val *file_size_bytes)
{
	const char *names[] = { "nofile", "core_bytes", "cpu_seconds", "file_size_bytes" };
	sp_val *values[] = { nofile, core_bytes, cpu_seconds, file_size_bytes };
	struct resource_limits *self;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		sp_val *value = values[i];

		if (value && (!spv_is_int(value) || spv_as_int(value, 0) < 0))
			return static_cast<struct resource_limits*>(sp_raise(&ValueError, "%s must be a non-negative integer or None",
					names[i]));
	}

	if (nofile && spv_as_int(nofile, 0) == 0)
		return static_cast<struct resource_limits*>(sp_raise(&ValueError, "nofile must be greater than zero"));

	self = SP_NEW(struct resource_limits);
	self->nofile = nofile;
	self->core_bytes = core_bytes;
	self->cpu_seconds = cpu_seconds;
	self->file_size_bytes = file_size_bytes;

	return self;
}

/**
 * @brief Tells whether at least one limit is set.
 *
 * @param self  The limits.
 * @return true when a field is not NULL.
 */

bool resource_limits_active(const struct resource_limits *self)
{
	return self->nofile || self->core_bytes || self->cpu_seconds || self->file_size_bytes;
}

/**
 * @brief The util-linux prlimit options of the set limits, in a stable order.
 *
 * @param self  The limits.
 * @return "--nofile=N:N", "--core=N:N", "--cpu=N:N", "--fsize=N:N", each
 *         present only when its limit is set.
 */

struct sp_strv *resource_limits_prlimit_options(const struct resource_limits *self)
{
	const char *options[] = { "nofile", "core", "cpu", "fsize" };
	const sp_val *values[] = { self->nofile, self->core_bytes, self->cpu_seconds,
				   self->file_size_bytes };
	struct sp_strv *out = sp_strv_new();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (values[i]) {
			long long value = (long long)spv_as_int(values[i], 0);

			sp_strv_push(out, sp_fmt("--%s=%lld:%lld", options[i], value, value));
		}
	}

	return out;
}

/**
 * @brief The default per-process contract: 4096 descriptors, no core dump.
 *
 * CPU and file-size limits stay opt-in: the wall timeout already exists, and
 * a file-size limit is not a workspace quota and breaks legitimate links.
 *
 * @return The shared default limits; do not modify.
 */

const struct resource_limits *resource_control_default_resource_limits(void)
{
	static struct resource_limits *limits;

	if (!limits)
		limits = resource_limits_new(spv_int(4096), spv_int(0), NULL, NULL);

	return limits;
}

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
					sp_val *tasks_max, sp_val *cpu_quota_percent)
{
	const char *names[] = { "memory_max_bytes", "memory_swap_max_bytes", "tasks_max",
				"cpu_quota_percent" };
	sp_val *values[] = { memory_max_bytes, memory_swap_max_bytes, tasks_max,
			     cpu_quota_percent };
	const int64_t minimums[] = { 1, 0, 1, 1 };
	struct cgroup_limits *self;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (!values[i])
			continue;

		/* A bool is not accepted as an int: it would silently become 0 or 1. */

		if (!spv_is_int(values[i]) || spv_as_int(values[i], 0) < minimums[i])
			return static_cast<struct cgroup_limits*>(sp_raise(&ValueError, "%s must be None or an integer >= %lld",
					names[i], (long long)minimums[i]));
	}

	self = SP_NEW(struct cgroup_limits);
	self->memory_max_bytes = memory_max_bytes;
	self->memory_swap_max_bytes = memory_swap_max_bytes;
	self->tasks_max = tasks_max;
	self->cpu_quota_percent = cpu_quota_percent;

	return self;
}

/**
 * @brief Tells whether at least one limit is set.
 *
 * @param self  The limits.
 * @return true when a field is not NULL.
 */

bool cgroup_limits_active(const struct cgroup_limits *self)
{
	return self->memory_max_bytes || self->memory_swap_max_bytes || self->tasks_max ||
	       self->cpu_quota_percent;
}

/**
 * @brief Only the controllers the set fields actually need.
 *
 * @param self  The limits.
 * @return A subset of "memory", "pids", "cpu".
 */

struct sp_set *cgroup_limits_required_controllers(const struct cgroup_limits *self)
{
	struct sp_set *controllers = sp_set_new();

	if (self->memory_max_bytes || self->memory_swap_max_bytes)
		sp_set_add(controllers, "memory");

	if (self->tasks_max)
		sp_set_add(controllers, "pids");

	if (self->cpu_quota_percent)
		sp_set_add(controllers, "cpu");

	return controllers;
}

/**
 * @brief The unit properties of the set limits, in a stable order.
 *
 * @param self  The limits.
 * @return "MemoryMax=N", "MemorySwapMax=N", "TasksMax=N", "CPUQuota=N%", each
 *         present only when its limit is set.
 */

struct sp_strv *cgroup_limits_systemd_properties(const struct cgroup_limits *self)
{
	const char *names[] = { "MemoryMax", "MemorySwapMax", "TasksMax" };
	const sp_val *values[] = { self->memory_max_bytes, self->memory_swap_max_bytes,
				   self->tasks_max };
	struct sp_strv *properties = sp_strv_new();
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (values[i])
			sp_strv_push(properties, sp_fmt("%s=%lld", names[i],
							(long long)spv_as_int(values[i], 0)));
	}

	if (self->cpu_quota_percent)
		sp_strv_push(properties, sp_fmt("CPUQuota=%lld%%",
						(long long)spv_as_int(self->cpu_quota_percent, 0)));

	return properties;
}

/**
 * @brief The production contract: 6 GiB of memory, no swap, 256 tasks, 800% CPU.
 *
 * Swap is pinned to zero on purpose: a memory cap a workload can escape into
 * swap is not a cap. The values are relative to the host they were chosen on.
 *
 * @return The shared default limits; do not modify.
 */

const struct cgroup_limits *resource_control_default_cgroup_limits(void)
{
	static struct cgroup_limits *limits;

	if (!limits)
		limits = cgroup_limits_new(spv_int(6LL * 1024 * 1024 * 1024), spv_int(0),
					   spv_int(256), spv_int(800));

	return limits;
}

/**
 * @brief Creates a scope runner whose availability is still unknown.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The runner.
 */

struct systemd_scope_runner *systemd_scope_runner_new(const struct systemd_scope_runner_opts *opts)
{
	struct systemd_scope_runner *self = SP_NEW(struct systemd_scope_runner);
	static const struct systemd_scope_runner_opts defaults = {};

	if (!opts)
		opts = &defaults;

	self->systemd_run_binary = opts->systemd_run_binary ? opts->systemd_run_binary
							    : "/usr/bin/systemd-run";
	self->systemctl_binary = opts->systemctl_binary ? opts->systemctl_binary
							: "/usr/bin/systemctl";
	self->terminate_timeout_seconds = opts->terminate_timeout_seconds
						  ? opts->terminate_timeout_seconds : 5.0;
	self->runtime_dir = opts->runtime_dir ? sp_path_pure(opts->runtime_dir) : NULL;
	self->availability = CGROUP_AVAILABILITY_UNKNOWN;

	return self;
}

/**
 * @brief Generates a unique unit name, never built from caller data.
 *
 * @return "spear-tool-<32 random hex digits>.scope".
 */

char *systemd_scope_runner_unit_name(void)
{
	return sp_fmt("%s%s.scope", SYSTEMD_SCOPE_RUNNER_UNIT_PREFIX, sp_uuid4_hex());
}

/**
 * @brief The runtime directory of the user's systemd manager.
 *
 * @param self  The runner.
 * @return The forced directory, else XDG_RUNTIME_DIR when set and not empty,
 *         else "/run/user/<uid>".
 */

const char *systemd_scope_runner_runtime_dir(const struct systemd_scope_runner *self)
{
	const char *configured;

	if (self->runtime_dir)
		return self->runtime_dir;

	configured = sp_env_get("XDG_RUNTIME_DIR", NULL);

	if (!sp_empty(configured))
		return sp_path_pure(configured);

	return sp_fmt("/run/user/%lld", (long long)sp_os_getuid());
}

/**
 * @brief Minimal environment letting systemd-run reach the user manager.
 *
 * This is the supervisor's environment, never the sandboxed command's:
 * Bubblewrap's --clearenv remains the boundary.
 *
 * @param self  The runner.
 * @return Map with the single key "XDG_RUNTIME_DIR" (values are `const char *`).
 */

struct sp_map *systemd_scope_runner_supervisor_env(const struct systemd_scope_runner *self)
{
	struct sp_map *env = sp_map_new();

	sp_map_set(env, "XDG_RUNTIME_DIR", (void *)systemd_scope_runner_runtime_dir(self));

	return env;
}

/**
 * @brief Controllers delegated to this user's systemd manager, from /proc.
 *
 * Any failure to read the cgroup files gives an empty set, which makes an
 * active contract fail rather than run unconfined.
 *
 * @return The controller names; empty when none can be found.
 */

static struct sp_set *delegated_controllers(void)
{
	struct sp_set *controllers = sp_set_new();
	struct sp_strv *fields, *parts, *words;
	const char *relative;
	char *text, *target, *path;
	ssize_t index, i;

	text = sp_fs_read_text("/proc/self/cgroup");

	if (!text) {
		sp_err_clear();

		return controllers;
	}

	fields = sp_split(sp_strip(text), ":");
	relative = fields->items[fields->len - 1];
	target = sp_fmt("user@%lld.service", (long long)sp_os_getuid());
	parts = sp_split(sp_strip_chars(relative, "/"), "/");
	index = sp_strv_index(parts, target);

	if (index < 0)
		return controllers;

	path = (char*)"/sys/fs/cgroup";

	for (i = 0; i <= index; i++)
		path = sp_path_div(path, parts->items[i], NULL);

	text = sp_fs_read_text(sp_path_div(path, "cgroup.controllers", NULL));

	if (!text) {
		sp_err_clear();

		return controllers;
	}

	words = sp_split(text, NULL);

	for (i = 0; i < (ssize_t)words->len; i++)
		sp_set_add(controllers, words->items[i]);

	return controllers;
}

/**
 * @brief Tells whether a helper program cannot be run.
 *
 * @param binary  Path with a slash, or a name searched in PATH.
 * @return true when the file is missing, not a regular file or not executable.
 */

static bool binary_missing(const char *binary)
{
	if (strchr(binary, '/'))
		return !sp_fs_is_file(binary) || !sp_fs_access(binary, X_OK);

	return !sp_fs_which(binary, NULL);
}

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
							  const struct cgroup_limits *limits)
{
	const char *runtime_dir;
	struct sp_stat bus;
	struct sp_set *missing;

	if (!cgroup_limits_active(limits))
		return NULL;

	/*
	 * Delegation, not degradation: inside a container the limits are
	 * enforced one level up by the runtime that owns the cgroup, and the
	 * launcher that passes them says so through SPEAR_RESOURCE_CONTROL.
	 */

	if (systemd_scope_runner_delegated()) {
		self->availability = CGROUP_AVAILABILITY_DELEGATED;

		return NULL;
	}

	if (binary_missing(self->systemd_run_binary)) {
		self->availability = CGROUP_AVAILABILITY_SYSTEMD_RUN_ABSENT;

		return tool_result_new("failed",
				       "resource control unavailable: systemd-run is absent");
	}

	if (binary_missing(self->systemctl_binary)) {
		self->availability = CGROUP_AVAILABILITY_SYSTEMCTL_ABSENT;

		return tool_result_new("failed",
				       "resource control unavailable: systemctl is absent");
	}

	runtime_dir = systemd_scope_runner_runtime_dir(self);

	if (!sp_fs_is_dir(runtime_dir)) {
		self->availability = CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE;

		return tool_result_new("failed",
				       "resource control unavailable: XDG_RUNTIME_DIR is invalid");
	}

	/*
	 * Existence and type only: the socket is never connected to, and
	 * enabling linger is an administrator decision.
	 */

	if (sp_fs_stat(sp_path_div(runtime_dir, "bus", NULL), &bus) < 0) {
		sp_err_clear();
		self->availability = CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE;

		return tool_result_new("failed",
				       "resource control unavailable: user bus is absent");
	}

	if (!S_ISSOCK(bus.mode)) {
		self->availability = CGROUP_AVAILABILITY_USER_BUS_UNAVAILABLE;

		return tool_result_new("failed",
				       "resource control unavailable: user bus is not a socket");
	}

	missing = sp_set_difference(cgroup_limits_required_controllers(limits),
				    delegated_controllers());

	if (sp_set_len(missing)) {
		self->availability = CGROUP_AVAILABILITY_CONTROLLERS_UNAVAILABLE;

		return tool_result_new("failed",
				       sp_fmt("resource control unavailable: cgroup controllers "
					      "not delegated: %s",
					      sp_join(", ", sp_set_sorted(missing))));
	}

	self->availability = CGROUP_AVAILABILITY_AVAILABLE;

	return NULL;
}

/**
 * @brief Tells whether an outer runtime owns the cgroup.
 *
 * @return true when SPEAR_RESOURCE_CONTROL is exactly "delegated".
 */

bool systemd_scope_runner_delegated(void)
{
	const char *value = sp_env_get("SPEAR_RESOURCE_CONTROL", NULL);

	return value && sp_streq(value, "delegated");
}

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
					  const struct cgroup_limits *limits, const char *unit)
{
	struct sp_strv *wrapped, *properties;
	size_t i;

	if (!argv || !argv->len)
		return static_cast<struct sp_strv*>(sp_raise(&ValueError, "scoped argv is empty"));

	/*
	 * Delegated: the cgroup belongs to an outer runtime and there is no
	 * systemd here to make a scope with, as availability_for() allows.
	 */

	if (!cgroup_limits_active(limits) || systemd_scope_runner_delegated())
		return sp_strv_copy(argv);

	wrapped = sp_strv_of(self->systemd_run_binary, "--user", "--scope", "--quiet", "--collect",
			     sp_fmt("--unit=%s", unit), NULL);
	properties = cgroup_limits_systemd_properties(limits);

	for (i = 0; i < properties->len; i++) {
		sp_strv_push(wrapped, "-p");
		sp_strv_push(wrapped, properties->items[i]);
	}

	sp_strv_push(wrapped, "--");
	sp_strv_extend(wrapped, argv);

	return wrapped;
}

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

bool systemd_scope_runner_terminate(const struct systemd_scope_runner *self, const char *unit)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *completed;

	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;

	/* Never unbounded, even for a timeout configured as zero. */

	opts.timeout = self->terminate_timeout_seconds > 0 ? self->terminate_timeout_seconds : 1e-6;
	completed = sp_proc_run(sp_strv_of(self->systemctl_binary, "--user", "kill",
					   "--kill-whom=all", "--signal=KILL", unit, NULL),
				&opts);

	if (!completed) {
		sp_err_clear();

		return false;
	}

	if (completed->timed_out)
		return false;

	return completed->returncode == 0;
}
