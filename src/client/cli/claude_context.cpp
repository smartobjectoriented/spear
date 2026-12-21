/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What SPEARKA adds to every request, handed to Claude Code the same way: the
 * prompt hook, the session server that answers it, and spearka-knowledge.
 */

#include <client/cli/claude_context.h>

#include <unistd.h>

#include <client/cli/corpus_mcp.h>
#include <client/cli/corpus_registry.h>
#include <common/sp_fs.h>
#include <common/sp_net.h>
#include <common/sp_proc.h>
#include <common/sp_shlex.h>
#include <common/sp_thread.h>
#include <common/sp_time.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief Tells where a user's session server answers the hook.
 *
 * @return The socket's path, in the temporary directory, named after the user id.
 */

char *claude_context_socket_path(void)
{
	return sp_path_join(sp_fs_gettempdir(),
			    sp_fmt("spearka-context-%lld.sock", (long long)getuid()), NULL);
}

/**
 * @brief Names a workspace as SPEARKA does.
 *
 * A registered corpus is named by its name and rooted at its tree; any other
 * tree is "adhoc:<root>", rooted where it is.
 *
 * @param corpus        Corpus the directory is in, or NULL.
 * @param cwd           The directory; NULL or "" for the current one.
 * @param projects      The projects, {name: spec}.
 * @param workspace_id  Receives the workspace id.
 * @param root          Receives the resolved root.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when the corpus entry has no "path".
 */

int claude_context_workspace(const char *corpus, const char *cwd, const sp_val *projects,
			     char **workspace_id, char **root)
{
	if (!sp_empty(corpus) && spv_has(projects, corpus)) {
		sp_val *spec = spv_get(projects, corpus);

		if (!spv_has(spec, "path")) {
			sp_raise(&KeyError, "'path'");

			return -1;
		}

		*workspace_id = sp_strdup(corpus);
		*root = sp_path_realpath(spv_str_or(spv_get(spec, "path"), ""));

		return 0;
	}

	*root = sp_path_realpath(!sp_empty(cwd) ? cwd : ".");
	*workspace_id = sp_cat("adhoc:", *root, NULL);

	return 0;
}

/**
 * @brief Retrieves the passages of a prompt that fit in a given room.
 *
 * Whole passages only: the first that does not fit ends the list.
 *
 * @param index   The corpus index, or NULL.
 * @param prompt  The request.
 * @param corpus  Corpus to search, or NULL.
 * @param room    Characters available.
 * @return The headed passages; "" when the corpus has no index, nothing
 *         matched or nothing fits. NULL with a pending error on failure.
 */

char *claude_context_retrieved(CorpusIndex *index, const char *prompt,
			       const char *corpus, int64_t room)
{
	Strv *passages;
	char *context, *text;
	size_t sep_len = sp_cplen(CLAUDE_CONTEXT_SEPARATOR), len, i;
	int64_t kept = 0;

	if (!index || sp_empty(corpus) || !index->names()->contains(corpus))
		return sp_strdup("");

	context = index->context(prompt, corpus);
	if (!context)
		return NULL;

	if (!*sp_strip(context))
		return sp_strdup("");

	text = sp_fmt("%s\n\n%s\n", CLAUDE_CONTEXT_RETRIEVED_HEADER, CLAUDE_CONTEXT_RETRIEVED_NOTE);
	len = sp_cplen(text);
	passages = sp_split(context, CLAUDE_CONTEXT_SEPARATOR);

	for (i = 0; i < passages->len; i++) {
		size_t plen = sp_cplen(passages->items[i]);

		if ((int64_t)(len + sep_len + plen) > room)
			break;

		text = sp_cat(text, kept ? CLAUDE_CONTEXT_SEPARATOR : "\n", passages->items[i], NULL);
		len += (kept ? sep_len : 1) + plen;
		kept++;
	}

	return kept ? text : sp_strdup("");
}

/**
 * @brief Selects the workspace's active records for a prompt, as a turn does.
 *
 * @param prompt        The request.
 * @param workspace_id  The workspace.
 * @param root          Its root, against which the records are validated.
 * @return The selected records as text, possibly ""; NULL with a pending
 *         error on failure.
 * @exception Exception when the knowledge store cannot be opened or read.
 */

char *claude_context_knowledge(const char *prompt, const char *workspace_id, const char *root)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	KnowledgeStore *store;
	Vec *records;
	char *text = NULL;

	store = KnowledgeStore::create(workspace_knowledge_default_path(),
				    workspace_knowledge_default_common_path(), false, NULL, NULL);
	if (!store)
		return NULL;

	if (store->validate(workspace_id, root)) {
		records = store->list(workspace_id, active, 1);

		if (records)
			text = sp_strip(workspace_knowledge_select(records, prompt)->text);
	}

	store->close();

	return text;
}

/**
 * @brief Reports a failure on the standard error stream and clears it.
 */

static void report_failure(void)
{
	sp_eprint("spearka-chat claude context: %s: %s", sp_err_type()->name, sp_err_msg());
	sp_err_clear();
}

/**
 * @brief Builds everything a prompt is shown, as one text.
 *
 * The knowledge comes first: it is short, and what is cut is retrieval. A
 * part that fails is reported on the standard error stream and left out.
 *
 * @param index     The corpus index, or NULL.
 * @param prompt    The request.
 * @param cwd       Directory the request was made in; NULL for the current one.
 * @param projects  The projects, {name: spec}.
 * @return The text; "" when there is nothing to add.
 */

char *claude_context_compose(CorpusIndex *index, const char *prompt, const char *cwd,
			     const sp_val *projects)
{
	const char *corpus = corpus_registry_detect_project(projects, cwd);
	Strv *parts = Strv::create();
	char *workspace_id, *root, *text;
	int64_t used = 0;
	size_t i;

	if (claude_context_workspace(corpus, cwd, projects, &workspace_id, &root) < 0)
		text = NULL;
	else
		text = claude_context_knowledge(prompt, workspace_id, root);

	if (!text) {
		report_failure();
		text = (char*)"";
	}

	if (*text)
		parts->push(text);

	for (i = 0; i < parts->len; i++)
		used += (int64_t)sp_cplen(parts->items[i]) + 2;

	text = claude_context_retrieved(index, prompt, corpus, CLAUDE_CONTEXT_OUTPUT_CHARS - used);

	if (!text) {
		report_failure();
		text = (char*)"";
	}

	if (*text)
		parts->push(text);

	return sp_join("\n\n", parts);
}

/**
 * @brief What the server thread needs.
 */

struct server {
	CorpusIndex *index; /**< The corpus index. */
	const sp_val *projects;     /**< The projects, {name: spec}. */
	const char *path;           /**< The socket's path. */
};

/**
 * @brief Answers one connection: a JSON request, then the text.
 *
 * A request without prompt is another server asking whether this one lives,
 * and gets an empty answer.
 *
 * @param srv         The server.
 * @param connection  The connected socket.
 * @return 0; -1 with a pending error.
 */

static int answer_one(struct server *srv, int connection)
{
	const sp_val *cwd;
	sp_val *request, *prompt_val;
	const char *prompt, *text;
	char *raw;

	raw = sp_net_recv_all(connection, NULL);
	if (!raw)
		return -1;

	request = sp_json_loads(raw);
	if (sp_err())
		return -1;

	if (!spv_is_dict(request)) {
		sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
			 spv_is_list(request) ? "list" : "object");

		return -1;
	}

	prompt_val = spv_get(request, "prompt");
	prompt = spv_truthy(prompt_val) ? spv_to_str(prompt_val) : "";
	cwd = spv_get(request, "cwd");

	text = *prompt ? claude_context_compose(srv->index, prompt,
						spv_is_str(cwd) ? spv_as_str(cwd) : NULL,
						srv->projects) :
			 "";

	return sp_net_sendall(connection, text, strlen(text));
}

/**
 * @brief Body of the server thread: waits for the socket to be free, then serves.
 *
 * @param ctx  The struct server.
 */

static void server_loop(void *ctx)
{
	struct server *srv = static_cast<struct server*>(ctx);
	int listener;

	while (claude_context_ask(srv->path, spv_dict()))
		sp_sleep(CLAUDE_CONTEXT_TAKEOVER_SECONDS);

	if (sp_fs_unlink(srv->path, true) < 0)
		sp_err_clear();

	listener = sp_net_listen_unix(srv->path, 4);

	if (listener < 0) {
		sp_err_clear();

		return;
	}

	if (sp_fs_chmod(srv->path, 0600) < 0)
		sp_err_clear();

	for (;;) {
		int connection = sp_net_accept(listener, 0);

		if (connection < 0) {
			sp_err_clear();
			continue;
		}

		if (answer_one(srv, connection) < 0)
			report_failure();

		sp_net_close(connection);
	}
}

/**
 * @brief Body of the warm-up thread: one retrieval on the default corpus.
 *
 * @param ctx  The corpus index.
 */

static void warm_up(void *ctx)
{
	CorpusIndex *index = static_cast<CorpusIndex*>(ctx);

	if (!index->context("warm up", index->default_))
		sp_err_clear();
}

/**
 * @brief Starts answering the hook on the user's socket, from a thread.
 *
 * Returns at once; the thread serves until the process ends. One request per
 * connection: a JSON object, then the text. One server answers for all the
 * sessions of a user: a second one waits, and takes over when the first is
 * gone. A second thread runs a first retrieval on the default corpus, so the
 * first question does not wait for the embedder.
 *
 * @param index     The corpus index.
 * @param projects  The projects, {name: spec}.
 * @param path      Socket path; NULL for the user's own.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError when a thread cannot be started.
 */

int claude_context_serve(CorpusIndex *index, const sp_val *projects, const char *path)
{
	struct server *srv = SP_NEW(struct server);

	srv->index = index;
	srv->projects = projects;
	srv->path = path ? path : claude_context_socket_path();

	if (!Thread::spawn(server_loop, srv, NULL, true))
		return -1;

	/* The first question should not be the one that waits for the embedder. */

	if (!sp_empty(index->default_) && !Thread::spawn(warm_up, index, NULL, true))
		return -1;

	return 0;
}

/**
 * @brief Asks the session server.
 *
 * @param path     Socket path.
 * @param request  The request, a dict; an empty one only asks whether a
 *                 server lives.
 * @return The server's answer, possibly ""; NULL without a pending error
 *         when nobody answers at `path`.
 */

char *claude_context_ask(const char *path, const sp_val *request)
{
	char *body = sp_json_dumps(request);
	char *answer = NULL;
	int connection;

	connection = sp_net_connect_unix(path, CLAUDE_CONTEXT_ANSWER_TIMEOUT);

	if (connection >= 0) {
		if (sp_net_sendall(connection, body, strlen(body)) == 0 &&
		    sp_net_shutdown_write(connection) == 0)
			answer = sp_net_recv_all(connection, NULL);

		sp_net_close(connection);
	}

	if (!answer) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
	}

	return answer;
}

/**
 * @brief Gives the value following a flag, unless the flag is the last argument.
 *
 * @param argv  The arguments.
 * @param flag  The flag.
 * @return The value, or NULL.
 */

static const char *option(const Strv *argv, const char *flag)
{
	ssize_t at = Strv::index(argv, flag);

	return at >= 0 && (size_t)at + 1 < argv->len ? argv->items[at + 1] : NULL;
}

/**
 * @brief Builds the context without a session server.
 *
 * An index that cannot be opened leaves retrieval out.
 *
 * @param prompt  The request.
 * @param cwd     Directory it was made in.
 * @return The text; NULL with a pending error when the registry cannot be read.
 */

static char *alone(const char *prompt, const char *cwd)
{
	sp_val *projects = corpus_registry_load_projects();
	CorpusIndex *index;

	if (!projects)
		return NULL;

	index = CorpusIndex::create(NULL);

	if (!index) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
	}

	return claude_context_compose(index, prompt, cwd, projects);
}

/**
 * @brief Runs Claude Code's UserPromptSubmit hook.
 *
 * The event is read as JSON; the context is written followed by a newline.
 * It never fails a prompt: with nothing to add it writes nothing. `--socket
 * PATH` names another socket than the user's own.
 *
 * @param argv  The program's arguments, without its name.
 * @param in    Stream the event is read from.
 * @param out   Stream the context is written to.
 * @return The exit status, always 0.
 */

int claude_context_hook(const Strv *argv, FILE *in, FILE *out)
{
	struct sp_bytes *raw = sp_file_read_all(in);
	const char *input = raw && raw->len ? sp_strndup((const char *)raw->data, raw->len) : "{}";
	const char *socket, *cwd;
	sp_val *event, *request;
	char *prompt, *text;

	if (!raw)
		sp_err_clear();

	event = sp_json_loads(input);

	if (sp_err()) {
		sp_err_clear();
		event = spv_dict();
	}

	/* The hook never fails a prompt: an event that is no object adds nothing. */

	if (!spv_is_dict(event))
		event = spv_dict();

	prompt = const_cast<char*>(spv_truthy(spv_get(event, "prompt")) ? spv_to_str(spv_get(event, "prompt")) : "");
	prompt = sp_strip(prompt);

	if (!*prompt)
		return 0;

	cwd = spv_truthy(spv_get(event, "cwd")) ? spv_to_str(spv_get(event, "cwd")) : NULL;
	if (!cwd)
		cwd = sp_fs_getcwd();

	request = spv_dict_of("prompt", spv_str(prompt), "cwd", spv_str(cwd), NULL);
	socket = option(argv, "--socket");
	text = claude_context_ask(socket ? socket : claude_context_socket_path(), request);

	if (!text) {
		int saved;

		/*
		 * The search prints, and the hook's stdout is read as context:
		 * it is kept for the result alone.
		 */

		fflush(stdout);
		saved = sp_proc_dup(1);
		if (saved >= 0)
			sp_proc_dup2(2, 1);

		text = alone(prompt, cwd);

		if (!text) {
			report_failure();
			text = (char*)"";
		}

		fflush(stdout);

		if (saved >= 0) {
			sp_proc_dup2(saved, 1);
			close(saved);
		}

		sp_err_clear();
	}

	if (*text) {
		sp_file_write(out, sp_cat(text, "\n", NULL));
		sp_file_flush(out);
		sp_err_clear();
	}

	return 0;
}

/**
 * @brief Runs `spearka-knowledge` as SPEARKA's own turns have it.
 *
 * Works on the workspace of the tree the current directory is in.
 *
 * @param argv  The command's arguments, without its name.
 * @param out   Stream the answer is written to.
 * @return The command's exit status; -1 with a pending error on failure.
 * @exception Exception when the knowledge store cannot be opened.
 */

int claude_context_knowledge_command(const Strv *argv, FILE *out)
{
	KnowledgeStore *store;
	Strv *command;
	sp_val *projects;
	char *workspace_id, *root;
	const char *cwd, *text = NULL;
	int64_t code;

	projects = corpus_registry_load_projects();
	if (!projects)
		return -1;

	cwd = sp_fs_getcwd();
	if (!cwd)
		return -1;

	if (claude_context_workspace(corpus_registry_detect_project(projects, NULL), cwd, projects,
				     &workspace_id, &root) < 0)
		return -1;

	store = KnowledgeStore::create(workspace_knowledge_default_path(),
				    workspace_knowledge_default_common_path(), false, NULL, NULL);
	if (!store)
		return -1;

	command = Strv::of(WORKSPACE_KNOWLEDGE_COMMAND, NULL);
	command->extend(argv);
	code = (WorkspaceKnowledgeDoor::create(store, workspace_id))->run(
					    sp_shlex_join(command), &text);
	store->close();

	if (code < 0)
		return -1;

	if (sp_file_write(out, sp_cat(text, "\n", NULL)) < 0)
		return -1;

	return (int)code;
}

/**
 * @brief Entry point of spearka-chat claude context.
 *
 * A first argument "knowledge" runs the knowledge command with the rest;
 * anything else runs the hook on the standard streams.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status.
 */

int claude_context_main(int argc, char **argv)
{
	Strv *args = Strv::slice(sp_app_argv(), 1, INT64_MAX);
	int code;

	if (args->len && sp_streq(args->items[0], "knowledge")) {
		code = claude_context_knowledge_command(Strv::slice(args, 1, INT64_MAX), stdout);
		fflush(stdout);

		if (code < 0) {
			sp_eprint("%s", sp_err_format());

			return 1;
		}

		return code;
	}

	if (sp_app_help(argc, argv,
			"[--socket PATH] | knowledge ARG...\n"
			"\n"
			"Without knowledge, answers the UserPromptSubmit hook: the event on the\n"
			"standard input, what SPEARKA adds to the request on the standard output.\n"
			"knowledge runs spearka-knowledge on the workspace of the current\n"
			"directory."))
		return 0;

	return claude_context_hook(args, stdin, stdout);
}
