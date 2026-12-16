/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * SPEAR's control plane for the agent core: the host the core runs against.
 *
 * The core asks to read, write and run; this decides whether it may, and
 * records what happened. Every operation crosses the same boundary whichever
 * tool the model used:
 *
 *   authorize      the router's hard-policy gates: read-only and advisory
 *                  turns, target and sibling write scope, project and shell
 *                  scope, the write gate, the session's mode, arguments.
 *   resolve_*      the workspace policy: reads, writes and a command's workdir
 *                  resolve inside the workspace or are refused.
 *   write/delete   the generated-file and snapshot-tree guards, the mode's
 *                  confirmation, the checkpoint that makes undo possible, the
 *                  audit trail.
 *   run_command    the command policy (allowlist, write scope, network) and
 *                  the sandbox; the policy judges the model's command, never
 *                  the script that carries the session around it.
 *   after_tool     the evidence and audit record of every call.
 *
 * The SPEAR operations behind these are passed in as ports, so this module
 * has no dependency on the chat client, and the core has none on this one.
 */

#ifndef HARNESS_CONTROL_PLANE_H
#define HARNESS_CONTROL_PLANE_H

#include <client/agent/host.h>
#include <common/sp.h>

class CommandOutcome;
class ControlPlaneDoor;
class Host;
class SpearHost;
class ToolRecord;

/**
 * @brief Port: the router's verdict on one call.
 *
 * @param ctx        The pointer given with the port.
 * @param name       Tool name.
 * @param arguments  The call's arguments, a dict, without scope_reason.
 * @param cwd        Where a terminal call runs; NULL for any other tool.
 * @return NULL to allow the call, or the refusal text. NULL with a pending
 *         error when the verdict could not be reached.
 */

typedef const char *(*control_plane_authorize_fn)(void *ctx, const char *name, sp_val *arguments,
						  const char *cwd);

/**
 * @brief Port: the workspace policy for one path.
 *
 * @param ctx      The pointer given with the port.
 * @param path     Path as the model gave it; "." when it gave none.
 * @param purpose  "read", "write" or "workdir".
 * @return The absolute path; NULL with a pending error, whose message is the
 *         refusal the model reads.
 */

typedef const char *(*control_plane_resolve_fn)(void *ctx, const char *path, const char *purpose);

/**
 * @brief Port: one write, after every policy check.
 *
 * @param ctx      The pointer given with the port.
 * @param path     Resolved absolute path.
 * @param content  Whole new content.
 * @param action   Tool that asks: "patch" or "write_file".
 * @return NULL on success, else why it failed. NULL with a pending error when
 *         the operation broke.
 */

typedef const char *(*control_plane_write_fn)(void *ctx, const char *path, const char *content,
					      const char *action);

/**
 * @brief Port: one deletion, after every policy check.
 *
 * @param ctx     The pointer given with the port.
 * @param path    Path to delete: the resolved one, or the path as asked when
 *                that names a symbolic link.
 * @param reason  Why the model deletes it.
 * @return NULL on success, else why it failed. NULL with a pending error when
 *         the operation broke.
 */

typedef const char *(*control_plane_delete_fn)(void *ctx, const char *path, const char *reason);

/**
 * @brief Port: one command, judged by the command policy and run sandboxed.
 *
 * @param ctx           The pointer given with the port.
 * @param command       Command as the model wrote it, which the policy judges.
 * @param script        Shell script that runs it in the carried-over session.
 * @param timeout       Limit of the whole run, in seconds.
 * @param output_chars  Cap on the output kept.
 * @return The outcome; NULL with a pending error when the boundary broke.
 */

typedef CommandOutcome *(*control_plane_run_fn)(void *ctx, const char *command,
							const char *script, int64_t timeout,
							int64_t output_chars);

/**
 * @brief Port: the audit and evidence record of one completed call.
 *
 * @param ctx     The pointer given with the port.
 * @param record  Record of the call.
 */

typedef void (*control_plane_record_fn)(void *ctx, ToolRecord *record);

/**
 * @brief Port: what decides whether a refused capability could be granted now.
 *
 * The session's mode and the turn's own limit. The core stops a turn that
 * keeps asking for a capability while this stays the same.
 *
 * @param ctx  The pointer given with the port.
 * @return Any value, compared for equality from one call to the next.
 */

typedef sp_val *(*control_plane_authorization_state_fn)(void *ctx);

/**
 * @brief Port: one read of public web evidence.
 *
 * @param ctx        The pointer given with the port.
 * @param name       "search_internet" or "fetch_url".
 * @param arguments  Dict of the call's arguments, already held to the
 *                   read-only ones.
 * @param status     Receives the status of the operation.
 * @return The text the model reads; NULL with a pending error.
 */

typedef const char *(*control_plane_web_fn)(void *ctx, const char *name, sp_val *arguments,
					    const char **status);

/** Port: browser discovery or a controller-authorized browser action. */
typedef const char *(*control_plane_browser_fn)(void *ctx, const char *name,
						sp_val *arguments, const char **status);

/**
 * @brief Port: one whole call, executed by the port.
 *
 * @param ctx        The pointer given with the port.
 * @param host       The host the core runs against.
 * @param state      The turn's tool state.
 * @param call_id    Identifier of the call.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 * @param available  Names of the tools offered this turn.
 * @param record     Receives the record of the call.
 * @return What the model reads; NULL with a pending error.
 */

typedef const char *(*control_plane_execute_tool_fn)(void *ctx, Host *host, sp_val *state,
						     const char *call_id, const char *name,
						     sp_val *arguments,
						     const Strv *available,
						     ToolRecord **record);

/**
 * @brief How a refusal reads to the model: what was refused and why, in a line.
 *
 * A format with one %s, which takes the refusal line.
 */

#define CONTROL_PLANE_REFUSED "refused: %s"

/**
 * @brief Names the class of the rule behind a refusal.
 *
 * The class says what kind of rule refused, never how the rule decides, so
 * that the model can tell a protected file from an interpreter or a boundary
 * without parsing prose. The first class whose wording the text holds wins,
 * among: "capability", "control_plane_override", "deletion_set",
 * "control_plane", "start_state_edit", "unreadable", "protected_target",
 * "interpreter", "outside_workspace", "scope" and "not_allowlisted".
 *
 * @param text  The refusal line.
 * @return The class, or "" for any other failure.
 */

const char *control_plane_policy_class(const char *text);

/**
 * @brief Rewrites a SPEAR refusal in the coding core's tool vocabulary.
 *
 * The refusals were written for the native tools (edit_file with old_text and
 * new_text, a scope_reason argument, no deletion tool). The core offers none
 * of those, so a refusal that pointed at them would send the model after a
 * tool or an argument it does not have.
 *
 * @param text  The refusal line.
 * @return The line with each native wording replaced by what the core's
 *         tools make of it.
 */

char *control_plane_core_vocabulary(const char *text);

/**
 * @brief What answers one host command: the capability gateway, the
 *        workspace knowledge, the runtime status.
 */

class ControlPlaneDoor : public Object {
public:
	/**
	 * @brief Answers one command.
	 *
	 * May leave an error pending, which the host turns into an answer.
	 *
	 * @param command  The terminal command as the model wrote it.
	 * @param text     Receives what the model reads.
	 * @return The exit code.
	 */

	virtual int64_t run(const char *command, const char **text) = 0;
};

struct spear_host_state;

/**
 * @brief The concrete host the coding core runs against.
 *
 * The three doors may be set or replaced after SpearHost::create().
 */

class SpearHost : public Host {
public:

	/** Answers spear-capability; NULL when the turn has no external capability. */

	ControlPlaneDoor *capabilities;

	/** Answers spear-knowledge; NULL when the turn has no workspace knowledge. */

	ControlPlaneDoor *knowledge;

	/** Answers spear-status; NULL when the runtime status is not available. */

	ControlPlaneDoor *status;

	/**
	 * Private: the ports, the mirror of the core's terminal session and
	 * the host view handed to the core.
	 */

	struct spear_host_state *state;

	/**
	 * @brief Builds a host over its ports.
	 *
	 * @param opts  The workspace root, the ports and the doors; copied.
	 * @return The host.
	 */

	static SpearHost *create(const struct spear_host_opts *opts);

	/**
	 * @brief Gives the SPEAR host a host is, if it is one.
	 *
	 * @param host  A host the core runs against; may be NULL.
	 * @return The host as a SpearHost, or NULL when it is another implementation.
	 */

	static SpearHost *from_host(Host *host);

	/**
	 * @brief Gives what decides whether a refused capability could be granted now.
	 *
	 * @param self  Host.
	 * @return The port's answer; NULL when no port was supplied. NULL is also
	 *         returned with a pending error when the port failed: test sp_err().
	 */

	static sp_val *authorization_state(SpearHost *self);

	/**
	 * @brief Hands one whole call to the execution port.
	 *
	 * @param self       Host.
	 * @param host       The host the core runs against.
	 * @param state      The turn's tool state.
	 * @param call_id    Identifier of the call.
	 * @param name       Tool name.
	 * @param arguments  Dict of the call's arguments.
	 * @param available  Names of the tools offered this turn.
	 * @param record     Receives the record of the call.
	 * @return What the model reads; NULL with a pending error.
	 * @exception RuntimeError when no execution port was supplied.
	 */

	static const char *execute_tool(SpearHost *self, Host *host, sp_val *state,
					const char *call_id, const char *name, sp_val *arguments,
					const Strv *available,
					ToolRecord **record);

	/**
	 * @brief Tells where a terminal call runs.
	 *
	 * Its "workdir" argument, taken from where the last command finished; else
	 * where the session stands; else the workspace root.
	 *
	 * @param arguments  Dict of the terminal call's arguments; NULL reads as empty.
	 * @return The directory.
	 */

	const char *command_cwd(const sp_val *arguments);

	/**
	 * @brief Decides whether a call may run.
	 *
	 * A search_files call aimed at /tmp is pointed at the session's scratch, by
	 * rewriting "path" in @p arguments. A terminal call that addresses a host
	 * command is allowed without asking: SPEAR answers it and never runs it.
	 * Everything else is the authorize port's verdict, asked without
	 * scope_reason.
	 *
	 * @param name       Tool name.
	 * @param arguments  Dict of the call's arguments; may be rewritten.
	 * @return NULL to allow the call, or "refused: ..." as the model reads it.
	 *         NULL is also returned with a pending error when the port failed:
	 *         test sp_err().
	 */

	const char *authorize(const char *name, sp_val *arguments);

	/**
	 * @brief Resolves a path the model wants to read.
	 *
	 * @param path     Path as the model gave it; NULL or "" reads as ".".
	 * @param refusal  Receives NULL, or the refusal as the model reads it.
	 * @return The absolute path, or NULL when the workspace policy refused it.
	 */

	const char *resolve_read(const char *path, const char **refusal);

	/**
	 * @brief Resolves a path the model wants to write or delete.
	 *
	 * @param path     Path as the model gave it; NULL or "" reads as ".".
	 * @param refusal  Receives NULL, or the refusal as the model reads it.
	 * @return The absolute path, or NULL when the workspace policy refused it.
	 */

	const char *resolve_write(const char *path, const char **refusal);

	/**
	 * @brief Resolves a directory a command may start in.
	 *
	 * @param path     Directory as asked; NULL or "" reads as ".".
	 * @param refusal  Receives NULL, or the refusal as the model reads it.
	 * @return The absolute path, or NULL when the workspace policy refused it.
	 */

	const char *resolve_workdir(const char *path, const char **refusal);

	/**
	 * @brief Writes a file through the write port.
	 *
	 * A port that breaks ends the call, not the session: its error is cleared and
	 * reported as a refusal.
	 *
	 * @param self     Host.
	 * @param path     Resolved absolute path.
	 * @param content  Whole new content.
	 * @param action   Tool that asks: "patch" or "write_file".
	 * @return NULL on success, else "refused: ..." as the model reads it.
	 */

	static const char *write_file(SpearHost *self, const char *path,
				      const char *content, const char *action);

	/**
	 * @brief Deletes a file through the delete port.
	 *
	 * When the path the delete_file call asked for names a symbolic link, the
	 * link is what is deleted, not what it points at. A port that breaks ends
	 * the call, not the session.
	 *
	 * @param self    Host.
	 * @param path    Resolved absolute path.
	 * @param reason  Why the model deletes it.
	 * @return NULL on success, else "refused: ..." as the model reads it.
	 */

	static const char *delete_file(SpearHost *self, const char *path,
				       const char *reason);

	/**
	 * @brief Reads public web evidence through the web port.
	 *
	 * Only search_internet with "query", and fetch_url with "url" and "pages",
	 * are passed on. Never leaves an error pending: a port that breaks is
	 * answered as a failed operation.
	 *
	 * @param self       Host.
	 * @param name       "search_internet" or "fetch_url".
	 * @param arguments  Dict of the call's arguments.
	 * @param status     Receives the status: the port's, "denied" or "failed".
	 * @return The text the model reads.
	 */

	static const char *web(SpearHost *self, const char *name, sp_val *arguments,
			       const char **status);

	/**
	 * @brief Runs one command of the core's terminal.
	 *
	 * A host command is answered by its door, in the session format the terminal
	 * reads, and reaches no shell. Any other command goes to the run port; a
	 * denial comes back as "refused: ...", and a port that breaks as an "error"
	 * outcome.
	 *
	 * @param self          Host.
	 * @param command       Command as the model wrote it.
	 * @param script        Shell script that runs it in the carried-over session.
	 * @param timeout       Limit of the whole run, in seconds.
	 * @param output_chars  Cap on the output kept.
	 * @return The outcome.
	 */

	static CommandOutcome *run_command(SpearHost *self, const char *command,
						   const char *script, int64_t timeout,
						   int64_t output_chars);

	/**
	 * @brief Records one completed call.
	 *
	 * A terminal call that ran moves the mirror of the core's session to the
	 * directory its result reports. The record then goes to the record port,
	 * whose error, if any, is left pending: test sp_err().
	 *
	 * @param self    Host.
	 * @param record  Record of the call.
	 */

	static void after_tool(SpearHost *self, ToolRecord *record);

	bool has_web() const override;
	bool has_execute_tool() const override;

protected:
	const char *authorize_hook(const char *name, sp_val *arguments) override;
	const char *resolve_read_hook(const char *path, const char **refusal) override;
	const char *resolve_write_hook(const char *path, const char **refusal) override;
	const char *resolve_workdir_hook(const char *path, const char **refusal) override;
	const char *write_file_hook(const char *path, const char *content,
				    const char *action) override;
	const char *delete_file_hook(const char *path, const char *reason) override;
	CommandOutcome *run_command_hook(const char *command, const char *script,
					 int64_t timeout, int64_t output_chars) override;
	const char *web_hook(const char *name, sp_val *arguments, const char **status) override;
	const char *browser_hook(const char *name, sp_val *arguments, const char **status) override;
	void after_tool_hook(ToolRecord *record) override;
	const char *execute_tool_hook(sp_val *state, const char *call_id, const char *name,
				      sp_val *arguments, const Strv *available,
				      ToolRecord **record) override;
};

/**
 * @brief What a host is built from.
 *
 * workspace_root and the ports authorize, resolve, write, delete, run and
 * record are required; everything else may stay zeroed. Each port is followed
 * by the pointer handed back to it.
 */

struct spear_host_opts {
	const char *workspace_root;
	control_plane_authorize_fn authorize;
	void *authorize_ctx;
	control_plane_resolve_fn resolve;
	void *resolve_ctx;
	control_plane_write_fn write;
	void *write_ctx;
	control_plane_delete_fn delete_;
	void *delete_ctx;
	control_plane_run_fn run;
	void *run_ctx;
	control_plane_record_fn record;
	void *record_ctx;
	const char *collation_locale;           /**< NULL when unknown. */
	ControlPlaneDoor *capabilities; /**< NULL for none. */
	ControlPlaneDoor *knowledge;    /**< NULL for none. */

	/** NULL: the authorization state is always None. */

	control_plane_authorization_state_fn authorization_state;
	void *authorization_state_ctx;
	ControlPlaneDoor *status; /**< NULL for none. */

	/** NULL: web access is unavailable in this host. */

	control_plane_web_fn web;
	void *web_ctx;

	/** NULL: browser access is unavailable in this host. */
	control_plane_browser_fn browser;
	void *browser_ctx;

	/**
	 * NULL: the host does not execute tools itself, and the core keeps its
	 * authorise-then-handler path. A prepared seam: nothing wires it yet.
	 */

	control_plane_execute_tool_fn execute_tool;
	void *execute_tool_ctx;
};

#endif
