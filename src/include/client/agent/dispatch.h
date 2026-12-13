/* SPDX-License-Identifier: Apache-2.0 */
/*
 * One tool call: authorise, run, record.
 *
 * The order is the boundary's, for every tool alike: the host authorises the
 * call (hard policy: read-only turns, target and shell scope, modes); the
 * tool runs, resolving every path and running every command through the
 * host; the host is told what happened (audit, evidence). A refusal is
 * returned to the model as Hermes' tool_error JSON with the host's short
 * reason.
 */

#ifndef AGENT_DISPATCH_H
#define AGENT_DISPATCH_H

#include <common/sp.h>

struct host;
struct tool_record;

/**
 * @brief The model would be offered a tool, or an argument, nothing executes.
 *
 * A ValueError.
 */

SP_EXC_DECLARE(dispatch_ToolContractError);

/**
 * @brief Runs one already authorised call of one tool.
 *
 * Takes no context: the handlers are this module's own functions.
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state (tools_new_state()).
 * @param call_id  Identifier of the call in the model's message.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record of the call.
 * @return What the model reads; NULL with a pending error.
 */

typedef const char *(*dispatch_handler_fn)(struct host *host, sp_val *state,
					   const char *call_id, sp_val *args,
					   struct tool_record **record);

/**
 * @brief One tool the core executes.
 */

struct dispatch_handler {
	const char *name;        /**< Tool name, as the model calls it. */
	dispatch_handler_fn run; /**< Its handler. */
};

/**
 * @brief Reads a text file, through the host's read boundary.
 *
 * Arguments read: "path", "offset", "limit".
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its read_paths hold the file when
 *                 the read succeeded.
 * @return What the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

const char *dispatch_read_file(struct host *host, sp_val *state, const char *call_id,
			       sp_val *args, struct tool_record **record);

/**
 * @brief Searches file contents or file names under a readable path.
 *
 * Arguments read: "pattern", "target", "path", "file_glob", "limit",
 * "offset", "output_mode", "context".
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record.
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_search_files(struct host *host, sp_val *state, const char *call_id,
				  sp_val *args, struct tool_record **record);

/**
 * @brief Replaces text in a file, written through the host.
 *
 * Arguments read: "path", "old_string", "new_string", "replace_all".
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its changed_paths hold the file when
 *                 it changed.
 * @return What the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

const char *dispatch_patch(struct host *host, sp_val *state, const char *call_id,
			   sp_val *args, struct tool_record **record);

/**
 * @brief Replaces a file's whole content, written through the host.
 *
 * Arguments read: "path", "content".
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its changed_paths hold the file when
 *                 it was written.
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_write_file(struct host *host, sp_val *state, const char *call_id,
				sp_val *args, struct tool_record **record);

/**
 * @brief Deletes a file as a declared, audited file operation.
 *
 * SPEAR's own: Hermes deletes with `rm`, which SPEAR's sandbox refuses.
 * Arguments read: "path", "reason".
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its changed_paths hold the file when
 *                 it was deleted.
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_delete_file(struct host *host, sp_val *state, const char *call_id,
				 sp_val *args, struct tool_record **record);

/**
 * @brief Runs a shell command in the turn's carried-over session.
 *
 * Arguments read: "command", "timeout", "workdir". The record's metadata
 * carries "causal_command_key", "causal_env_key", "causal_at_root" and
 * "causal_executed": keyed fingerprints that only compare equal within this
 * process, never to be persisted.
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state; its "terminal" session is created
 *                 on the first call and updated.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record, with command, exit_code and timed_out.
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_terminal(struct host *host, sp_val *state, const char *call_id,
			      sp_val *args, struct tool_record **record);

/**
 * @brief Searches the public web through the host.
 *
 * Arguments read: "query". Refused when another argument is given, when the
 * query is blank or when the host has no web access.
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state; unused.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its metadata carries "source" and
 *                 "web_status".
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_search_internet(struct host *host, sp_val *state, const char *call_id,
				     sp_val *args, struct tool_record **record);

/**
 * @brief Reads one public URL through the host.
 *
 * Arguments read: "url", "pages". Refused when another argument is given,
 * when the URL is blank or when the host has no web access.
 *
 * @param host     Control plane the call crosses.
 * @param state    The turn's tool state; unused.
 * @param call_id  Identifier of the call.
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record; its metadata carries "source" and
 *                 "web_status".
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_fetch_url(struct host *host, sp_val *state, const char *call_id,
			       sp_val *args, struct tool_record **record);

/**
 * @brief The tools the core executes, in their declaration order.
 *
 * @param count  Receives the number of entries; may be NULL.
 * @return The table, which must not be modified.
 */

const struct dispatch_handler *dispatch_handlers(size_t *count);

/**
 * @brief The handler of one tool.
 *
 * @param name  Tool name; NULL gives NULL.
 * @return The handler; NULL when the core does not execute this tool.
 */

dispatch_handler_fn dispatch_handlers_get(const char *name);

/**
 * @brief Every argument each handler reads.
 *
 * A schema may declare nothing else: an argument the model is offered must
 * change what the tool does.
 *
 * @return A map from tool name to its `struct sp_set *` of argument names,
 *         which must not be modified.
 */

const struct sp_map *dispatch_arguments(void);

/**
 * @brief Refuses a tool surface that is not wholly executable here.
 *
 * @param tool_definitions  List of tool definitions, each either
 *                          {"function": {"name", "parameters"}} or the
 *                          function object itself.
 * @return 0 when every tool has a handler that reads every declared
 *         argument; -1 with a pending error otherwise.
 * @exception dispatch_ToolContractError naming each tool without a handler
 *            and each argument no handler reads.
 */

int dispatch_check_contract(const sp_val *tool_definitions);

/**
 * @brief Executes one call: authorise, run, record.
 *
 * A host with an execute_tool member owns the whole call. Otherwise an
 * unknown or unoffered tool and a call the host refuses are answered with a
 * tool error and recorded as refused; an authorised call goes to its
 * handler. The result crosses the error-field cap, and the host's
 * after_tool is told once in every case.
 *
 * @param host       Control plane the call crosses.
 * @param state      The turn's tool state (tools_new_state()).
 * @param call_id    Identifier of the call in the model's message.
 * @param name       Tool name the model asked for.
 * @param arguments  Dict of the call's arguments; the host may rewrite it.
 * @param available  Names of the tools offered this turn.
 * @param record     Receives the record of the call.
 * @return What the model reads; NULL with a pending error.
 */

const char *dispatch_execute(struct host *host, sp_val *state, const char *call_id,
			     const char *name, sp_val *arguments,
			     const struct sp_strv *available, struct tool_record **record);

#endif
