/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The command runner and the audit log of SPEAR tool execution.
 *
 * struct tool_runtime_command_runner is the execution boundary that ties a
 * workspace, the sandbox and the resource limits together; struct
 * audit_logger records every mutating tool attempt. Policy, workspace,
 * sandbox and resource control live in their own modules.
 */

#include <client/harness/sandbox/tool_runtime.h>

#include <time.h>

#include <client/runtime/cancellation.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

/**
 * @brief Creates a command runner.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The runner.
 */

struct tool_runtime_command_runner *
tool_runtime_command_runner_new(const struct tool_runtime_command_runner_opts *opts)
{
	struct tool_runtime_command_runner *self = SP_NEW(struct tool_runtime_command_runner);
	static const struct tool_runtime_command_runner_opts defaults = {};

	if (!opts)
		opts = &defaults;

	self->timeout_seconds = opts->timeout_seconds ? opts->timeout_seconds : 45;
	self->max_output_chars = opts->max_output_chars ? opts->max_output_chars : 10000;
	self->sandbox = opts->sandbox;
	self->resource_limits = opts->resource_limits ? opts->resource_limits
						      : resource_control_default_resource_limits();

	/* Resource contracts belong to the execution layer, never to the chat layer. */

	self->cgroup_limits = opts->cgroup_limits ? opts->cgroup_limits
						  : resource_control_default_cgroup_limits();
	self->network_preflight = NULL;
	self->network_preflight_sandbox = NULL;
	self->network_preflight_workspace = NULL;

	return self;
}

/**
 * @brief Tells whether the sandbox can run a command under this profile.
 *
 * Without network the sandbox's own preflight is used, once. With network
 * the complete network path is exercised once per sandbox and workspace and
 * the result, success or failure, is retained.
 *
 * @param self       The runner.
 * @param workspace  Workspace the command will run in.
 * @param profile    Execution contract; NULL for none.
 * @return An "ok" result when the command may run, a "failed" one otherwise;
 *         NULL with a pending error on failure.
 * @exception OSError when the workspace root no longer resolves.
 */

struct tool_result *
tool_runtime_command_runner_ensure_sandbox(struct tool_runtime_command_runner *self,
					   const struct workspace *workspace,
					   const struct execution_profile *profile)
{
	char *canonical_workspace;

	if (!self->sandbox)
		return tool_result_new("failed", "bubblewrap sandbox unavailable");

	if (profile && profile->network) {
		if (self->sandbox->network_containment_failed)
			return tool_result_new("failed", "slirp4netns network backend "
							 "unavailable: containment failure");

		canonical_workspace = sp_path_resolve(workspace->root, true);

		if (!canonical_workspace)
			return NULL;

		if (self->network_preflight_sandbox != self->sandbox ||
		    !self->network_preflight_workspace ||
		    !sp_streq(self->network_preflight_workspace, canonical_workspace)) {
			self->network_preflight = NULL;
			self->network_preflight_sandbox = self->sandbox;
			self->network_preflight_workspace = canonical_workspace;
		}

		if (!self->network_preflight)
			self->network_preflight =
				bubblewrap_sandbox_preflight_network(self->sandbox, workspace);

		return self->network_preflight;
	}

	return bubblewrap_sandbox_ensure_available(self->sandbox, workspace);
}

/**
 * @brief Executes a pre-classified argv through the configured sandbox.
 *
 * A profile with network selects the slirp4netns backend; the runner's
 * resource and cgroup limits apply in both cases.
 *
 * @param self          The runner.
 * @param workspace     Workspace the command runs in.
 * @param argv          Command, already classified and authorized.
 * @param profile       Execution contract; NULL for the legacy read/write
 *                      bind without network.
 * @param availability  Result of a previous ensure_sandbox for the same
 *                      profile, to avoid a second check; NULL to check here.
 * @param cancellation  Token polled before and during the run; NULL for none.
 * @return The command's result, the failed availability, or a "cancelled"
 *         result; NULL with a pending error on failure.
 * @exception OSError when the workspace root no longer resolves.
 */

struct tool_result *
tool_runtime_command_runner_run_sandboxed(struct tool_runtime_command_runner *self,
					  const struct workspace *workspace,
					  const struct sp_strv *argv,
					  const struct execution_profile *profile,
					  struct tool_result *availability,
					  struct cancellation_token *cancellation)
{
	struct bubblewrap_sandbox_run_opts opts = { 0 };
	enum network_backend backend = NETWORK_BACKEND_CLOSED;

	if (cancellation && cancellation_token_is_cancelled(cancellation))
		return tool_result_new("cancelled", "command cancelled before execution");

	if (!availability)
		availability = tool_runtime_command_runner_ensure_sandbox(self, workspace, profile);

	if (!availability)
		return NULL;

	if (!tool_result_ok(availability))
		return availability;

	if (!self->sandbox)
		return static_cast<struct tool_result*>(sp_raise(&AssertionError, "%s", ""));

	if (profile && profile->network)
		backend = NETWORK_BACKEND_SLIRP4NETNS;

	opts.resource_limits = self->resource_limits;
	opts.cgroup_limits = self->cgroup_limits;
	opts.cancellation = cancellation;

	return bubblewrap_sandbox_run(self->sandbox, workspace, argv, profile, backend, &opts);
}

/**
 * @brief Creates an audit logger; nothing is opened or created yet.
 *
 * @param log_path  File the records are appended to.
 * @return The logger.
 */

struct audit_logger *audit_logger_new(const char *log_path)
{
	struct audit_logger *self = SP_NEW(struct audit_logger);

	self->log_path = sp_path_pure(log_path);

	return self;
}

/**
 * @brief Reduces a command line to its program name and argument count.
 *
 * Secret assignments are redacted first, and leading KEY=value assignments
 * dropped, so that no environment value reaches the audit metadata.
 *
 * @param command  Command line; NULL or "" for none.
 * @return "<program> (<n> args)", "[complex command]" when the line does not
 *         split, or NULL when there is no command; NULL with a pending error
 *         on failure.
 */

static char *command_summary(const char *command)
{
	struct sp_strv *argv;
	char *redacted;
	size_t first = 0;

	if (sp_empty(command))
		return NULL;

	redacted = sp_re_sub_p("(?i)\\b(api[_-]?key|token|password|secret)\\s*=\\s*[^\\s]+", 0,
			       "\\1=[REDACTED]", command, 0);

	if (!redacted)
		return NULL;

	argv = sp_shlex_split(redacted);

	if (!argv) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return (char*)"[complex command]";
	}

	while (first < argv->len &&
	       sp_re_match_p("^[A-Za-z_][A-Za-z0-9_]*=", 0, argv->items[first]))
		first++;

	if (first == argv->len)
		return NULL;

	return sp_fmt("%s (%lld args)", sp_path_name(argv->items[first]),
		      (long long)(argv->len - first - 1));
}

/**
 * @brief The current time in UTC, in ISO 8601 with its offset.
 *
 * Microseconds are written only when they are not zero.
 *
 * @return "YYYY-MM-DDTHH:MM:SS[.ffffff]+00:00".
 */

static char *utc_now_iso(void)
{
	struct timespec ts;
	struct tm tm;
	char date[32];
	long micro;

	clock_gettime(CLOCK_REALTIME, &ts);
	gmtime_r(&ts.tv_sec, &tm);
	strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm);
	micro = ts.tv_nsec / 1000;

	if (micro)
		return sp_fmt("%s.%06ld+00:00", date, micro);

	return sp_fmt("%s+00:00", date);
}

/**
 * @brief The sorted values of a capability set, as a JSON list.
 *
 * @param capabilities  Capability values; NULL for none.
 * @return The list.
 */

static sp_val *sorted_capabilities(const struct sp_set *capabilities)
{
	return spv_from_strv(capabilities ? sp_set_sorted(capabilities) : sp_strv_new());
}

/**
 * @brief Records an attempted mutation without content, output or environment.
 *
 * One JSON object per line, keys sorted, non-ASCII text kept as it is. Paths
 * are written relative to the workspace, or as "[rejected path]" when the
 * workspace refuses them. A command is reduced to its program name and its
 * argument count, after secret assignments and leading variable assignments
 * are removed; the summary is cut to 500 characters.
 *
 * @param self       The logger.
 * @param action     Name of the attempted action.
 * @param mode       Execution mode in force.
 * @param workspace  Workspace the paths are labelled against.
 * @param approved   Bool, or NULL when no approval was asked.
 * @param result     Outcome of the attempt.
 * @param opts       Further metadata; NULL for none.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the log directory or file cannot be written.
 */

int audit_logger_record_mutation(const struct audit_logger *self, const char *action,
				 enum execution_mode mode, const struct workspace *workspace,
				 sp_val *approved, const struct tool_result *result,
				 const struct audit_logger_record_mutation_opts *opts)
{
	static const struct audit_logger_record_mutation_opts defaults = {};
	sp_val *relative_paths = spv_list();
	sp_val *record, *required, *granted, *profile = NULL;
	char *summary, *line;
	size_t i;

	if (!opts)
		opts = &defaults;

	for (i = 0; opts->paths && i < opts->paths->len; i++) {
		char *label = workspace_relative(workspace, opts->paths->items[i]);

		if (!label) {
			if (!sp_err_is(&PathPolicyError))
				return -1;

			sp_err_clear();
			label = (char*)"[rejected path]";
		}

		spv_append(relative_paths, spv_str(label));
	}

	summary = command_summary(opts->command);

	if (!summary && sp_err())
		return -1;

	if (opts->execution_profile && spv_len(opts->execution_profile))
		profile = spv_copy(opts->execution_profile);

	required = sorted_capabilities(opts->required_capabilities);
	granted = sorted_capabilities(opts->granted_capabilities);
	record = spv_dict_of("ts", spv_str(utc_now_iso()),
			     "action", spv_str(action),
			     "mode", spv_str(execution_mode_str(mode)),
			     "workspace", spv_str("."),
			     "paths", relative_paths,
			     "command", summary ? spv_str(summary) : NULL,
			     "approved", approved,
			     "status", spv_str(result->status),
			     "summary", spv_str(sp_cpslice(result->summary, 0, 500)),
			     "sandboxed", opts->sandboxed,
			     "required_capabilities", required,
			     "granted_capabilities", granted,
			     "execution_profile", profile,
			     NULL);

	if (sp_fs_mkdir(sp_path_parent(self->log_path), 0777, true, true) < 0)
		return -1;

	line = sp_json_dumps_ex(record, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	if (!line)
		return -1;

	return sp_fs_append_text(self->log_path, sp_cat(line, "\n", NULL));
}
