/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What the agent core needs from the outside: the records it exchanges with
 * its host, and the calls through the host's function table.
 */

#include "agent/host.h"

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

const char *host_authorize(struct host *host, const char *name, sp_val *arguments)
{
	return host->authorize(host->self, name, arguments);
}

const char *host_resolve_read(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_read(host->self, path, refusal);
}

const char *host_resolve_write(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_write(host->self, path, refusal);
}

const char *host_resolve_workdir(struct host *host, const char *path, const char **refusal)
{
	*refusal = NULL;

	return host->resolve_workdir(host->self, path, refusal);
}

const char *host_write_file(struct host *host, const char *path, const char *content,
			    const char *action)
{
	return host->write_file(host->self, path, content, action);
}

const char *host_delete_file(struct host *host, const char *path, const char *reason)
{
	return host->delete_file(host->self, path, reason);
}

struct command_outcome *host_run_command(struct host *host, const char *command,
					 const char *script, int64_t timeout,
					 int64_t output_chars)
{
	return host->run_command(host->self, command, script, timeout, output_chars);
}

const char *host_web(struct host *host, const char *name, sp_val *arguments,
		     const char **status)
{
	*status = NULL;

	return host->web(host->self, name, arguments, status);
}

void host_after_tool(struct host *host, struct tool_record *record)
{
	host->after_tool(host->self, record);
}

const char *host_execute_tool(struct host *host, sp_val *state, const char *call_id,
			      const char *name, sp_val *arguments,
			      const struct sp_strv *available, struct tool_record **record)
{
	*record = NULL;

	return host->execute_tool(host->self, host, state, call_id, name, arguments, available,
				  record);
}
