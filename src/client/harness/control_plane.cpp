/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SPEAR's control plane for the agent core: the host the core runs against.
 *
 * Every read, write and command the core asks for crosses the ports given to
 * the host; refusals are rewritten in the core's own tool vocabulary and
 * tagged with the class of the rule that refused.
 */

#include <client/harness/control_plane.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/agent/host.h>
#include <client/agent/tools.h>
#include <client/harness/host_commands.h>
#include <client/harness/sandbox/session_scratch.h>

/**
 * @brief One rewrite of a native refusal wording.
 */

struct vocabulary_entry {
	const char *pattern;     /**< Pattern, or literal text when literal is set. */
	bool literal;            /**< The pattern is matched as plain text. */
	const char *replacement; /**< Replacement template. */
};

/*
 * SPEAR's refusals were written for its native tools. Each entry is the
 * native wording and what the core's tools make of it.
 */

static const struct vocabulary_entry core_vocabulary[] = {
	{ " If this file genuinely has to change .*? call again with "
	  "scope_reason saying exactly why\\.",
	  false, "" },
	{ "make the change with edit_file, on the requested "
	  "target, or give scope_reason there.",
	  true, "make the change on the requested target." },
	{ "use edit_file. To insert a line, pass the existing "
	  "surrounding line(s) as old_text and those same lines "
	  "plus the new one as new_text.",
	  true,
	  "use patch. To insert a line, pass the existing surrounding line(s) as "
	  "old_string and those same lines plus the new one as new_string." },
	{ "edit_file/write_file", true, "patch/write_file" },
	{ " \xe2\x80\x94 no tool can delete or rename a file. Nothing here "
	  "can do it: say which file should go and why, and leave "
	  "it to the operator. Emptying it instead leaves a file "
	  "behind.",
	  true,
	  " \xe2\x80\x94 delete a file with delete_file; nothing renames one (write the new "
	  "path with write_file, then delete_file the old one)." },
	{ "'(rm|rmdir|unlink|shred|mv|rename)' is not allowlisted, so the "
	  "pipeline that contains it cannot run\\.",
	  false,
	  "'\\1' is not allowlisted, so the pipeline that contains it cannot run: "
	  "delete a file with delete_file; nothing renames one (write the new path "
	  "with write_file, then delete_file the old one)." },
};

/**
 * @brief A policy class and the wordings that belong to it.
 */

struct policy_class_entry {
	const char *name;
	const char *pattern;
};

static const struct policy_class_entry policy_classes[] = {
	{ "capability", "required capabilities are not allowed|"
			"commands are disabled in safe mode" },
	{ "control_plane_override", "control-plane override|name is built at run time" },
	{ "deletion_set", "deletion set holds protected or pre-existing content|"
			  "git clean" },
	{ "control_plane", "control-plane metadata" },
	{ "start_state_edit", "a shell command does not overwrite it|"
			      "file named only at run time" },
	{ "unreadable", "cannot be read here|quoting cannot be read|"
			"substitution is not closed" },
	{ "protected_target", "generated file|snapshot copy|git metadata" },
	{ "interpreter", "interpreter|running a script file|python3 -m unittest|"
			 "awk program|test runner|script written in this session" },
	{ "outside_workspace", "outside the workspace|escapes the workspace|"
			       "leaves the workspace|another tree|outside the project|"
			       "sandbox's own mounts" },
	{ "scope", "member of the same family|requested target" },
	{ "not_allowlisted", "not allowlisted|unapproved executable|mutating find "
			     "action|in-place sed|find -\\w+ without" },
};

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

const char *control_plane_policy_class(const char *text)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(policy_classes); i++) {
		if (sp_re_search_p(policy_classes[i].pattern, 0, text))
			return policy_classes[i].name;
	}

	return "";
}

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

char *control_plane_core_vocabulary(const char *text)
{
	char *out = sp_strdup(text);
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(core_vocabulary); i++) {
		const struct vocabulary_entry *entry = &core_vocabulary[i];
		const char *pattern = entry->literal ? sp_re_escape(entry->pattern)
						     : entry->pattern;
		char *next = sp_re_sub_p(pattern, 0, entry->replacement, out, 0);

		if (!next)
			return NULL;

		out = next;
	}

	return out;
}

/**
 * @brief The host's private state.
 */

struct spear_host_state {
	struct spear_host_opts ports; /**< The ports, as given at construction. */
	const char *session_cwd;      /**< Where a command without workdir starts. */
	const char *session_last;     /**< Where the last command finished. */
	const char *deleting;         /**< Path the delete_file call being authorised asked for. */
	struct host *view;            /**< The interface handed to the core. */
};

/**
 * @brief Names the type of a value in an attribute error.
 *
 * @param v  Any value.
 * @return The type name the error message carries.
 */

static const char *value_type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Reads an argument as text: the value's text form, or "" when it is falsy.
 *
 * @param arguments  Dict of arguments.
 * @param key        Argument name.
 * @return The text.
 */

static const char *argument_text(const sp_val *arguments, const char *key)
{
	const sp_val *value = spv_get(arguments, key);

	if (!spv_truthy(value))
		return "";

	return spv_is_str(value) ? spv_as_str(value) : spv_to_str(value);
}

/**
 * @brief Gives the refusal line, without SPEAR's internal framing.
 *
 * @param message  Refusal as a port worded it; NULL reads as "".
 * @return "refused: <first line>", followed by the policy class when one applies.
 */

static const char *short_refusal(const char *message)
{
	static const char *const prefixes[] = { "ERROR: ", "REFUSED: " };
	char *text = sp_strip(message);
	char *line;
	const char *kind;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(prefixes); i++) {
		if (sp_startswith(text, prefixes[i]))
			text = sp_strdup(text + strlen(prefixes[i]));
	}

	sp_partition(text, "\n", &line, NULL);
	line = control_plane_core_vocabulary(line);

	if (!line)
		return NULL;

	kind = control_plane_policy_class(line);

	if (*kind)
		return sp_fmt(CONTROL_PLANE_REFUSED, sp_fmt("%s [policy: %s]", line, kind));

	return sp_fmt(CONTROL_PLANE_REFUSED, line);
}

/**
 * @brief Words the pending error as an operation SPEAR could not complete.
 *
 * A defect in a port must end the call, not the session. The error is cleared.
 *
 * @return The refusal the model reads.
 */

static const char *failed_refusal(void)
{
	const char *text = sp_fmt("refused: the operation failed inside SPEAR (%s: %s)",
				  sp_err_type()->name, sp_err_msg());

	sp_err_clear();

	return text;
}

/**
 * @brief Resolves a path through the workspace policy.
 *
 * @param self     Host.
 * @param path     Path as asked; NULL or "" reads as ".".
 * @param purpose  "read", "write" or "workdir".
 * @param refusal  Receives NULL, or the policy's refusal.
 * @return The resolved path, or NULL. An error that is not an ordinary
 *         exception is left pending.
 */

static const char *resolved(struct spear_host *self, const char *path, const char *purpose,
			    const char **refusal)
{
	const struct spear_host_opts *ports = &self->state->ports;
	const char *found;

	*refusal = NULL;
	found = ports->resolve(ports->resolve_ctx, sp_empty(path) ? "." : path, purpose);

	if (!found && sp_err_is(&Exception)) {
		const char *message = sp_strdup(sp_err_msg());

		sp_err_clear();
		*refusal = short_refusal(message);
	}

	return found;
}

/**
 * @brief Tells whether a path, as asked, names a symbolic link.
 *
 * @param self  Host.
 * @param path  Path the delete_file call asked for.
 * @return true for a link in a directory the write policy accepts; false is
 *         also returned with a pending error.
 */

static bool names_link(struct spear_host *self, const char *path)
{
	const char *candidate;
	const char *directory;
	const char *refusal;

	if (sp_empty(path))
		return false;

	candidate = sp_path_isabs(path) ? path : sp_path_join(self->workspace_root, path, NULL);
	directory = resolved(self, sp_path_dirname(candidate), "write", &refusal);

	if (sp_err())
		return false;

	if (!sp_empty(refusal))
		return false;

	if (!directory) {
		sp_raise(&TypeError, "expected str, bytes or os.PathLike object, not NoneType");

		return false;
	}

	return sp_fs_is_link(sp_path_join(directory, sp_path_basename(candidate), NULL));
}

/**
 * @brief Answers a host command, whatever is wrong with it.
 *
 * @param self     Host.
 * @param command  Command the terminal call carries.
 * @return The answer in the session format; NULL with a pending error.
 */

static struct command_outcome *answer(struct spear_host *self, const char *command)
{
	const char *name = host_commands_recognised(command);
	struct control_plane_door *door;
	const char *missing;
	const char *text = NULL;
	int64_t code;

	if (sp_streq(name, "spear-capability")) {
		door = self->capabilities;
		missing = "No external capability is available in this workspace.";
	} else if (sp_streq(name, "spear-knowledge")) {
		door = self->knowledge;
		missing = "No workspace knowledge is available to this turn.";
	} else if (sp_streq(name, "spear-status")) {
		door = self->status;
		missing = "The runtime status is not available to this turn.";
	} else {
		return static_cast<struct command_outcome*>(sp_raise(&KeyError, "%s", sp_repr(name)));
	}

	if (!door) {
		code = 1;
		text = missing;
	} else {
		code = door->run(door->self, command, &text);

		if (sp_err()) {
			if (!sp_err_is(&Exception))
				return NULL;

			code = 1;
			text = failed_refusal();
		}
	}

	return host_commands_session_outcome(code, text);
}

/**
 * @brief Moves the session mirror as the core moved its session.
 *
 * @param self    Host.
 * @param record  Record of a terminal call that ran.
 * @return 0, or -1 with a pending error.
 */

static int follow(struct spear_host *self, struct tool_record *record)
{
	struct spear_host_state *state = self->state;
	sp_val *result = sp_json_loads(record->result);
	const char *workdir;
	const char *output;
	const sp_val *cwd;
	const char *observed = NULL;
	bool entered;

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return -1;

		sp_err_clear();

		return 0;
	}

	workdir = argument_text(record->arguments, "workdir");

	if (!spv_is_dict(result))
		return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
				    value_type_name(result));

	output = spv_has(result, "output") ? spv_to_str(spv_get(result, "output")) : "";
	entered = !(spv_is_number(record->exit_code) && spv_eq(record->exit_code, spv_int(126)) &&
		    sp_contains(output, "cd: "));
	cwd = spv_get(result, "cwd");

	if (spv_truthy(cwd))
		observed = spv_is_str(cwd) ? spv_as_str(cwd) : spv_to_str(cwd);
	else if (entered)
		observed = spear_host_command_cwd(self, record->arguments);

	if (!sp_empty(observed)) {
		state->session_last = observed;

		if (!*workdir)
			state->session_cwd = observed;
	}

	return 0;
}

/**
 * @brief struct host adapter of spear_host_authorize().
 */

static const char *view_authorize(void *self, const char *name, sp_val *arguments)
{
	return spear_host_authorize(static_cast<struct spear_host*>(self), name, arguments);
}

/**
 * @brief struct host adapter of spear_host_resolve_read().
 */

static const char *view_resolve_read(void *self, const char *path, const char **refusal)
{
	return spear_host_resolve_read(static_cast<struct spear_host*>(self), path, refusal);
}

/**
 * @brief struct host adapter of spear_host_resolve_write().
 */

static const char *view_resolve_write(void *self, const char *path, const char **refusal)
{
	return spear_host_resolve_write(static_cast<struct spear_host*>(self), path, refusal);
}

/**
 * @brief struct host adapter of spear_host_resolve_workdir().
 */

static const char *view_resolve_workdir(void *self, const char *path, const char **refusal)
{
	return spear_host_resolve_workdir(static_cast<struct spear_host*>(self), path, refusal);
}

/**
 * @brief struct host adapter of spear_host_write_file().
 */

static const char *view_write_file(void *self, const char *path, const char *content,
				   const char *action)
{
	return spear_host_write_file(static_cast<struct spear_host*>(self), path, content, action);
}

/**
 * @brief struct host adapter of spear_host_delete_file().
 */

static const char *view_delete_file(void *self, const char *path, const char *reason)
{
	return spear_host_delete_file(static_cast<struct spear_host*>(self), path, reason);
}

/**
 * @brief struct host adapter of spear_host_run_command().
 */

static struct command_outcome *view_run_command(void *self, const char *command,
						const char *script, int64_t timeout,
						int64_t output_chars)
{
	return spear_host_run_command(static_cast<struct spear_host*>(self), command, script, timeout, output_chars);
}

/**
 * @brief struct host adapter of spear_host_web().
 */

static const char *view_web(void *self, const char *name, sp_val *arguments, const char **status)
{
	return spear_host_web(static_cast<struct spear_host*>(self), name, arguments, status);
}

/**
 * @brief struct host adapter of spear_host_after_tool().
 */

static void view_after_tool(void *self, struct tool_record *record)
{
	spear_host_after_tool(static_cast<struct spear_host*>(self), record);
}

/**
 * @brief struct host adapter of spear_host_execute_tool().
 */

static const char *view_execute_tool(void *self, struct host *host, sp_val *state,
				     const char *call_id, const char *name, sp_val *arguments,
				     const struct sp_strv *available, struct tool_record **record)
{
	return spear_host_execute_tool(static_cast<struct spear_host*>(self), host, state, call_id, name, arguments, available,
				       record);
}

/**
 * @brief Builds a host over its ports.
 *
 * @param opts  The workspace root, the ports and the doors; copied.
 * @return The host.
 */

struct spear_host *spear_host_new(const struct spear_host_opts *opts)
{
	struct spear_host *self = SP_NEW(struct spear_host);
	struct spear_host_state *state = SP_NEW(struct spear_host_state);

	state->ports = *opts;
	state->session_cwd = NULL;
	state->session_last = NULL;
	state->deleting = "";

	self->workspace_root = opts->workspace_root;
	self->capabilities = opts->capabilities;
	self->knowledge = opts->knowledge;
	self->status = opts->status;
	self->collation_locale = opts->collation_locale;
	self->state = state;

	return self;
}

/**
 * @brief Gives the host as the interface the coding core calls.
 *
 * The same struct host on every call, with self pointing at @p self. Its
 * execute_tool member is NULL unless an execution port was supplied.
 *
 * @param self  Host.
 * @return The host view.
 */

struct host *spear_host_as_host(struct spear_host *self)
{
	struct spear_host_state *state = self->state;
	struct host *view = state->view;

	if (!view) {
		view = SP_NEW(struct host);
		view->self = self;
		view->authorize = view_authorize;
		view->resolve_read = view_resolve_read;
		view->resolve_write = view_resolve_write;
		view->resolve_workdir = view_resolve_workdir;
		view->write_file = view_write_file;
		view->delete_file = view_delete_file;
		view->run_command = view_run_command;
		view->web = view_web;
		view->after_tool = view_after_tool;
		view->execute_tool = state->ports.execute_tool ? view_execute_tool : NULL;
		state->view = view;
	}

	view->workspace_root = self->workspace_root;
	view->collation_locale = self->collation_locale;

	return view;
}

/**
 * @brief Gives the SPEAR host behind a host view.
 *
 * @param host  A host the core runs against; may be NULL.
 * @return The host that spear_host_as_host() built the view from, or NULL
 *         when the view belongs to another implementation.
 */

struct spear_host *spear_host_from_host(struct host *host)
{
	if (!host || host->authorize != view_authorize)
		return NULL;

	return static_cast<struct spear_host*>(host->self);
}

/**
 * @brief Gives what decides whether a refused capability could be granted now.
 *
 * @param self  Host.
 * @return The port's answer; NULL when no port was supplied. NULL is also
 *         returned with a pending error when the port failed: test sp_err().
 */

sp_val *spear_host_authorization_state(struct spear_host *self)
{
	const struct spear_host_opts *ports = &self->state->ports;

	if (!ports->authorization_state)
		return NULL;

	return ports->authorization_state(ports->authorization_state_ctx);
}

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

const char *spear_host_execute_tool(struct spear_host *self, struct host *host, sp_val *state,
				    const char *call_id, const char *name, sp_val *arguments,
				    const struct sp_strv *available, struct tool_record **record)
{
	const struct spear_host_opts *ports = &self->state->ports;

	if (!ports->execute_tool)
		return static_cast<const char*>(sp_raise(&RuntimeError, "no execution port configured on this host"));

	return ports->execute_tool(ports->execute_tool_ctx, host, state, call_id, name, arguments,
				   available, record);
}

/**
 * @brief Tells where a terminal call runs.
 *
 * Its "workdir" argument, taken from where the last command finished; else
 * where the session stands; else the workspace root.
 *
 * @param self       Host.
 * @param arguments  Dict of the terminal call's arguments; NULL reads as empty.
 * @return The directory.
 */

const char *spear_host_command_cwd(struct spear_host *self, const sp_val *arguments)
{
	const struct spear_host_state *state = self->state;
	const char *workdir = argument_text(arguments, "workdir");

	if (*workdir) {
		const char *start = tools_usable_dir(sp_or(state->session_last,
							   self->workspace_root));

		return sp_path_normpath(sp_path_join(start, sp_path_expanduser(workdir), NULL));
	}

	return sp_or(state->session_cwd, self->workspace_root);
}

/**
 * @brief Decides whether a call may run.
 *
 * A search_files call aimed at /tmp is pointed at the session's scratch, by
 * rewriting "path" in @p arguments. A terminal call that addresses a host
 * command is allowed without asking: SPEAR answers it and never runs it.
 * Everything else is the authorize port's verdict, asked without
 * scope_reason.
 *
 * @param self       Host.
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments; may be rewritten.
 * @return NULL to allow the call, or "refused: ..." as the model reads it.
 *         NULL is also returned with a pending error when the port failed:
 *         test sp_err().
 */

const char *spear_host_authorize(struct spear_host *self, const char *name, sp_val *arguments)
{
	struct spear_host_state *state = self->state;
	const struct spear_host_opts *ports = &state->ports;
	sp_val *filtered;
	const char *key;
	sp_val *value;
	const char *cwd = NULL;
	const char *refusal;

	/*
	 * The core's search runs on the path as written, which for /tmp would
	 * be the host's. The call is pointed at the session's scratch instead,
	 * the /tmp every other tool sees.
	 */

	if (sp_streq(name, "search_files") && spv_is_dict(arguments)) {
		const char *where = argument_text(arguments, "path");

		if (sp_startswith(where, SESSION_SCRATCH_SANDBOX_TMP)) {
			const char *unused;
			const char *found = resolved(self, where, "read", &unused);

			if (sp_err())
				return NULL;

			if (!sp_empty(found) && session_scratch_contains(found))
				spv_set_str(arguments, "path", found);
		}
	}

	if (!spv_is_dict(arguments))
		return static_cast<const char*>(sp_raise(&AttributeError, "'%s' object has no attribute 'items'",
				value_type_name(arguments)));

	filtered = spv_dict();

	SPV_DICT_FOREACH(arguments, key, value) {
		if (!sp_streq(key, "scope_reason"))
			spv_set(filtered, key, value);
	}

	if (sp_streq(name, "terminal")) {
		cwd = spear_host_command_cwd(self, filtered);

		if (host_commands_recognised(argument_text(filtered, "command")))
			return NULL;
	}

	if (sp_streq(name, "delete_file"))
		state->deleting = argument_text(filtered, "path");

	refusal = ports->authorize(ports->authorize_ctx, name, filtered, cwd);

	return sp_empty(refusal) ? NULL : short_refusal(refusal);
}

/**
 * @brief Resolves a path the model wants to read.
 *
 * @param self     Host.
 * @param path     Path as the model gave it; NULL or "" reads as ".".
 * @param refusal  Receives NULL, or the refusal as the model reads it.
 * @return The absolute path, or NULL when the workspace policy refused it.
 */

const char *spear_host_resolve_read(struct spear_host *self, const char *path,
				    const char **refusal)
{
	return resolved(self, path, "read", refusal);
}

/**
 * @brief Resolves a path the model wants to write or delete.
 *
 * @param self     Host.
 * @param path     Path as the model gave it; NULL or "" reads as ".".
 * @param refusal  Receives NULL, or the refusal as the model reads it.
 * @return The absolute path, or NULL when the workspace policy refused it.
 */

const char *spear_host_resolve_write(struct spear_host *self, const char *path,
				     const char **refusal)
{
	return resolved(self, path, "write", refusal);
}

/**
 * @brief Resolves a directory a command may start in.
 *
 * @param self     Host.
 * @param path     Directory as asked; NULL or "" reads as ".".
 * @param refusal  Receives NULL, or the refusal as the model reads it.
 * @return The absolute path, or NULL when the workspace policy refused it.
 */

const char *spear_host_resolve_workdir(struct spear_host *self, const char *path,
				       const char **refusal)
{
	return resolved(self, path, "workdir", refusal);
}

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

const char *spear_host_write_file(struct spear_host *self, const char *path, const char *content,
				  const char *action)
{
	const struct spear_host_opts *ports = &self->state->ports;
	const char *failure = ports->write(ports->write_ctx, path, content, action);

	if (sp_err())
		return sp_err_is(&Exception) ? failed_refusal() : NULL;

	return sp_empty(failure) ? NULL : short_refusal(failure);
}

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

const char *spear_host_delete_file(struct spear_host *self, const char *path, const char *reason)
{
	const struct spear_host_opts *ports = &self->state->ports;
	const char *requested = self->state->deleting;
	const char *failure = NULL;
	bool link = names_link(self, requested);

	/*
	 * The core resolved the path, following a link to what it points at.
	 * When the path asked for names a link, the link is what is deleted.
	 */

	if (!sp_err())
		failure = ports->delete_(ports->delete_ctx, link ? requested : path, reason);

	if (sp_err())
		return sp_err_is(&Exception) ? failed_refusal() : NULL;

	return sp_empty(failure) ? NULL : short_refusal(failure);
}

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

const char *spear_host_web(struct spear_host *self, const char *name, sp_val *arguments,
			   const char **status)
{
	const struct spear_host_opts *ports = &self->state->ports;
	const struct sp_set *allowed = NULL;
	const char *text;

	if (sp_streq(name, "search_internet"))
		allowed = sp_set_of("query", NULL);
	else if (sp_streq(name, "fetch_url"))
		allowed = sp_set_of("url", "pages", NULL);

	if (allowed) {
		const struct sp_strv *given = spv_keys(arguments);
		size_t i;

		for (i = 0; given && i < given->len; i++) {
			if (!sp_set_has(allowed, given->items[i])) {
				allowed = NULL;
				break;
			}
		}
	}

	if (!allowed) {
		*status = "denied";

		return "ERROR: unsupported read-only web arguments";
	}

	if (!ports->web) {
		*status = "denied";

		return "ERROR: web access is unavailable in this host";
	}

	text = ports->web(ports->web_ctx, name, arguments, status);

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		text = sp_fmt("ERROR: web operation failed (%s)", sp_err_type()->name);
		sp_err_clear();
		*status = "failed";
	}

	return text;
}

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

struct command_outcome *spear_host_run_command(struct spear_host *self, const char *command,
					       const char *script, int64_t timeout,
					       int64_t output_chars)
{
	const struct spear_host_opts *ports = &self->state->ports;
	struct command_outcome *outcome;

	if (host_commands_recognised(command))
		return answer(self, command);

	outcome = ports->run(ports->run_ctx, command, script, timeout, output_chars);

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		return command_outcome_new("error", "", spv_int(-1), failed_refusal());
	}

	if (outcome && sp_streq(outcome->status, "denied"))
		return command_outcome_new("denied", "", spv_int(-1),
					   short_refusal(outcome->summary));

	return outcome;
}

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

void spear_host_after_tool(struct spear_host *self, struct tool_record *record)
{
	const struct spear_host_opts *ports = &self->state->ports;

	if (sp_streq(record->name, "terminal") && !record->refused && !record->timed_out) {
		if (follow(self, record) < 0)
			return;
	}

	ports->record(ports->record_ctx, record);
}
