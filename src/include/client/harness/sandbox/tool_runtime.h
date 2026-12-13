/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The command runner and the audit log of SPEAR tool execution.
 *
 * struct tool_runtime_command_runner is the execution boundary that ties a
 * workspace, the sandbox and the resource limits together; struct
 * audit_logger records every mutating tool attempt. Policy, workspace,
 * sandbox and resource control live in their own modules.
 */

#ifndef HARNESS_SANDBOX_TOOL_RUNTIME_H
#define HARNESS_SANDBOX_TOOL_RUNTIME_H

#include <common/sp.h>

#include <client/harness/sandbox/resource_control.h>
#include <client/harness/sandbox/sandbox.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>

struct cancellation_token;
struct tool_result;

/**
 * @brief Execution boundary: every command goes through the sandbox, as an
 *        argv and never through a host shell.
 *
 * The resource contracts belong here, in the execution layer, and never to
 * the chat layer. The last three fields cache the network preflight for one
 * sandbox and one workspace.
 */

struct tool_runtime_command_runner {
	int64_t timeout_seconds;                              /**< Default 45. */
	int64_t max_output_chars;                             /**< Default 10000. */
	struct bubblewrap_sandbox *sandbox;                   /**< NULL: nothing can run. */
	const struct resource_limits *resource_limits;        /**< Passed to each run. */
	const struct cgroup_limits *cgroup_limits;            /**< Passed to each run. */
	struct tool_result *network_preflight;                /**< Cached result, or NULL. */
	struct bubblewrap_sandbox *network_preflight_sandbox; /**< Sandbox it was run with. */
	const char *network_preflight_workspace;              /**< Canonical root it was run in. */
};

/**
 * @brief Optional arguments of tool_runtime_command_runner_new().
 *
 * A NULL or zero member keeps its default; set the field of the returned
 * runner to force a literal zero or to run without a contract.
 */

struct tool_runtime_command_runner_opts {
	int64_t timeout_seconds;
	int64_t max_output_chars;
	struct bubblewrap_sandbox *sandbox;            /**< Default: none. */
	const struct resource_limits *resource_limits; /**< Default: the module's default limits. */
	const struct cgroup_limits *cgroup_limits;     /**< Default: the production contract. */
};

/**
 * @brief Creates a command runner.
 *
 * @param opts  Overrides; NULL for the defaults.
 * @return The runner.
 */

struct tool_runtime_command_runner *
tool_runtime_command_runner_new(const struct tool_runtime_command_runner_opts *opts);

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
					   const struct execution_profile *profile);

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
					  struct cancellation_token *cancellation);

/**
 * @brief Append-only, metadata-only audit records for mutating tool attempts.
 */

struct audit_logger {
	const char *log_path; /**< JSON Lines file; its directory is created on first write. */
};

/**
 * @brief Creates an audit logger; nothing is opened or created yet.
 *
 * @param log_path  File the records are appended to.
 * @return The logger.
 */

struct audit_logger *audit_logger_new(const char *log_path);

/**
 * @brief Optional arguments of audit_logger_record_mutation().
 */

struct audit_logger_record_mutation_opts {
	const struct sp_strv *paths;                /**< Paths touched; default none. */
	const char *command;                        /**< Command line, summarised; default NULL. */
	sp_val *sandboxed;                          /**< Bool, or NULL when not applicable. */
	const struct sp_set *required_capabilities; /**< Capability values; default none. */
	const struct sp_set *granted_capabilities;  /**< Capability values; default none. */
	const sp_val *execution_profile;            /**< Dict of bools, or NULL. */
};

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
				 const struct audit_logger_record_mutation_opts *opts);

#endif
