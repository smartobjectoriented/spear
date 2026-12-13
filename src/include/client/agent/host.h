/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the agent core needs from the outside, and nothing more.
 *
 * The core decides which tool to call and shapes what the model reads. It does
 * not decide whether a call is allowed, where a path may resolve, how a write
 * is authorised or audited, or how a command is sandboxed: those belong to the
 * host, which SPEAR implements with its control plane. The core runs against
 * any host that fills struct host, a test fake included, and never depends on
 * SPEAR's chat client.
 */

#ifndef AGENT_HOST_H
#define AGENT_HOST_H

#include <common/sp.h>

struct host;

/**
 * @brief One command as the sandbox ran it.
 *
 * Immutable once built.
 */

struct command_outcome {
	/**
	 * "ok" (ran, any exit code), "denied" (refused before running),
	 * "cancelled" (interrupted) or "error" (the boundary failed).
	 */

	const char *status;
	const char *output;  /**< What the command printed; "" by default. */
	sp_val *exit_code;   /**< An int, or NULL when the command has none. */
	const char *summary; /**< The reason of a refusal or a failure; "" by default. */
};

/**
 * @brief Builds a command outcome.
 *
 * @param status     One of the four statuses of struct command_outcome.
 * @param output     Output of the command; NULL reads as "".
 * @param exit_code  An int value, or NULL for none.
 * @param summary    Short reason; NULL reads as "".
 * @return The outcome.
 */

struct command_outcome *command_outcome_new(const char *status, const char *output,
					    sp_val *exit_code, const char *summary);

/**
 * @brief What the host is told after every call, for audit and evidence.
 */

struct tool_record {
	const char *call_id;           /**< Identifier of the call in the model's message. */
	const char *name;              /**< Tool name. */
	sp_val *arguments;             /**< Dict of the call's arguments. */
	const char *result;            /**< Exactly what the model reads. */
	bool ok;                       /**< The tool's own verdict. */
	bool refused;                  /**< The host refused it before it ran. */
	struct sp_strv *changed_paths; /**< Absolute paths written or deleted; never NULL. */
	struct sp_strv *read_paths;    /**< Absolute paths read; never NULL. */
	const char *command;           /**< Shell command of a terminal call, else NULL. */
	sp_val *exit_code;             /**< An int, or NULL when nothing exited. */
	bool timed_out;                /**< The call ran out of time. */
	sp_val *metadata;              /**< Dict of free-form facts; never NULL. */
};

/**
 * @brief Builds a record with its required fields.
 *
 * The other fields start as: not refused, no changed or read path, no
 * command, no exit code, not timed out, empty metadata. Set them directly.
 *
 * @param call_id    Identifier of the call.
 * @param name       Tool name.
 * @param arguments  Dict of arguments, kept by reference.
 * @param result     What the model reads.
 * @param ok         The tool's own verdict.
 * @return The record.
 */

struct tool_record *tool_record_new(const char *call_id, const char *name, sp_val *arguments,
				    const char *result, bool ok);

/**
 * @brief The control plane the coding core calls.
 *
 * An implementation allocates one, points self at its own object and fills
 * the members. Every function receives self as its first argument; callers
 * go through the host_*() functions below, which pass it.
 *
 * A function may leave an error pending. Where NULL is also a valid answer
 * (authorize, write_file, delete_file), the caller tests sp_err().
 *
 * web and execute_tool are optional and may be NULL; every other function
 * is required.
 */

struct host {
	void *self; /**< The implementation's object, handed back to every function. */

	const char *workspace_root; /**< Directory relative paths and commands start from. */

	/**
	 * Locale the host's commands run under (LC_ALL), which orders directory
	 * listings the way the model's own `ls` would. NULL leaves the core's
	 * process environment in charge.
	 */

	const char *collation_locale;

	/**
	 * Decides whether a call may run. May rewrite arguments in place.
	 * Returns NULL to allow the call, or the short refusal the model reads.
	 */

	const char *(*authorize)(void *self, const char *name, sp_val *arguments);

	/**
	 * Resolves a path inside the read boundary. Returns the absolute path
	 * with *refusal NULL, or NULL with *refusal set.
	 */

	const char *(*resolve_read)(void *self, const char *path, const char **refusal);

	/** The same inside the write boundary. */

	const char *(*resolve_write)(void *self, const char *path, const char **refusal);

	/**
	 * The same for a directory a command may start in. The directory need
	 * not exist: entering it is the command's own first step, and its
	 * failure the command's result.
	 */

	const char *(*resolve_workdir)(void *self, const char *path, const char **refusal);

	/**
	 * Writes content after every policy check; action names the tool that
	 * asks ("patch", "write_file"). Returns NULL on success, else the reason.
	 */

	const char *(*write_file)(void *self, const char *path, const char *content,
				  const char *action);

	/** Deletes after every policy check. Returns NULL on success, else the reason. */

	const char *(*delete_file)(void *self, const char *path, const char *reason);

	/**
	 * Authorises command and runs script, which wraps it, sandboxed.
	 * timeout is in seconds, output_chars caps the output kept.
	 */

	struct command_outcome *(*run_command)(void *self, const char *command,
					       const char *script, int64_t timeout,
					       int64_t output_chars);

	/**
	 * Optional. Reads public web evidence for "search_internet" or
	 * "fetch_url" and never writes files. Returns the text and sets
	 * *status ("ok", "cached", "denied", "timeout", "failed", ...).
	 */

	const char *(*web)(void *self, const char *name, sp_val *arguments, const char **status);

	/** Audit and evidence for one completed call. */

	void (*after_tool)(void *self, struct tool_record *record);

	/**
	 * Optional, prepared but not yet active. A host that sets it owns the
	 * whole call (authorisation, execution and the record), and
	 * dispatch_execute() delegates to it instead of running the
	 * authorise-then-handler path. Returns what the model reads and sets
	 * *record. A host that leaves it NULL keeps the legacy path.
	 */

	const char *(*execute_tool)(void *self, struct host *host, sp_val *state,
				    const char *call_id, const char *name, sp_val *arguments,
				    const struct sp_strv *available, struct tool_record **record);
};

/**
 * @brief Asks the host whether a call may run.
 *
 * @param host       Control plane.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments; the host may rewrite it.
 * @return NULL to allow the call, or the short refusal the model reads.
 *         NULL is also returned with an error pending: test sp_err().
 */

const char *host_authorize(struct host *host, const char *name, sp_val *arguments);

/**
 * @brief Resolves a path the model wants to read.
 *
 * @param host     Control plane.
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the read boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_read(struct host *host, const char *path, const char **refusal);

/**
 * @brief Resolves a path the model wants to write or delete.
 *
 * @param host     Control plane.
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the write boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_write(struct host *host, const char *path, const char **refusal);

/**
 * @brief Resolves a directory a command may start in.
 *
 * @param host     Control plane.
 * @param path     Absolute, normalised directory; it need not exist.
 * @param refusal  Receives NULL, or the refusal.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_workdir(struct host *host, const char *path, const char **refusal);

/**
 * @brief Writes a file through the host's policy checks.
 *
 * @param host     Control plane.
 * @param path     Resolved absolute path.
 * @param content  Whole new content.
 * @param action   Tool that asks: "patch" or "write_file".
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending: test sp_err().
 */

const char *host_write_file(struct host *host, const char *path, const char *content,
			    const char *action);

/**
 * @brief Deletes a file through the host's policy checks.
 *
 * @param host    Control plane.
 * @param path    Resolved absolute path.
 * @param reason  Why the model deletes it; may be "".
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending: test sp_err().
 */

const char *host_delete_file(struct host *host, const char *path, const char *reason);

/**
 * @brief Authorises a command and runs the script that wraps it, sandboxed.
 *
 * @param host          Control plane.
 * @param command       Command as the model wrote it.
 * @param script        Shell script that runs it in the carried-over session.
 * @param timeout       Limit of the whole run, in seconds.
 * @param output_chars  Cap on the output kept.
 * @return The outcome; NULL with an error pending.
 */

struct command_outcome *host_run_command(struct host *host, const char *command,
					 const char *script, int64_t timeout,
					 int64_t output_chars);

/**
 * @brief Reads public web evidence.
 *
 * Only for a host whose web member is set.
 *
 * @param host       Control plane.
 * @param name       "search_internet" or "fetch_url".
 * @param arguments  Dict of the call's arguments.
 * @param status     Receives the status of the operation.
 * @return The text the model reads; NULL with an error pending.
 */

const char *host_web(struct host *host, const char *name, sp_val *arguments,
		     const char **status);

/**
 * @brief Tells the host what one completed call did.
 *
 * May leave an error pending: test sp_err().
 *
 * @param host    Control plane.
 * @param record  Record of the call.
 */

void host_after_tool(struct host *host, struct tool_record *record);

/**
 * @brief Hands one whole call to a host that executes tools itself.
 *
 * Only for a host whose execute_tool member is set.
 *
 * @param host       Control plane.
 * @param state      The turn's tool state (tools_new_state()).
 * @param call_id    Identifier of the call.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 * @param available  Names of the tools offered this turn.
 * @param record     Receives the record of the call.
 * @return What the model reads; NULL with an error pending.
 */

const char *host_execute_tool(struct host *host, sp_val *state, const char *call_id,
			      const char *name, sp_val *arguments,
			      const struct sp_strv *available, struct tool_record **record);

#endif
