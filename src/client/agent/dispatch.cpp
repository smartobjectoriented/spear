/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One tool call: the host authorises it, the tool runs through the host, the
 * host is told what happened.
 */

#include <client/agent/dispatch.h>

#include <pthread.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>

#include <client/agent/host.h>
#include <client/agent/tools.h>

SP_EXC_DEFINE(dispatch_ToolContractError, ValueError);

/*
 * Equality within this process is all the causal keys need. An unsalted
 * fingerprint of an exported environment or a command must not be persisted.
 */

static uint8_t causal_key[32];
static pthread_once_t causal_key_once = PTHREAD_ONCE_INIT;

/**
 * @brief Draws the process's causal key.
 */

static void causal_key_init(void)
{
	sp_urandom(causal_key, sizeof(causal_key));
}

/**
 * @brief Keyed fingerprint of a text, comparable only within this process.
 *
 * @param value  Text to fingerprint.
 * @return 64 hexadecimal digits.
 */

static char *causal_fingerprint(const char *value)
{
	pthread_once(&causal_key_once, causal_key_init);

	return sp_blake2b_hex(value, strlen(value), causal_key, sizeof(causal_key), 32);
}

/**
 * @brief The answer and the record of a call the host refused.
 *
 * @param name       Tool name.
 * @param arguments  Dict of the call's arguments.
 * @param call_id    Identifier of the call.
 * @param reason     The host's refusal.
 * @param record     Receives the record, marked refused.
 * @return The tool error the model reads.
 */

static const char *refused(const char *name, sp_val *arguments, const char *call_id,
			   const char *reason, ToolRecord **record)
{
	char *text = tools_tool_error(reason, NULL);

	*record = ToolRecord::create(call_id, name, arguments, text, false);
	(*record)->refused = true;

	return text;
}

/**
 * @brief Whether a tool answer is a JSON object with a true "error" field.
 *
 * A hint appended after the JSON is ignored.
 *
 * @param text  The tool's answer.
 * @return true for an error answer.
 */

static bool has_error(const char *text)
{
	char *head;
	sp_val *data;

	sp_partition(text, "\n\n[Hint:", &head, NULL);
	data = sp_json_loads(head);
	if (sp_err()) {
		sp_err_clear();

		return false;
	}

	return spv_is_dict(data) && spv_truthy(spv_get(data, "error"));
}

/**
 * @brief str(args.get(key) or ""): the text of a truthy argument.
 *
 * @param args  Dict of arguments.
 * @param key   Argument name.
 * @param dflt  Returned when the argument is absent or false.
 * @return The text.
 */

static const char *arg_text(const sp_val *args, const char *key, const char *dflt)
{
	sp_val *v = spv_get(args, key);

	return spv_truthy(v) ? spv_to_str(v) : dflt;
}

/**
 * @brief An optional text argument: NULL when absent or None, its text otherwise.
 *
 * @param args  Dict of arguments.
 * @param key   Argument name.
 * @return The text or NULL.
 */

static const char *arg_opt(const sp_val *args, const char *key)
{
	sp_val *v = spv_get(args, key);

	return v ? spv_to_str(v) : NULL;
}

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

const char *dispatch_read_file(Host *host, sp_val *state, const char *call_id,
			       sp_val *args, ToolRecord **record)
{
	const char *path = arg_text(args, "path", "");
	const char *resolved, *refusal;
	char *text;
	bool ok;

	resolved = host->resolve_read(path, &refusal);
	if (!resolved && sp_err())
		return NULL;
	if (refusal && *refusal)
		return refused("read_file", args, call_id, refusal, record);

	text = tools_read_file(state, path, resolved,
			       spv_has(args, "offset") ? spv_get(args, "offset") : spv_int(1),
			       spv_has(args, "limit") ? spv_get(args, "limit")
						      : spv_int(TOOLS_DEFAULT_READ_LIMIT),
			       host->collation_locale);
	if (!text)
		return NULL;

	ok = !has_error(text);
	*record = ToolRecord::create(call_id, "read_file", args, text, ok);
	if (ok)
		((*record)->read_paths)->push(resolved);

	return text;
}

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

const char *dispatch_search_files(Host *host, sp_val *state, const char *call_id,
				  sp_val *args, ToolRecord **record)
{
	const char *where = arg_text(args, "path", ".");
	struct tools_search_opts opts = { 0 };
	const char *resolved, *refusal;
	char *text;

	if (!*where)
		where = ".";
	resolved = host->resolve_read(where, &refusal);
	if (!resolved && sp_err())
		return NULL;
	if (refusal && *refusal)
		return refused("search_files", args, call_id, refusal, record);

	opts.target = arg_text(args, "target", "content");
	opts.file_glob = arg_opt(args, "file_glob");
	opts.limit = spv_has(args, "limit") ? spv_get(args, "limit")
					    : spv_int(TOOLS_SEARCH_DEFAULT_LIMIT);
	opts.offset = spv_has(args, "offset") ? spv_get(args, "offset") : spv_int(0);
	opts.output_mode = arg_text(args, "output_mode", "content");
	opts.context = spv_has(args, "context") ? spv_get(args, "context") : spv_int(0);
	text = tools_search(state, host->workspace_root, where, resolved,
			    arg_text(args, "pattern", ""), &opts);
	if (!text)
		return NULL;

	*record = ToolRecord::create(call_id, "search_files", args, text, !has_error(text));

	return text;
}

/** @brief What the write callback of patch and write_file needs. */

struct write_ctx {
	Host *host;    /**< Control plane that writes. */
	const char *resolved; /**< Resolved path of the file. */
	const char *action;   /**< Tool that writes. */
};

/**
 * @brief Writes through the host, after its policy checks.
 *
 * @param ctx      A struct write_ctx.
 * @param content  Whole new content.
 * @return NULL on success, else the reason; NULL with an error pending.
 */

static const char *host_write(void *ctx, const char *content)
{
	struct write_ctx *w = static_cast<struct write_ctx*>(ctx);

	return w->host->write_file(w->resolved, content, w->action);
}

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

const char *dispatch_patch(Host *host, sp_val *state, const char *call_id,
			   sp_val *args, ToolRecord **record)
{
	const char *path = arg_text(args, "path", "");
	const char *resolved, *refusal;
	struct write_ctx ctx;
	bool changed = false;
	char *text;

	resolved = host->resolve_write(path, &refusal);
	if (!resolved && sp_err())
		return NULL;
	if (refusal && *refusal)
		return refused("patch", args, call_id, refusal, record);

	ctx.host = host;
	ctx.resolved = resolved;
	ctx.action = "patch";
	text = tools_patch(state, path, resolved, arg_opt(args, "old_string"),
			   arg_opt(args, "new_string"), spv_truthy(spv_get(args, "replace_all")),
			   host_write, &ctx, &changed);
	if (!text)
		return NULL;

	*record = ToolRecord::create(call_id, "patch", args, text, !has_error(text));
	if (changed)
		((*record)->changed_paths)->push(resolved);

	return text;
}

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

const char *dispatch_write_file(Host *host, sp_val *state, const char *call_id,
				sp_val *args, ToolRecord **record)
{
	const char *path = arg_text(args, "path", "");
	sp_val *content = spv_get(args, "content");
	const char *resolved, *refusal;
	struct write_ctx ctx;
	bool written = false;
	char *text;

	resolved = host->resolve_write(path, &refusal);
	if (!resolved && sp_err())
		return NULL;
	if (refusal && *refusal)
		return refused("write_file", args, call_id, refusal, record);

	ctx.host = host;
	ctx.resolved = resolved;
	ctx.action = "write_file";
	text = tools_write_file(state, path, resolved,
				spv_is_str(content) ? spv_as_str(content) : NULL, host_write, &ctx,
				&written);
	if (!text)
		return NULL;

	*record = ToolRecord::create(call_id, "write_file", args, text, written);
	if (written)
		((*record)->changed_paths)->push(resolved);

	return text;
}

/**
 * @brief Deletes a file as a declared, audited file operation.
 *
 * SPEARKA's own: Hermes deletes with `rm`, which SPEARKA's command policy refuses.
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

const char *dispatch_delete_file(Host *host, sp_val *state, const char *call_id,
				 sp_val *args, ToolRecord **record)
{
	const char *path = arg_text(args, "path", "");
	const char *resolved, *refusal, *failure;
	char *text;

	resolved = host->resolve_write(path, &refusal);
	if (!resolved && sp_err())
		return NULL;
	if (refusal && *refusal)
		return refused("delete_file", args, call_id, refusal, record);

	failure = host->delete_file(resolved, arg_text(args, "reason", ""));
	if (!failure && sp_err())
		return NULL;
	if (failure && *failure) {
		text = tools_tool_error(failure, NULL);
		*record = ToolRecord::create(call_id, "delete_file", args, text, false);

		return text;
	}

	tools_invalidate_path(state, resolved);
	text = sp_json_dumps_ex(spv_dict_of("success", spv_bool(true), "deleted", spv_str(path),
					    NULL),
				SP_JSON_UNICODE, -1);
	*record = ToolRecord::create(call_id, "delete_file", args, text, true);
	((*record)->changed_paths)->push(resolved);

	return text;
}

/**
 * @brief os.path.realpath, which never fails: an unreadable link leaves the
 *        normalised absolute path.
 *
 * @param path  Path to resolve.
 * @return The canonical path.
 */

static char *realpath_quiet(const char *path)
{
	char *real = sp_path_realpath(path);

	if (!real) {
		sp_err_clear();
		real = sp_path_abspath(path);
	}

	return real;
}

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

const char *dispatch_terminal(Host *host, sp_val *state, const char *call_id,
			      sp_val *args, ToolRecord **record)
{
	const char *command = arg_text(args, "command", "");
	const char *workdir = arg_text(args, "workdir", "");
	const char *start, *cwd, *carried, *refusal = NULL;
	const char *key = NULL, *env_key = NULL;
	CommandOutcome *outcome;
	struct tools_parse_session_result *parsed = NULL;
	sp_val *session, *timeout_val;
	int64_t timeout, exit_code = 0;
	bool at_root = false, timed_out = false, executed;
	char *text, *script;

	session = spv_setdefault(state, "terminal",
				 spv_dict_of("cwd", NULL, "env", spv_str(""), "last", NULL, NULL));
	timeout_val = tools_terminal_timeout(spv_get(args, "timeout"));
	if (!*workdir)
		workdir = NULL;

	if (!timeout_val) {
		text = tools_tool_error(sp_fmt("Foreground timeout %ss exceeds the maximum of %ds.",
					       spv_to_str(spv_get(args, "timeout")),
					       TOOLS_TERMINAL_MAX_TIMEOUT),
					NULL);
		*record = ToolRecord::create(call_id, "terminal", args, text, false);
		(*record)->command = command;

		return text;
	}
	timeout = spv_as_int(timeout_val, TOOLS_TERMINAL_DEFAULT_TIMEOUT);

	/*
	 * An explicit workdir, else the session's recorded cwd, else the
	 * workspace root. The shell starts where the last command finished (or
	 * above it, once deleted), and a relative workdir is resolved from there.
	 */

	start = tools_usable_dir(spv_truthy(spv_get(session, "last"))
					 ? spv_as_str(spv_get(session, "last"))
					 : host->workspace_root);
	if (workdir)
		cwd = workdir;
	else if (spv_truthy(spv_get(session, "cwd")))
		cwd = spv_as_str(spv_get(session, "cwd"));
	else
		cwd = host->workspace_root;

	if (workdir) {
		refusal = tools_workdir_refusal(workdir);

		if (!refusal) {
			char *target = sp_path_join(start, sp_path_expanduser(workdir), NULL);

			if (!host->resolve_workdir(sp_path_normpath(target), &refusal) &&
			    sp_err())
				return NULL;
		}

		if (refusal && *refusal) {
			text = tools_terminal_blocked(refusal);
			*record = ToolRecord::create(call_id, "terminal", args, text, false);
			(*record)->refused = true;
			(*record)->command = command;

			return text;
		}
	}

	/*
	 * The starting directory is the requested cd target, not the final
	 * directory printed by a command. Tilde depends on the command's HOME;
	 * that ambiguous case is not compared.
	 */

	if (!sp_startswith(cwd, "~")) {
		char *target = sp_path_join(start, cwd, NULL);
		char *material;

		at_root = sp_streq(realpath_quiet(target), realpath_quiet(host->workspace_root));
		material = sp_json_dumps(spv_list_of(3, spv_str(command), spv_str(target),
						     spv_int(timeout)));
		key = causal_fingerprint(material);
	}
	carried = spv_str_or(spv_get(session, "env"), "");
	if (*carried)
		env_key = causal_fingerprint(carried);

	script = tools_session_script(command, cwd, carried, timeout, start);
	outcome = host->run_command(command, script, timeout + 15,
				   TOOLS_MAX_OUTPUT_CHARS + 30000);
	if (!outcome)
		return NULL;

	/*
	 * A completed session snapshot establishes that the shell reached its
	 * post-command bookkeeping. A wrapper or cd failure, a cancellation or a
	 * missing snapshot cannot establish a comparable command observation.
	 */

	if (sp_streq(outcome->status, "ok"))
		parsed = tools_parse_session(outcome->output);
	text = tools_terminal_from_outcome(command, outcome, session, host->workspace_root,
					   timeout, workdir, &exit_code, &timed_out);
	if (!text)
		return NULL;

	executed = parsed && *parsed->cwd && exit_code >= 0 && !timed_out;
	*record = ToolRecord::create(call_id, "terminal", args, text,
				  sp_streq(outcome->status, "ok") && exit_code == 0);
	(*record)->refused = sp_streq(outcome->status, "denied");
	(*record)->command = command;
	(*record)->exit_code = spv_int(exit_code);
	(*record)->timed_out = timed_out;
	(*record)->metadata = spv_dict_of("causal_command_key", spv_str(key),
					  "causal_env_key", spv_str(env_key),
					  "causal_at_root", spv_bool(at_root),
					  "causal_executed", spv_bool(executed), NULL);

	return text;
}

/**
 * @brief A read-only web call, through the host.
 *
 * @param host     Control plane.
 * @param call_id  Identifier of the call.
 * @param name     "search_internet" or "fetch_url".
 * @param args     Dict of the call's arguments.
 * @param record   Receives the record.
 * @return What the model reads; NULL with a pending error.
 */

static const char *web(Host *host, const char *call_id, const char *name, sp_val *args,
		       ToolRecord **record)
{
	bool search = sp_streq(name, "search_internet");
	const char *required = search ? "query" : "url";
	Set *allowed = search ? Set::of("query", NULL)
					: Set::of("url", "pages", NULL);
	Strv *keys = spv_keys(args);
	sp_val *value = spv_get(args, required);
	const char *text, *status;
	bool extra = false;
	size_t i;

	for (i = 0; i < keys->len; i++)
		if (!Set::has(allowed, keys->items[i]))
			extra = true;

	if (extra || !spv_is_str(value) || !*sp_strip(spv_as_str(value)))
		return refused(name, args, call_id, "invalid read-only web arguments", record);
	if (!host->has_web())
		return refused(name, args, call_id, "web access unavailable", record);

	text = host->web(name, args, &status);
	if (!text)
		return NULL;
	if (!status)
		status = "";

	*record = ToolRecord::create(call_id, name, args, text,
				  sp_streq(status, "ok") || sp_streq(status, "cached"));
	(*record)->refused = sp_streq(status, "denied");
	(*record)->timed_out = sp_streq(status, "timeout");
	(*record)->metadata = spv_dict_of("source", spv_str("external_web"),
					  "web_status", spv_str(status), NULL);

	return text;
}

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

const char *dispatch_search_internet(Host *host, sp_val *state, const char *call_id,
				     sp_val *args, ToolRecord **record)
{
	return web(host, call_id, "search_internet", args, record);
}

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

const char *dispatch_fetch_url(Host *host, sp_val *state, const char *call_id,
			       sp_val *args, ToolRecord **record)
{
	return web(host, call_id, "fetch_url", args, record);
}

/*
 * Browser actions belong to the controller, including its capability,
 * turn restriction, confirmation and MCP allowlist checks.
 */
static const char *browser(Host *host, const char *call_id, const char *name,
			   sp_val *args, ToolRecord **record)
{
	bool list = sp_streq(name, "browser_list");
	sp_val *tool = spv_is_dict(args) ? spv_get(args, "name") : NULL;
	const char *text, *status;

	if (!spv_is_dict(args) ||
	    (list ? spv_len(args) != 0 :
		    (spv_len(args) != 2 || !spv_is_str(tool) ||
		     !*sp_strip(spv_as_str(tool)) ||
		     !spv_is_dict(spv_get(args, "arguments")))))
		return refused(name, args, call_id, "invalid browser arguments", record);

	text = host->browser(name, args, &status);
	if (!text)
		return NULL;

	status = sp_or(status, "");
	*record = ToolRecord::create(call_id, name, args, text, sp_streq(status, "ok"));
	(*record)->refused = sp_streq(status, "denied");
	(*record)->timed_out = sp_streq(status, "timeout");
	(*record)->metadata = spv_dict_of("source", spv_str("external_browser"),
					  "browser_status", spv_str(status), NULL);
	return text;
}

static const char *dispatch_browser_list(Host *host, sp_val *state, const char *call_id,
					sp_val *args, ToolRecord **record)
{
	return browser(host, call_id, "browser_list", args, record);
}

static const char *dispatch_browser_call(Host *host, sp_val *state, const char *call_id,
					sp_val *args, ToolRecord **record)
{
	return browser(host, call_id, "browser_call", args, record);
}

/*
 * What an action needs is the extension's to judge, on the operator's side;
 * here only the shape is.
 */

static const char *dispatch_editor(Host *host, sp_val *state, const char *call_id,
				   sp_val *args, ToolRecord **record)
{
	const char *text, *status;

	if (!spv_is_dict(args) || sp_empty(spv_get_str(args, "action")))
		return refused("editor", args, call_id, "invalid editor arguments", record);

	text = host->browser("editor", args, &status);

	if (!text)
		return NULL;

	status = sp_or(status, "");
	*record = ToolRecord::create(call_id, "editor", args, text, sp_streq(status, "ok"));
	(*record)->refused = sp_streq(status, "denied");
	(*record)->metadata = spv_dict_of("source", spv_str("editor"), NULL);

	return text;
}

static const struct dispatch_handler handlers[] = {
	{ "search_internet", dispatch_search_internet },
	{ "fetch_url", dispatch_fetch_url },
	{ "browser_list", dispatch_browser_list },
	{ "browser_call", dispatch_browser_call },
	{ "editor", dispatch_editor },
	{ "read_file", dispatch_read_file },
	{ "search_files", dispatch_search_files },
	{ "patch", dispatch_patch },
	{ "write_file", dispatch_write_file },
	{ "delete_file", dispatch_delete_file },
	{ "terminal", dispatch_terminal },
};

/**
 * @brief The handler of one tool.
 *
 * @param name  Tool name; NULL gives NULL.
 * @return The handler; NULL when the core does not execute this tool.
 */

dispatch_handler_fn dispatch_handlers_get(const char *name)
{
	size_t i;

	if (!name)
		return NULL;
	for (i = 0; i < SP_ARRAY_LEN(handlers); i++)
		if (sp_streq(handlers[i].name, name))
			return handlers[i].run;

	return NULL;
}

static Map *arguments_map;
static pthread_once_t arguments_once = PTHREAD_ONCE_INIT;

/**
 * @brief Builds the table of the arguments each handler reads.
 */

static void arguments_init(void)
{
	Map *m = Map::create();

	m->set("read_file", Set::of("path", "offset", "limit", NULL));
	m->set("search_files", Set::of("pattern", "target", "path", "file_glob", "limit",
						"offset", "output_mode", "context", NULL));
	m->set("patch", Set::of("path", "old_string", "new_string", "replace_all", NULL));
	m->set("write_file", Set::of("path", "content", NULL));
	m->set("delete_file", Set::of("path", "reason", NULL));
	m->set("terminal", Set::of("command", "timeout", "workdir", NULL));
	m->set("search_internet", Set::of("query", NULL));
	m->set("fetch_url", Set::of("url", "pages", NULL));
	m->set("browser_list", Set::create());
	m->set("browser_call", Set::of("name", "arguments", NULL));
	m->set("editor", Set::of("action", "path", "line", "end_line", "symbol", "query",
				 "other", "name", "command", "args", "text", "key", "value",
				 "timeout", NULL));
	arguments_map = m;
}

/**
 * @brief Every argument each handler reads.
 *
 * A schema may declare nothing else: an argument the model is offered must
 * change what the tool does.
 *
 * @return A map from tool name to its `Set *` of argument names,
 *         which must not be modified.
 */

const Map *dispatch_arguments(void)
{
	pthread_once(&arguments_once, arguments_init);

	return arguments_map;
}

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

int dispatch_check_contract(const sp_val *tool_definitions)
{
	Strv *problems = Strv::create();
	sp_val *item;

	SPV_LIST_FOREACH(tool_definitions, item) {
		const sp_val *function = spv_has(item, "function") ? spv_get(item, "function")
								    : item;
		sp_val *name = spv_get(function, "name");
		const char *text = spv_to_str(name);
		Strv *declared, *unread;
		sp_val *parameters, *properties, *p;
		const Set *reads;
		size_t i;

		if (!spv_is_str(name) || !dispatch_handlers_get(spv_as_str(name))) {
			problems->push(sp_fmt("%s: no handler", text));
			continue;
		}

		parameters = spv_get(function, "parameters");
		properties = spv_truthy(parameters) ? spv_get(parameters, "properties") : NULL;
		declared = Strv::create();
		if (spv_is_dict(properties)) {
			declared = spv_keys(properties);
		} else if (spv_is_list(properties)) {
			SPV_LIST_FOREACH(properties, p)
				declared->push(spv_to_str(p));
		}

		reads = static_cast<const Set*>(dispatch_arguments()->get(text));
		unread = Strv::create();
		for (i = 0; i < declared->len; i++)
			if (!Set::has(reads, declared->items[i]))
				unread->push(declared->items[i]);
		unread = Strv::unique(unread);
		unread->sort();

		if (unread->len)
			problems->push(sp_fmt("%s: arguments no handler reads: %s", text,
						      sp_join(", ", unread)));
	}

	if (problems->len) {
		sp_raise(&dispatch_ToolContractError,
			 "tool surface not executable by the agent core -- %s",
			 sp_join("; ", problems));

		return -1;
	}

	return 0;
}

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

const char *dispatch_execute(Host *host, sp_val *state, const char *call_id,
			     const char *name, sp_val *arguments,
			     const Strv *available, ToolRecord **record)
{
	const char *text, *bounded;

	*record = NULL;

	if (host->has_execute_tool()) {
		/*
		 * The host owns the whole call: authorisation, execution and the
		 * record. A prepared seam toward router-executed coding calls; no
		 * live host supplies it yet, so the sequence below stays
		 * authoritative.
		 */

		text = host->execute_tool(state, call_id, name, arguments, available, record);
		if (!text)
			return NULL;
	} else {
		const char *refusal;
		dispatch_handler_fn handler = dispatch_handlers_get(name);

		if (!handler || !available->contains(name)) {
			char *message;

			message = sp_fmt("Tool '%s' does not exist. Available tools: %s", name,
					 sp_join(", ", available));
			text = tools_tool_error(message, NULL);
			*record = ToolRecord::create(call_id, name, arguments, text, false);
			(*record)->refused = true;
			host->after_tool(*record);

			return sp_err() ? NULL : text;
		}

		refusal = host->authorize(name, arguments);
		if (!refusal && sp_err())
			return NULL;

		if (refusal && *refusal) {
			text = refused(name, arguments, call_id, refusal, record);
		} else {
			text = handler(host, state, call_id, spv_copy(arguments), record);
			if (!text)
				return NULL;
		}
	}

	/* Every handler's result crosses the error-field cap on its way out. */

	bounded = tools_bound_json_error_result(text);
	if (!sp_streq(bounded, text)) {
		text = bounded;
		(*record)->result = bounded;
	}

	host->after_tool(*record);
	if (sp_err())
		return NULL;

	return text;
}
