/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What the agent core needs from the outside: the records it exchanges with
 * its host, and the calls through the host's function table.
 */

#include <client/agent/host.h>

/**
 * @brief Builds a command outcome.
 *
 * @param status     One of the four statuses of CommandOutcome.
 * @param output     Output of the command; NULL reads as "".
 * @param exit_code  An int value, or NULL for none.
 * @param summary    Short reason; NULL reads as "".
 * @return The outcome.
 */

CommandOutcome *CommandOutcome::create(const char *status, const char *output,
					       sp_val *exit_code, const char *summary)
{
	CommandOutcome *self = SP_NEW(CommandOutcome);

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

ToolRecord *ToolRecord::create(const char *call_id, const char *name, sp_val *arguments,
				       const char *result, bool ok)
{
	ToolRecord *self = SP_NEW(ToolRecord);

	self->call_id = call_id;
	self->name = name;
	self->arguments = arguments;
	self->result = result;
	self->ok = ok;
	self->refused = false;
	self->changed_paths = Strv::create();
	self->read_paths = Strv::create();
	self->command = NULL;
	self->exit_code = NULL;
	self->timed_out = false;
	self->metadata = spv_dict();

	return self;
}

/**
 * @brief Asks the host whether a call may run.
 *
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments; the host may rewrite it.
 * @return NULL to allow the call, or the short refusal the model reads.
 *         NULL is also returned with an error pending: test sp_err().
 */

const char *Host::authorize(const char *name, sp_val *arguments)
{
	return this->authorize_hook(name, arguments);
}

/**
 * @brief Resolves a path the model wants to read.
 *
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the read boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *Host::resolve_read(const char *path, const char **refusal)
{
	*refusal = NULL;

	return this->resolve_read_hook(path, refusal);
}

/**
 * @brief Resolves a path the model wants to write or delete.
 *
 * @param path     Path as the model gave it.
 * @param refusal  Receives NULL, or the refusal when the path is outside
 *                 the write boundary.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *Host::resolve_write(const char *path, const char **refusal)
{
	*refusal = NULL;

	return this->resolve_write_hook(path, refusal);
}

/**
 * @brief Resolves a directory a command may start in.
 *
 * @param path     Absolute, normalised directory; it need not exist.
 * @param refusal  Receives NULL, or the refusal.
 * @return The absolute path; NULL when refused or with an error pending.
 */

const char *Host::resolve_workdir(const char *path, const char **refusal)
{
	*refusal = NULL;

	return this->resolve_workdir_hook(path, refusal);
}

/**
 * @brief Writes a file through the host's policy checks.
 *
 * @param path     Resolved absolute path.
 * @param content  Whole new content.
 * @param action   Tool that asks: "patch" or "write_file".
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending: test sp_err().
 */

const char *Host::write_file(const char *path, const char *content, const char *action)
{
	return this->write_file_hook(path, content, action);
}

/**
 * @brief Deletes a file through the host's policy checks.
 *
 * @param path    Resolved absolute path.
 * @param reason  Why the model deletes it; may be "".
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending: test sp_err().
 */

const char *Host::delete_file(const char *path, const char *reason)
{
	return this->delete_file_hook(path, reason);
}

/**
 * @brief Authorises a command and runs the script that wraps it, sandboxed.
 *
 * @param command       Command as the model wrote it.
 * @param script        Shell script that runs it in the carried-over session.
 * @param timeout       Limit of the whole run, in seconds.
 * @param output_chars  Cap on the output kept.
 * @return The outcome; NULL with an error pending.
 */

CommandOutcome *Host::run_command(const char *command, const char *script,
					      int64_t timeout, int64_t output_chars)
{
	return this->run_command_hook(command, script, timeout, output_chars);
}

/**
 * @brief Reads public web evidence.
 *
 * Only for a host whose web member is set.
 *
 * @param name       "search_internet" or "fetch_url".
 * @param arguments  Dict of the call's arguments.
 * @param status     Receives the status of the operation.
 * @return The text the model reads; NULL with an error pending.
 */

const char *Host::web(const char *name, sp_val *arguments, const char **status)
{
	*status = NULL;

	return this->web_hook(name, arguments, status);
}

const char *Host::browser(const char *name, sp_val *arguments, const char **status)
{
	*status = NULL;
	return this->browser_hook(name, arguments, status);
}

const char *Host::browser_hook(const char *name, sp_val *arguments, const char **status)
{
	*status = "denied";
	return "ERROR: browser access unavailable in this host";
}

/**
 * @brief Tells the host what one completed call did.
 *
 * May leave an error pending: test sp_err().
 *
 * @param record  Record of the call.
 */

void Host::after_tool(ToolRecord *record)
{
	this->after_tool_hook(record);
}

/**
 * @brief Hands one whole call to a host that executes tools itself.
 *
 * Only for a host whose execute_tool member is set.
 *
 * @param state      The turn's tool state (tools_new_state()).
 * @param call_id    Identifier of the call.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 * @param available  Names of the tools offered this turn.
 * @param record     Receives the record of the call.
 * @return What the model reads; NULL with an error pending.
 */

const char *Host::execute_tool(sp_val *state, const char *call_id, const char *name,
				   sp_val *arguments, const Strv *available,
				   ToolRecord **record)
{
	*record = NULL;

	return this->execute_tool_hook(state, call_id, name, arguments, available,
				  record);
}

/**
 * @brief Whether the host reads web evidence.
 *
 * @return false: a host reads none unless it says so.
 */

bool Host::has_web() const
{
	return false;
}

/**
 * @brief Whether the host owns whole calls.
 *
 * @return false: the core keeps the authorise-then-handler path.
 */

bool Host::has_execute_tool() const
{
	return false;
}

/**
 * @brief Reads no web evidence: has_web() is false.
 *
 * @param name       Ignored.
 * @param arguments  Ignored.
 * @param status     Ignored.
 * @return NULL with a NotImplementedError pending.
 */

const char *Host::web_hook(const char *name, sp_val *arguments, const char **status)
{
	return static_cast<const char *>(sp_raise(&NotImplementedError, "the host reads no web evidence"));
}

/**
 * @brief Keeps no audit of its own.
 *
 * @param record  Ignored.
 */

void Host::after_tool_hook(ToolRecord *record)
{
}

/**
 * @brief Runs no whole call: has_execute_tool() is false.
 *
 * @param state      Ignored.
 * @param call_id    Ignored.
 * @param name       Ignored.
 * @param arguments  Ignored.
 * @param available  Ignored.
 * @param record     Ignored.
 * @return NULL with a NotImplementedError pending.
 */

const char *Host::execute_tool_hook(sp_val *state, const char *call_id, const char *name,
				    sp_val *arguments, const Strv *available, ToolRecord **record)
{
	return static_cast<const char *>(sp_raise(&NotImplementedError, "the host runs no whole call"));
}
