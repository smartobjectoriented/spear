/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The command runner and the audit log of SPEARKA tool execution.
 *
 * ToolRuntimeCommandRunner runs an authorized argv as a direct child of
 * SPEARKA, in the workspace; AuditLogger records every mutating tool attempt.
 * Isolation and privileges are the container's: the runner confines nothing.
 */

#ifndef HARNESS_EXECUTION_TOOL_RUNTIME_H
#define HARNESS_EXECUTION_TOOL_RUNTIME_H

#include <common/sp.h>

#include <client/harness/execution/workspace.h>
#include <client/harness/tool_primitives.h>

class AuditLogger;
class CancellationToken;
class ToolResult;
class ToolRuntimeCommandRunner;

/**
 * @brief Execution boundary: every command runs as an argv, never through a
 *        host shell, in a process group of its own.
 *
 * The command inherits SPEARKA's environment (PATH with its toolchains, the ssh
 * agent, HOME), with TMPDIR set to the session's scratch. The timeout and the
 * output bound may be changed between two runs.
 */

class ToolRuntimeCommandRunner {
public:
	int64_t timeout_seconds;  /**< Wall timeout of a command; default 45. */
	int64_t max_output_chars; /**< Kept per stream; default 10000. */

	/**
	 * @brief Creates a command runner.
	 *
	 * @param opts  Overrides; NULL for the defaults.
	 * @return The runner.
	 */

	static ToolRuntimeCommandRunner *create(const struct tool_runtime_command_runner_opts *opts);

	/**
	 * @brief Runs a pre-classified argv in the workspace's primary root.
	 *
	 * On timeout or cancellation the whole process group is stopped, SIGTERM
	 * then SIGKILL, with bounded waits only.
	 *
	 * @param workspace     Workspace the command runs in; NULL for the
	 *                      current directory.
	 * @param argv          Command, already classified and authorized.
	 * @param cancellation  Token polled before and during the run; NULL for none.
	 * @return The result: "ok", "failed", "timeout" or "cancelled", with the
	 *         decoded and bounded output; NULL with a pending error on failure.
	 * @exception ValueError when `argv` is empty.
	 */

	ToolResult *run(const Workspace *workspace, const Strv *argv,
			CancellationToken *cancellation);
};

/**
 * @brief Optional arguments of ToolRuntimeCommandRunner::create().
 *
 * A zero member keeps its default; set the field of the returned runner to
 * force a literal zero.
 */

struct tool_runtime_command_runner_opts {
	int64_t timeout_seconds;
	int64_t max_output_chars;
};

/**
 * @brief Tells whether SPEARKA runs in a container, where commands are confined
 *        by the container runtime.
 *
 * @return true when /.dockerenv or /run/.containerenv exists.
 */

bool tool_runtime_in_container(void);

/**
 * @brief The environment a command runs in.
 *
 * SPEARKA's own, with TMPDIR set to the session's scratch, git's
 * non-interactive defaults (GIT_TERMINAL_PROMPT=0, GIT_EDITOR=true,
 * GIT_PAGER=cat, PAGER=cat) where unset, and, when a GitLab token is
 * configured, a credential helper for the GitLab host that reads the token
 * when git asks.
 *
 * @return The "KEY=VALUE" list a spawn takes.
 */

Strv *tool_runtime_command_env(void);

/**
 * @brief Append-only, metadata-only audit records for mutating tool attempts.
 */

class AuditLogger {
public:
	const char *log_path; /**< JSON Lines file; its directory is created on first write. */

	/**
	 * @brief Creates an audit logger; nothing is opened or created yet.
	 *
	 * @param log_path  File the records are appended to.
	 * @return The logger.
	 */

	static AuditLogger *create(const char *log_path);

	/**
	 * @brief Records an attempted mutation without content, output or environment.
	 *
	 * One JSON object per line, keys sorted, non-ASCII text kept as it is. Paths
	 * are written relative to the workspace, or as "[rejected path]" when the
	 * workspace refuses them. A command is reduced to its program name and its
	 * argument count, after secret assignments and leading variable assignments
	 * are removed; the summary is cut to 500 characters.
	 *
	 * @param action     Name of the attempted action.
	 * @param mode       Execution mode in force.
	 * @param workspace  Workspace the paths are labelled against.
	 * @param approved   Bool, or NULL when no approval was asked.
	 * @param result     Outcome of the attempt.
	 * @param opts       Further metadata; NULL for none.
	 * @return 0, or -1 with a pending error.
	 * @exception OSError when the log directory or file cannot be written.
	 */

	int record_mutation(const char *action, enum execution_mode mode,
			    const Workspace *workspace, sp_val *approved,
			    const ToolResult *result,
			    const struct audit_logger_record_mutation_opts *opts) const;
};

/**
 * @brief Optional arguments of AuditLogger::record_mutation().
 */

struct audit_logger_record_mutation_opts {
	const Strv *paths;                /**< Paths touched; default none. */
	const char *command;                        /**< Command line, summarised; default NULL. */
	const Set *required_capabilities; /**< Capability values; default none. */
	const Set *granted_capabilities;  /**< Capability values; default none. */
};

#endif
