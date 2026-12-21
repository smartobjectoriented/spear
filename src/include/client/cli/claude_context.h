/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What SPEARKA adds to every request, handed to Claude Code the same way.
 *
 * SPEARKA does not leave retrieval to the model: each request is searched in
 * the corpus index and shown with the knowledge recorded for the workspace.
 * Claude Code runs a hook on every prompt and reads what it prints, so the
 * hook prints that same text, built by the same functions:
 *
 *   ## Workspace knowledge    the workspace's active records, selected
 *   ## Retrieved Context      the passages of the index that match the prompt
 *
 * Loading the embedder for each prompt would cost seconds. The MCP server of
 * the session already has it, so it also answers on a socket (spearka-mcp
 * --context) and the hook asks it; without a server, the hook does the work
 * itself. What is printed stays under the size Claude Code reads in full:
 * passages are left out from the end, never cut.
 *
 *   spearka-chat claude context                                    the hook
 *   spearka-knowledge list | show <id> | propose '<json>'     the records
 */

#ifndef CLI_CLAUDE_CONTEXT_H
#define CLI_CLAUDE_CONTEXT_H

#include <common/sp.h>

class CorpusIndex;

/**
 * @brief Heading of the retrieved passages.
 */

#define CLAUDE_CONTEXT_RETRIEVED_HEADER "## Retrieved Context"

/**
 * @brief Sentence under that heading, saying what the passages are.
 */

#define CLAUDE_CONTEXT_RETRIEVED_NOTE                                               \
	"Passages of the indexed corpus that match this request, each headed by "   \
	"its path relative to the corpus root."

/**
 * @brief Seconds the hook waits for the session server's answer.
 */

#define CLAUDE_CONTEXT_ANSWER_TIMEOUT 120

/**
 * @brief Characters the hook prints at most.
 *
 * Claude Code shows a hook's output in full up to 10 000 characters, and only
 * its beginning past that.
 */

#define CLAUDE_CONTEXT_OUTPUT_CHARS 9500

/**
 * @brief Text between two retrieved passages.
 */

#define CLAUDE_CONTEXT_SEPARATOR "\n\n---\n\n"

/**
 * @brief Seconds a second server waits before asking again whether the first lives.
 */

#define CLAUDE_CONTEXT_TAKEOVER_SECONDS 20

/**
 * @brief Tells where a user's session server answers the hook.
 *
 * @return The socket's path, in the temporary directory, named after the user id.
 */

char *claude_context_socket_path(void);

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
			     char **workspace_id, char **root);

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
			       const char *corpus, int64_t room);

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

char *claude_context_knowledge(const char *prompt, const char *workspace_id, const char *root);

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
			     const sp_val *projects);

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

int claude_context_serve(CorpusIndex *index, const sp_val *projects, const char *path);

/**
 * @brief Asks the session server.
 *
 * @param path     Socket path.
 * @param request  The request, a dict; an empty one only asks whether a
 *                 server lives.
 * @return The server's answer, possibly ""; NULL without a pending error
 *         when nobody answers at `path`.
 */

char *claude_context_ask(const char *path, const sp_val *request);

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

int claude_context_hook(const Strv *argv, FILE *in, FILE *out);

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

int claude_context_knowledge_command(const Strv *argv, FILE *out);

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

int claude_context_main(int argc, char **argv);

#endif
