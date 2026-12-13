/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The corpus index as an MCP server: the stdio transport, tools only.
 *
 * SPEAR's retrieval is reachable here by any MCP client, so an assistant that
 * is not SPEAR searches the same index SPEAR does. stdio is the only
 * transport, on purpose: the server holds private source, and the client
 * starts it through whatever already carries authentication and encryption,
 * ssh included. The one exception is local: with --context the server also
 * answers Claude Code's prompt hook on a socket private to the user
 * (cli/claude_context.h).
 *
 * Two tools: `list_corpora` and `search_corpus`. Paths in a result are
 * relative to the root of the corpus that was asked for.
 */

#ifndef CLI_CORPUS_MCP_H
#define CLI_CORPUS_MCP_H

#include <pthread.h>

#include <common/sp.h>

struct layered_index;

/**
 * @brief Name the server announces in its initialize answer.
 */

#define CORPUS_MCP_SERVER_NAME "spear-corpus"

/**
 * @brief Default breadth of a search.
 */

#define CORPUS_MCP_TOP_K 8

/**
 * @brief Largest breadth a client may ask for.
 */

#define CORPUS_MCP_TOP_K_MAX 20

/**
 * @brief Characters a search result holds at most.
 */

#define CORPUS_MCP_MAX_CHARS 12000

/**
 * @brief JSON-RPC code: the line is not JSON.
 */

#define CORPUS_MCP_PARSE_ERROR (-32700)

/**
 * @brief JSON-RPC code: the message is not a JSON-RPC 2.0 request.
 */

#define CORPUS_MCP_INVALID_REQUEST (-32600)

/**
 * @brief JSON-RPC code: the method is not served.
 */

#define CORPUS_MCP_METHOD_NOT_FOUND (-32601)

/**
 * @brief JSON-RPC code: the parameters are not an object.
 */

#define CORPUS_MCP_INVALID_PARAMS (-32602)

/**
 * @brief A failure the client's model should read and act on.
 */

SP_EXC_DECLARE(corpus_mcp_ToolError);

/**
 * @brief The registered corpora that have an index, and how to search one.
 */

struct corpus_index {
	sp_val *projects;             /**< The registry, {name: spec}. */
	struct layered_index *client; /**< The vector store. */
	struct sp_map *collections;   /**< Corpus name -> struct vector_collection *, NULL
				       *   for a corpus without index; filled on demand. */
	pthread_mutex_t lock;         /**< Serialises searches across threads. */
	const char *default_;         /**< Corpus searched when a call names none, or NULL. */
};

/**
 * @brief Lists the protocol versions the server speaks, newest first.
 *
 * A client asking for a version not listed is answered with the first one.
 *
 * @return The versions.
 */

const struct sp_strv *corpus_mcp_protocol_versions(void);

/**
 * @brief Describes the tools the server offers.
 *
 * @return A list of two tool definitions, each a dict with "name",
 *         "description" and "inputSchema".
 */

sp_val *corpus_mcp_tools(void);

/**
 * @brief Reads the registry and opens the vector store.
 *
 * @param default_  Corpus searched when a call names none, or NULL.
 * @return The index; NULL with a pending error on failure.
 * @exception Exception when the vector store cannot be opened.
 */

struct corpus_index *corpus_index_new(const char *default_);

/**
 * @brief Lists the registered corpora that have an index.
 *
 * @param self  The index.
 * @return Their names, sorted.
 */

struct sp_strv *corpus_index_names(struct corpus_index *self);

/**
 * @brief Describes each indexed corpus on one line.
 *
 * A line gives the name, the number of chunks, the indexed corpora searched
 * along with it, and marks the default one.
 *
 * @param self  The index.
 * @return The lines, or "(no indexed corpus)"; NULL with a pending error on
 *         failure.
 */

char *corpus_index_describe(struct corpus_index *self);

/**
 * @brief Searches a corpus and the ones attached to it.
 *
 * @param self    The index.
 * @param query   What to look for.
 * @param corpus  Corpus name; NULL for the default one, or the only one.
 * @param top_k   Breadth of the search (CORPUS_MCP_TOP_K by default).
 * @return The matching chunks, cut at CORPUS_MCP_MAX_CHARS characters, or
 *         "(no match)"; NULL with a pending error on failure.
 * @exception corpus_mcp_ToolError when no corpus can be chosen, or the named
 *            one has no index.
 */

char *corpus_index_search(struct corpus_index *self, const char *query, const char *corpus,
			  int64_t top_k);

/**
 * @brief Retrieves what a SPEAR turn retrieves for a request, unasked.
 *
 * The corpus and the ones attached to it, at the breadth a turn uses.
 *
 * @param self   The index.
 * @param query  The request.
 * @param name   Corpus name.
 * @return The retrieved chunks, "" when nothing matched; NULL with a pending
 *         error on failure.
 * @exception KeyError when the corpus is not registered.
 */

char *corpus_index_context(struct corpus_index *self, const char *query, const char *name);

/**
 * @brief Runs one tool and returns its text.
 *
 * @param index      The index.
 * @param name       The tool's name as the request gave it, of any kind.
 * @param arguments  The call's arguments.
 * @return The text; NULL with a pending error on failure.
 * @exception corpus_mcp_ToolError when the tool is unknown, the arguments are
 *            not an object or one of them is of the wrong kind, or the search
 *            cannot be served.
 */

char *corpus_mcp_call_tool(struct corpus_index *index, const sp_val *name,
			   const sp_val *arguments);

/**
 * @brief Answers one JSON-RPC message.
 *
 * Serves initialize, ping, tools/list and tools/call. A failing tool is
 * answered with a result marked "isError", not with a protocol error.
 *
 * @param index    The index.
 * @param message  The decoded message, of any kind.
 * @return The response; NULL when the message gets none (a notification, or
 *         a response to a request this server never sends).
 */

sp_val *corpus_mcp_handle(struct corpus_index *index, const sp_val *message);

/**
 * @brief Answers newline-delimited JSON-RPC until the end of the input.
 *
 * Blank lines are skipped; a line that is not JSON is answered with a parse
 * error. Each response is written on one line and flushed.
 *
 * @param index  The index.
 * @param lines  Stream the requests are read from.
 * @param out    Stream the responses are written to.
 * @return 0 at the end of the input, -1 with a pending error.
 * @exception OSError when a response cannot be written.
 */

int corpus_mcp_serve(struct corpus_index *index, FILE *lines, FILE *out);

/**
 * @brief Entry point of the spear-mcp program.
 *
 * `--corpus NAME` (or SPEAR_MCP_CORPUS) sets the default corpus; without one
 * it is the corpus the server was started in, if indexed. `--context` also
 * answers the prompt hook on the user's socket. The standard output carries
 * the protocol alone: everything else printed by the process goes to the
 * standard error stream.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0, or 2 when --corpus has no value or names a
 *         corpus without index.
 */

int corpus_mcp_main(int argc, char **argv);

#endif
