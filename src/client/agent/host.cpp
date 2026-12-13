/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the agent core needs from the outside: the records it exchanges with
 * its host, and the calls through the host's function table.
 */

#include <client/agent/host.h>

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
					    sp_val *exit_code, const char *summary)
{
	struct command_outcome *self = SP_NEW(struct command_outcome);

	self->status = status;
	self->output = output ? output : "";
	self->exit_code = exit_code;
	self->summary = summary ? summary : "";

	return self;
}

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
				    const char *result, bool ok)
{
	struct tool_record *self = SP_NEW(struct tool_record);

	self->call_id = call_id;
	self->name = name;
	self->arguments = arguments;
	self->result = result;
	self->ok = ok;
	self->refused = false;
	self->changed_paths = sp_strv_new();
	self->read_paths = sp_strv_new();
	self->command = NULL;
	self->exit_code = NULL;
	self->timed_out = false;
	self->metadata = spv_dict();

	return self;
}

/**
 * @brief Asks the host whether a call may run.
 *
 * @param host       Control plane.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments; the host may rewrite it.
 * @return NULL to allow the call, or the short refusal the model reads.
 *         NULL is also returned with an error pending: test sp_err().
 */

const char *host_authorize(struct host *host, const char *name, sp_val *arguments)
{
	return host->authorize(host->self, name, arguments);
}

/**
 * @brief Resolves a path the model wants to read.
 *
 * @param host     Control plane.
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the read boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_read(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_read(host->self, path, refusal);
}

/**
 * @brief Resolves a path the model wants to write or delete.
 *
 * @param host     Control plane.
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the write boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_write(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_write(host->self, path, refusal);
}

/**
 * @brief Resolves a directory a command may start in.
 *
 * @param host     Control plane.
 * @param path     Absolute, normalised directory; it need not exist.
 * @param refusal  Receives NULL, or the refusal.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *host_resolve_workdir(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_workdir(host->self, path, refusal);
}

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
			    const char *action)
{
	return host->write_file(host->self, path, content, action);
}

/**
 * @brief Deletes a file through the host's policy checks.
 *
 * @param host    Control plane.
 * @param path    Resolved absolute path.
 * @param reason  Why the model deletes it; may be "".
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending: test sp_err().
 */

const char *host_delete_file(struct host *host, const char *path, const char *reason)
{
	return host->delete_file(host->self, path, reason);
}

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
					 int64_t output_chars)
{
	return host->run_command(host->self, command, script, timeout, output_chars);
}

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
		     const char **status)
{
	*status = NULL;

	return host->web(host->self, name, arguments, status);
}

/**
 * @brief Tells the host what one completed call did.
 *
 * May leave an error pending: test sp_err().
 *
 * @param host    Control plane.
 * @param record  Record of the call.
 */

void host_after_tool(struct host *host, struct tool_record *record)
{
	host->after_tool(host->self, record);
}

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
			      const struct sp_strv *available, struct tool_record **record)
{
	*record = NULL;

	return host->execute_tool(host->self, host, state, call_id, name, arguments, available,
				  record);
}
