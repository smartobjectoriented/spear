/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The corpus index as an MCP server: the stdio transport, tools only.
 */

#include <client/cli/corpus_mcp.h>

#include <client/cli/claude_context.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/corpus_search.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>

SP_EXC_DEFINE(corpus_mcp_ToolError, Exception);

/**
 * @brief Lists the protocol versions the server speaks, newest first.
 *
 * A client asking for a version not listed is answered with the first one.
 *
 * @return The versions.
 */

const Strv *corpus_mcp_protocol_versions(void)
{
	static Strv *versions;

	if (!versions)
		versions = Strv::of("2025-06-18", "2025-03-26", "2024-11-05", NULL);

	return versions;
}

/**
 * @brief Describes the tools the server offers.
 *
 * @return A list of two tool definitions, each a dict with "name",
 *         "description" and "inputSchema".
 */

sp_val *corpus_mcp_tools(void)
{
	sp_val *list_corpora, *search_corpus, *properties;

	list_corpora = spv_dict_of(
		"name", spv_str("list_corpora"),
		"description", spv_str("List the indexed source corpora this server can search: "
				       "name, number of indexed chunks, and the corpora searched "
				       "along with it."),
		"inputSchema", spv_dict_of("type", spv_str("object"), "properties", spv_dict(),
					   "additionalProperties", spv_bool(false), NULL),
		NULL);

	properties = spv_dict_of(
		"query", spv_dict_of("type", spv_str("string"),
				     "description", spv_str("What to look for."), NULL),
		"corpus", spv_dict_of("type", spv_str("string"),
				      "description", spv_str("A name from list_corpora. Omit for "
							     "the server's default corpus."),
				      NULL),
		"top_k", spv_dict_of("type", spv_str("integer"), "minimum", spv_int(1),
				     "maximum", spv_int(CORPUS_MCP_TOP_K_MAX),
				     "description",
				     spv_str(sp_fmt("Breadth of the search (default %d); up to "
						    "twice as many chunks come back.",
						    CORPUS_MCP_TOP_K)),
				     NULL),
		NULL);

	search_corpus = spv_dict_of(
		"name", spv_str("search_corpus"),
		"description", spv_str("Search an indexed source corpus (code, build system, "
				       "documentation) and return the best matching chunks, each "
				       "headed by its file path relative to the corpus root. Ask "
				       "in natural language or name identifiers: an identifier in "
				       "the query is also matched literally, and its definition "
				       "ranks first. Use it to find where something is defined or "
				       "how it is done before reading files."),
		"inputSchema", spv_dict_of("type", spv_str("object"), "properties", properties,
					   "required", spv_list_of(1, spv_str("query")),
					   "additionalProperties", spv_bool(false), NULL),
		NULL);

	return spv_list_of(2, list_corpora, search_corpus);
}

/**
 * @brief Reads the registry and opens the vector store.
 *
 * @param default_  Corpus searched when a call names none, or NULL.
 * @return The index; NULL with a pending error on failure.
 * @exception Exception when the vector store cannot be opened.
 */

CorpusIndex *CorpusIndex::create(const char *default_)
{
	CorpusIndex *self = SP_NEW(CorpusIndex);

	self->projects = corpus_registry_load_projects();
	if (!self->projects)
		return NULL;

	self->client = corpus_search_db();
	if (!self->client)
		return NULL;

	self->collections = Map::create();
	pthread_mutex_init(&self->lock, NULL);
	self->default_ = default_;

	return self;
}

/**
 * @brief Opens the index of a corpus once and remembers it.
 *
 * Any failure, an unregistered name included, reads as no index.
 *
 * @param self  The index.
 * @param name  Corpus name.
 * @return The collection; NULL when the corpus has none.
 */

static VectorCollection *collection(CorpusIndex *self, const char *name)
{
	if (!self->collections->has(name)) {
		sp_val *spec = spv_get(self->projects, name);
		VectorCollection *found = NULL;

		if (spv_truthy(spec)) {
			const char *cname = corpus_search_collection_name_for(spec);

			found = cname ? self->client->get_collection(cname) : NULL;

			if (!found && sp_err_is(&Exception))
				sp_err_clear();
		}

		self->collections->set(name, found);
	}

	return static_cast<VectorCollection*>(self->collections->get(name));
}

/**
 * @brief Lists the indexed corpora searched along with one.
 *
 * @param self  The index.
 * @param name  Corpus name, registered.
 * @return Their names, in attachment order.
 */

static Strv *attached(CorpusIndex *self, const char *name)
{
	sp_val *spec = spv_get(self->projects, name);
	Strv *names = corpus_search_attached_corpus_names(spec, self->projects);
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; i < names->len; i++)
		if (!sp_streq(names->items[i], name) && collection(self, names->items[i]))
			out->push(names->items[i]);

	return out;
}

/**
 * @brief Lists the registered corpora that have an index.
 *
 * @return Their names, sorted.
 */

Strv *CorpusIndex::names()
{
	Strv *out = Strv::create();
	const char *name;
	sp_val *spec;

	SPV_DICT_FOREACH(this->projects, name, spec) {
		(void)spec;

		if (collection(this, name))
			out->push(name);
	}

	out->sort();

	return out;
}

/**
 * @brief Describes each indexed corpus on one line.
 *
 * A line gives the name, the number of chunks, the indexed corpora searched
 * along with it, and marks the default one.
 *
 * @return The lines, or "(no indexed corpus)"; NULL with a pending error on
 *         failure.
 */

char *CorpusIndex::describe()
{
	Strv *names = this->names();
	Strv *lines = Strv::create();
	size_t i;

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		int64_t count = VectorCollection::count(collection(this, name));
		Strv *others;
		char *line;

		if (count < 0)
			return NULL;

		line = sp_fmt("%s: %lld chunks", name, (long long)count);
		others = attached(this, name);

		if (others->len)
			line = sp_fmt("%s (searched with: %s)", line, sp_join(", ", others));

		if (sp_streq(name, this->default_))
			line = sp_cat(line, " [default]", NULL);

		lines->push(line);
	}

	return lines->len ? sp_join("\n", lines) : sp_strdup("(no indexed corpus)");
}

/**
 * @brief Builds the retrieval set of a corpus: itself and the ones searched with it.
 *
 * The attached corpora are addressed relative to the corpus root when they
 * sit below it, by their absolute path otherwise.
 *
 * @param self  The index.
 * @param name  Corpus name.
 * @return The corpora (CorpusSearchCorpus *); NULL with a pending
 *         error on failure.
 * @exception KeyError when the corpus is not registered or has no "path".
 */

static Vec *corpora(CorpusIndex *self, const char *name)
{
	sp_val *spec = spv_get(self->projects, name);
	Vec *out = Vec::create();
	Strv *others;
	const char *root;
	size_t i;

	if (!spv_has(self->projects, name)) {
		sp_raise(&KeyError, "%s", sp_repr(name));

		return NULL;
	}

	if (!spv_has(spec, "path")) {
		sp_raise(&KeyError, "'path'");

		return NULL;
	}

	root = sp_path_realpath(spv_str_or(spv_get(spec, "path"), ""));
	out->push(CorpusSearchCorpus::create(collection(self, name), ""));

	others = attached(self, name);

	for (i = 0; i < others->len; i++) {
		sp_val *other = spv_get(self->projects, others->items[i]);
		const char *path = sp_path_realpath(spv_str_or(spv_get(other, "path"), ""));
		bool inside = sp_startswith(path, sp_cat(sp_rstrip_chars(root, "/"), "/", NULL));

		out->push(CorpusSearchCorpus::create(collection(self, others->items[i]),
							  inside ? sp_path_relpath(path, root) :
								   path));
	}

	return out;
}

/**
 * @brief Runs a retrieval with the index's lock held.
 *
 * @param self   The index.
 * @param query  The question.
 * @param name   Corpus name.
 * @param top_k  Breadth of the search.
 * @return The retrieved chunks; NULL with a pending error on failure.
 */

static char *locked_retrieve(CorpusIndex *self, const char *query, const char *name,
			     int64_t top_k)
{
	Vec *set;
	char *context = NULL;

	pthread_mutex_lock(&self->lock);

	set = corpora(self, name);
	if (set)
		context = corpus_search_retrieve_context(set, query, top_k, NULL);

	pthread_mutex_unlock(&self->lock);

	return context;
}

/**
 * @brief Searches a corpus and the ones attached to it.
 *
 * @param query   What to look for.
 * @param corpus  Corpus name; NULL for the default one, or the only one.
 * @param top_k   Breadth of the search (CORPUS_MCP_TOP_K by default).
 * @return The matching chunks, cut at CORPUS_MCP_MAX_CHARS characters, or
 *         "(no match)"; NULL with a pending error on failure.
 * @exception corpus_mcp_ToolError when no corpus can be chosen, or the named
 *            one has no index.
 */

char *CorpusIndex::search(const char *query, const char *corpus, int64_t top_k)
{
	const char *name = !sp_empty(corpus) ? corpus : this->default_;
	char *context;

	if (sp_empty(name)) {
		Strv *names = this->names();

		if (names->len != 1) {
			sp_raise(&corpus_mcp_ToolError, "name a corpus: %s",
				 names->len ? sp_join(", ", names) : "none is indexed");

			return NULL;
		}

		name = names->items[0];
	}

	if (!collection(this, name)) {
		sp_raise(&corpus_mcp_ToolError, "no indexed corpus named '%s'; list_corpora names "
			"the ones there are", name);

		return NULL;
	}

	context = locked_retrieve(this, query, name, top_k);
	if (!context)
		return NULL;

	if (!*sp_strip(context))
		return sp_strdup("(no match)");

	if (sp_cplen(context) > CORPUS_MCP_MAX_CHARS)
		context = sp_cat(sp_cpslice(context, 0, CORPUS_MCP_MAX_CHARS),
				 "\n… (truncated; ask a narrower query)", NULL);

	return context;
}

/**
 * @brief Retrieves what a SPEARKA turn retrieves for a request, unasked.
 *
 * The corpus and the ones attached to it, at the breadth a turn uses.
 *
 * @param query  The request.
 * @param name   Corpus name.
 * @return The retrieved chunks, "" when nothing matched; NULL with a pending
 *         error on failure.
 * @exception KeyError when the corpus is not registered.
 */

char *CorpusIndex::context(const char *query, const char *name)
{
	return locked_retrieve(this, query, name, CORPUS_SEARCH_TOP_K);
}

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

char *corpus_mcp_call_tool(CorpusIndex *index, const sp_val *name,
			   const sp_val *arguments)
{
	const sp_val *query, *corpus, *top_k;
	int64_t k;

	if (!spv_is_dict(arguments)) {
		sp_raise(&corpus_mcp_ToolError, "arguments must be an object");

		return NULL;
	}

	if (spv_is_str(name) && sp_streq(spv_as_str(name), "list_corpora"))
		return index->describe();

	if (!spv_is_str(name) || !sp_streq(spv_as_str(name), "search_corpus")) {
		sp_raise(&corpus_mcp_ToolError, "unknown tool '%s'",
			 name ? spv_to_str(name) : "None");

		return NULL;
	}

	query = spv_get(arguments, "query");

	if (!spv_is_str(query) || !*sp_strip(spv_as_str(query))) {
		sp_raise(&corpus_mcp_ToolError, "query must be a non-empty string");

		return NULL;
	}

	corpus = spv_get(arguments, "corpus");

	if (corpus && !spv_is_str(corpus)) {
		sp_raise(&corpus_mcp_ToolError, "corpus must be a string");

		return NULL;
	}

	top_k = spv_has(arguments, "top_k") ? spv_get(arguments, "top_k") : NULL;

	if (!spv_has(arguments, "top_k")) {
		k = CORPUS_MCP_TOP_K;
	} else if (!spv_is_int(top_k)) {
		sp_raise(&corpus_mcp_ToolError, "top_k must be an integer");

		return NULL;
	} else {
		k = spv_as_int(top_k, CORPUS_MCP_TOP_K);
	}

	if (k > CORPUS_MCP_TOP_K_MAX)
		k = CORPUS_MCP_TOP_K_MAX;
	if (k < 1)
		k = 1;

	return index->search(spv_as_str(query),
				   corpus && *spv_as_str(corpus) ? spv_as_str(corpus) : NULL, k);
}

/**
 * @brief Wraps a tool's text as the result of a tools/call.
 *
 * @param text   The text.
 * @param error  Whether the call failed.
 * @return {"content": [{"type": "text", "text": text}], "isError": error}.
 */

static sp_val *content(const char *text, bool error)
{
	return spv_dict_of("content",
			   spv_list_of(1, spv_dict_of("type", spv_str("text"), "text",
						      spv_str(text), NULL)),
			   "isError", spv_bool(error), NULL);
}

/**
 * @brief Builds a JSON-RPC success response.
 *
 * @param ident   The request's id.
 * @param result  The result.
 * @return The response.
 */

static sp_val *result(const sp_val *ident, sp_val *result)
{
	return spv_dict_of("jsonrpc", spv_str("2.0"), "id", spv_copy(ident), "result", result,
			   NULL);
}

/**
 * @brief Builds a JSON-RPC error response.
 *
 * @param ident  The request's id; NULL for null.
 * @param code   The error code.
 * @param text   The error message.
 * @return The response.
 */

static sp_val *error(const sp_val *ident, int64_t code, const char *text)
{
	return spv_dict_of("jsonrpc", spv_str("2.0"), "id", ident ? spv_copy(ident) : NULL,
			   "error", spv_dict_of("code", spv_int(code), "message", spv_str(text),
						NULL),
			   NULL);
}

/**
 * @brief Gives the version the server announces.
 *
 * @return "0": the settings declare no version.
 */

static const char *version(void)
{
	return "0";
}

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

sp_val *corpus_mcp_handle(CorpusIndex *index, const sp_val *message)
{
	const sp_val *method, *ident, *params;
	const char *m;

	if (!spv_is_dict(message) || !spv_is_str(spv_get(message, "jsonrpc")) ||
	    !sp_streq(spv_as_str(spv_get(message, "jsonrpc")), "2.0"))
		return error(NULL, CORPUS_MCP_INVALID_REQUEST, "not a JSON-RPC 2.0 message");

	method = spv_get(message, "method");
	ident = spv_get(message, "id");
	params = spv_get(message, "params");

	if (!spv_truthy(params))
		params = spv_dict();

	/*
	 * No id: a notification, which is never answered, nor is a response to
	 * a request this server never sends.
	 */

	if (!ident || !spv_is_str(method))
		return NULL;

	if (!spv_is_dict(params))
		return error(ident, CORPUS_MCP_INVALID_PARAMS, "params must be an object");

	m = spv_as_str(method);

	if (sp_streq(m, "initialize")) {
		const sp_val *asked = spv_get(params, "protocolVersion");
		const char *chosen = corpus_mcp_protocol_versions()->items[0];

		if (spv_is_str(asked) &&
		    corpus_mcp_protocol_versions()->contains(spv_as_str(asked)))
			chosen = spv_as_str(asked);

		return result(ident, spv_dict_of(
				     "protocolVersion", spv_str(chosen),
				     "capabilities", spv_dict_of("tools", spv_dict(), NULL),
				     "serverInfo", spv_dict_of("name", spv_str(CORPUS_MCP_SERVER_NAME),
							       "version", spv_str(version()), NULL),
				     NULL));
	}

	if (sp_streq(m, "ping"))
		return result(ident, spv_dict());

	if (sp_streq(m, "tools/list"))
		return result(ident, spv_dict_of("tools", corpus_mcp_tools(), NULL));

	if (sp_streq(m, "tools/call")) {
		sp_val *arguments = spv_get(params, "arguments");
		char *text;

		if (!spv_truthy(arguments))
			arguments = spv_dict();

		text = corpus_mcp_call_tool(index, spv_get(params, "name"), arguments);

		if (!text) {
			const char *shown;

			if (sp_err_is(&corpus_mcp_ToolError))
				shown = sp_err_msg();
			else
				shown = sp_fmt("corpus search failed: %s: %s", sp_err_type()->name,
					       sp_err_msg());

			sp_err_clear();

			return result(ident, content(shown, true));
		}

		return result(ident, content(text, false));
	}

	return error(ident, CORPUS_MCP_METHOD_NOT_FOUND, sp_fmt("method not found: %s", m));
}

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

int corpus_mcp_serve(CorpusIndex *index, FILE *lines, FILE *out)
{
	char *line;

	while ((line = sp_file_readline(lines))) {
		sp_val *message, *response;

		line = sp_strip(line);

		if (!*line)
			continue;

		message = sp_json_loads(line);

		if (sp_err()) {
			if (!sp_err_is(&ValueError))
				return -1;

			sp_err_clear();
			response = error(NULL, CORPUS_MCP_PARSE_ERROR, "not JSON");
		} else {
			response = corpus_mcp_handle(index, message);
		}

		if (response) {
			if (sp_file_write(out, sp_cat(sp_json_dumps_ex(response, SP_JSON_UNICODE, -1),
						      "\n", NULL)) < 0 ||
			    sp_file_flush(out) < 0)
				return -1;
		}
	}

	return sp_err() ? -1 : 0;
}

/**
 * @brief Entry point of the spearka-mcp program.
 *
 * `--corpus NAME` (or SPEARKA_MCP_CORPUS) sets the default corpus; without one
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

int corpus_mcp_main(int argc, char **argv)
{
	const Strv *args = Strv::slice(sp_app_argv(), 1, INT64_MAX);
	const char *dflt = sp_env_get("SPEARKA_MCP_CORPUS", NULL);
	CorpusIndex *index;
	Strv *names;
	ssize_t at;
	FILE *out;
	int fd;

	if (sp_app_help(argc, argv,
			"[--corpus NAME] [--context]\n"
			"\n"
			"Serves the corpus index as an MCP server on the standard streams.\n"
			"--context also answers the prompt hook on the user's socket."))
		return 0;

	at = Strv::index(args, "--corpus");

	if (at >= 0) {
		if ((size_t)at + 1 >= args->len) {
			sp_eprint("spearka-mcp: --corpus needs a name");

			return 2;
		}

		dflt = args->items[at + 1];
	}

	if (sp_empty(dflt))
		dflt = NULL;

	/*
	 * stdout carries the protocol and nothing else. The retrieval code
	 * prints, so it gets stderr, at the descriptor.
	 */

	fflush(stdout);
	fd = sp_proc_dup(1);
	out = fd < 0 ? NULL : fdopen(fd, "w");

	if (!out || sp_proc_dup2(2, 1) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	index = CorpusIndex::create(dflt);

	if (!index) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	names = index->names();

	if (dflt && !names->contains(dflt)) {
		sp_eprint("spearka-mcp: no indexed corpus named '%s' (indexed: %s)", dflt,
			  names->len ? sp_join(", ", names) : "none");

		return 2;
	}

	/*
	 * Nobody named a corpus: the one the server was started in, if it is
	 * indexed, so that one registration serves whatever tree a session opens.
	 */

	if (!dflt) {
		const char *here = corpus_registry_detect_project(index->projects, NULL);

		index->default_ = here && names->contains(here) ? here : NULL;
	}

	if (args->contains("--context") &&
	    claude_context_serve(index, index->projects, NULL) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	if (corpus_mcp_serve(index, stdin, out) < 0) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	return 0;
}
