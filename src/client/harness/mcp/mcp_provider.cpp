/* SPDX-License-Identifier: Apache-2.0 */
/*
 * MCP as a capability provider: the stdio transport, tools only.
 *
 * initialize, tools/list (paginated) and tools/call, as newline-delimited
 * JSON-RPC 2.0 over the server's stdin and stdout. One protocol version is
 * spoken; a server that answers with another is refused.
 */

#include <client/harness/mcp/mcp_provider.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_thread.h>

#include <client/harness/capabilities.h>

/* A markdown link to a file, as a server cites the files it wrote. */

#define LINK "\\]\\(([^)\\s]+)\\)"

/**
 * @brief The server process, its reader thread and the request state.
 */

struct mcp_provider_io {
	Popen *process; /**< The running server; NULL before the first start. */
	Thread *reader; /**< Thread feeding lines from the server's stdout. */
	Queue *lines;   /**< char * lines; NULL once the server closed stdout. */
	Lock *lock;     /**< Held for one request and its answer. */
	int64_t next;             /**< Id of the last request sent. */
	Vec *listed;    /**< CapabilitiesCapability *; NULL until listed. */
};

/**
 * @brief What the reader thread reads from and feeds.
 */

struct reader_job {
	Popen *process;
	Queue *lines;
};

/**
 * @brief How this client names itself to a server.
 *
 * @return The clientInfo dict: {"name": "spear", "version": "1"}.
 */

sp_val *McpProvider::client()
{
	return spv_dict_of("name", spv_str("spear"), "version", spv_str("1"), NULL);
}

/**
 * @brief Builds a provider; the server starts at the first listing or call.
 *
 * @param config  The registration.
 * @param cwd     Directory the server starts in; NULL inherits the current one.
 * @return The provider.
 */

McpProvider *McpProvider::create(const ProviderConfig *config, const char *cwd)
{
	McpProvider *self = SP_NEW(McpProvider);

	self->config = config;
	self->id = config->id;
	self->cwd = cwd;
	self->skipped = Strv::create();
	self->io = SP_NEW(struct mcp_provider_io);
	self->io->lines = Queue::create();
	self->io->lock = Lock::create();

	return self;
}

/**
 * @brief Whether the server process is running.
 *
 * @param self  The provider.
 * @return true when a server was started and has not exited.
 */

static bool running(McpProvider *self)
{
	return self->io->process && !Popen::poll(self->io->process);
}

static sp_val *request(McpProvider *self, const char *method, sp_val *params);
static int send_message(McpProvider *self, const sp_val *message);
static void reader(void *ctx);

/**
 * @brief Starts the server and initialises the session, unless it runs already.
 *
 * @param self  The provider.
 * @return 0; -1 with a pending error.
 * @exception CapabilityUnavailable when the server cannot start or is gone.
 * @exception CapabilityTimeout when it does not answer in time.
 * @exception CapabilityProtocolError when it speaks another protocol version.
 * @exception CapabilityError when it answers the initialisation with an error.
 */

static int start(McpProvider *self)
{
	struct sp_proc_opts opts = { 0 };
	struct reader_job *job;
	sp_val *environment, *pair, *answer;

	if (running(self))
		return 0;

	self->io->listed = NULL;
	environment = spv_dict_of("PATH", spv_str(sp_env_get("PATH", "/usr/bin:/bin")),
				  "HOME", spv_str(sp_env_get("HOME", "/")), NULL);

	SPV_LIST_FOREACH(self->config->env, pair)
		spv_set(environment, spv_to_str(spv_at(pair, 0)), spv_at(pair, 1));

	opts.cwd = self->cwd;
	opts.env = sp_env_to_envp(environment);
	opts.stdin_mode = SP_PROC_PIPE;
	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_DEVNULL;
	opts.text = true;
	self->io->process = Popen::create(self->config->command, &opts);

	if (!self->io->process) {
		if (sp_err_is(&OSError)) {
			const char *kind = sp_err_type()->name;

			sp_err_clear();
			sp_raise(&CapabilityUnavailable, "%s: the server could not start (%s)",
				 self->id, kind);
		}

		return -1;
	}

	self->io->lines = Queue::create();
	job = SP_NEW(struct reader_job);
	job->process = self->io->process;
	job->lines = self->io->lines;
	self->io->reader = Thread::spawn(reader, job, NULL, true);

	if (!self->io->reader)
		return -1;

	answer = request(self, "initialize",
			 spv_dict_of("protocolVersion", spv_str(MCP_PROVIDER_PROTOCOL_VERSION),
				     "capabilities", spv_dict(), "clientInfo",
				     McpProvider::client(), NULL));

	if (!answer)
		return -1;

	if (!spv_eq(spv_get(answer, "protocolVersion"), spv_str(MCP_PROVIDER_PROTOCOL_VERSION))) {
		self->close();
		sp_raise(&CapabilityProtocolError, "%s: the server speaks MCP %s; SPEAR speaks %s",
			 self->id, spv_repr(spv_get(answer, "protocolVersion")),
			 MCP_PROVIDER_PROTOCOL_VERSION);

		return -1;
	}

	return send_message(self, spv_dict_of("jsonrpc", spv_str("2.0"), "method",
					      spv_str("notifications/initialized"), NULL));
}

/**
 * @brief Feeds every line the server writes to a queue, then NULL at its end.
 *
 * A line that is not UTF-8 ends the thread without the final NULL, as an
 * unreadable stream does.
 *
 * @param ctx  The struct reader_job.
 */

static void reader(void *ctx)
{
	struct reader_job *job = static_cast<struct reader_job*>(ctx);
	char *line;

	while ((line = Popen::stdout_readline(job->process)))
		Queue::put(job->lines, line);

	if (sp_err()) {
		sp_err_clear();

		return;
	}

	Queue::put(job->lines, NULL);
}

/**
 * @brief Writes one JSON-RPC message to the server.
 *
 * @param self     The provider.
 * @param message  The message.
 * @return 0; -1 with a pending error.
 * @exception CapabilityUnavailable when the server no longer reads.
 */

static int send_message(McpProvider *self, const sp_val *message)
{
	char *line = sp_cat(sp_json_dumps(message), "\n", NULL);

	if (self->io->process->stdin_write(line, strlen(line)) < 0) {
		if (sp_err_is(&OSError) || sp_err_is(&ValueError)) {
			sp_err_clear();
			sp_raise(&CapabilityUnavailable, "%s: the server is gone", self->id);
		}

		return -1;
	}

	return 0;
}

/**
 * @brief Name of a value's type, as an error about it names it.
 *
 * @param value  The value.
 * @return "str", "int", "NoneType" and the like.
 */

static const char *type_name(const sp_val *value)
{
	if (spv_is_none(value))
		return "NoneType";

	if (spv_is_bool(value))
		return "bool";

	if (spv_is_int(value))
		return "int";

	if (spv_is_float(value))
		return "float";

	if (spv_is_str(value))
		return "str";

	if (spv_is_list(value))
		return "list";

	return "dict";
}

/**
 * @brief Sends one request and waits for its answer.
 *
 * Lines that are not JSON-RPC messages, notifications and stray answers are
 * passed over.
 *
 * @param self    The provider.
 * @param method  The method.
 * @param params  Its parameters.
 * @return The result object; NULL with a pending error.
 * @exception CapabilityUnavailable when the server is gone.
 * @exception CapabilityTimeout when it does not answer in time.
 * @exception CapabilityError when it answers with an error.
 * @exception CapabilityProtocolError when the answer holds no result object.
 */

static sp_val *request(McpProvider *self, const char *method, sp_val *params)
{
	struct mcp_provider_io *io = self->io;
	sp_val *outcome = NULL;
	int64_t request_id;

	Lock::acquire(io->lock);
	request_id = ++io->next;

	if (send_message(self, spv_dict_of("jsonrpc", spv_str("2.0"), "id", spv_int(request_id),
					   "method", spv_str(method), "params", params,
					   NULL)) < 0)
		goto out;

	for (;;) {
		void *item = NULL;
		sp_val *message, *error, *result;
		const sp_val *said;

		if (!Queue::get(io->lines, self->config->timeout, &item)) {
			if (sp_err())
				goto out;

			self->close();
			sp_raise(&CapabilityTimeout, "%s: no answer to %s within %g s", self->id,
				 method, self->config->timeout);
			goto out;
		}

		if (!item) {
			self->close();
			sp_raise(&CapabilityUnavailable, "%s: the server closed the connection",
				 self->id);
			goto out;
		}

		message = sp_json_loads(static_cast<const char*>(item));

		/* Not a JSON-RPC message: logging. */

		if (sp_err()) {
			if (!sp_err_is(&ValueError))
				goto out;

			sp_err_clear();
			continue;
		}

		/* A notification, or a stray answer. */

		if (!spv_is_dict(message) || !spv_eq(spv_get(message, "id"), spv_int(request_id)))
			continue;

		if (spv_has(message, "error")) {
			error = spv_get(message, "error");

			if (!spv_truthy(error))
				error = spv_dict();

			/* An error that is not an object is its own message. */

			said = spv_is_dict(error) && spv_has(error, "message")
				       ? spv_get(error, "message")
				       : error;
			sp_raise(&CapabilityError, "%s: %s failed: %s", self->id, method,
				 sp_cpslice(spv_to_str(said), 0, 300));
			goto out;
		}

		result = spv_get(message, "result");

		if (!spv_is_dict(result)) {
			sp_raise(&CapabilityProtocolError, "%s: %s returned no result object",
				 self->id, method);
			goto out;
		}

		outcome = result;
		goto out;
	}

out:
	Lock::release(io->lock);

	return outcome;
}

/**
 * @brief Why a declaration that is not an object has no name.
 *
 * @param tool  The declaration.
 * @return The message of the error indexing it by "name" raises.
 */

static char *unindexable(const sp_val *tool)
{
	if (spv_is_str(tool))
		return sp_strdup("string indices must be integers, not 'str'");

	if (spv_is_list(tool))
		return sp_strdup("list indices must be integers or slices, not str");

	return sp_fmt("'%s' object is not subscriptable", type_name(tool));
}

/**
 * @brief Every tool the server declares, as capabilities.
 *
 * Cached until the connection is renewed. A tool the registration denies is
 * left out, and so is one whose declaration is unusable, with the reason
 * added to `skipped`; the rest stand.
 *
 * @return A vector of CapabilitiesCapability *; NULL with a pending
 *         error on failure.
 * @exception CapabilityUnavailable when the server cannot start or is gone.
 * @exception CapabilityTimeout when the server does not answer in time.
 * @exception CapabilityProtocolError when the server speaks another protocol
 *            version or answers without a usable result.
 * @exception CapabilityError when the server answers with an error.
 */

Vec *McpProvider::list()
{
	Vec *found;
	sp_val *cursor = NULL;
	int64_t pages = 0;

	if (this->io->listed && running(this))
		return this->io->listed->copy();

	if (start(this) < 0)
		return NULL;

	found = Vec::create();
	this->skipped = Strv::create();

	for (;;) {
		sp_val *result, *tools, *tool;

		result = request(this, "tools/list",
				 spv_truthy(cursor) ? spv_dict_of("cursor", cursor, NULL)
						    : spv_dict());

		if (!result)
			return NULL;

		tools = spv_get(result, "tools");

		if (!spv_truthy(tools))
			tools = spv_list();

		if (!spv_is_list(tools)) {
			sp_raise(&CapabilityProtocolError,
				 "%s: tools/list returned tools that are not a list", this->id);

			return NULL;
		}

		SPV_LIST_FOREACH(tools, tool) {
			CapabilitiesCapability *item;
			const sp_val *description;

			if (spv_is_dict(tool) &&
			    Set::has(this->config->deny, spv_to_str(spv_get(tool, "name"))))
				continue;

			if (!spv_is_dict(tool)) {
				this->skipped->push(unindexable(tool));
				continue;
			}

			if (!spv_has(tool, "name")) {
				this->skipped->push("'name'");
				continue;
			}

			description = spv_get(tool, "description");
			item = capabilities_capability(
				this->config, spv_to_str(spv_get(tool, "name")),
				spv_truthy(description) ? spv_to_str(description) : "",
				spv_get(tool, "inputSchema"),
				sp_fmt("mcp:%s:tools/list", this->id));

			if (!item) {
				if (!sp_err_is(&CapabilityError) && !sp_err_is(&KeyError) &&
				    !sp_err_is(&TypeError))
					return NULL;

				this->skipped->push(sp_err_msg());
				sp_err_clear();
				continue;
			}

			found->push(item);
		}

		cursor = spv_get(result, "nextCursor");
		pages++;

		if (!spv_truthy(cursor) || pages >= 50)
			break;
	}

	this->io->listed = found;

	return found->copy();
}

static const char *with_linked_files(McpProvider *self, const char *text);

/**
 * @brief Calls one tool of the server.
 *
 * The text blocks of the answer are joined, other blocks are named as
 * omitted, the files the answer links in the registration's linked-files
 * directory are shown after it, and the whole is bounded to the
 * registration's result limit.
 *
 * @param name       Tool name, as the server declares it.
 * @param arguments  The call's arguments, a dict.
 * @return The invocation result; NULL with a pending error on failure.
 * @exception CapabilityUnavailable when the server cannot start or is gone.
 * @exception CapabilityTimeout when the server does not answer in time.
 * @exception CapabilityProtocolError when the answer has no usable content.
 * @exception CapabilityError when the server answers with an error.
 */

Invocation *McpProvider::invoke(const char *name, const sp_val *arguments)
{
	Strv *parts = Strv::create();
	sp_val *result, *content, *block, *structured;
	const char *text;
	int64_t limit;
	size_t length;

	if (start(this) < 0)
		return NULL;

	result = request(this, "tools/call",
			 spv_dict_of("name", spv_str(name), "arguments",
				     arguments ? spv_copy(arguments) : spv_dict(), NULL));

	if (!result)
		return NULL;

	content = spv_get(result, "content");

	if (!spv_truthy(content))
		content = spv_list();

	if (!spv_is_list(content)) {
		sp_raise(&CapabilityProtocolError,
			 "%s: tools/call returned content that is not a list", this->id);

		return NULL;
	}

	SPV_LIST_FOREACH(content, block) {
		if (!spv_is_dict(block))
			continue;

		if (spv_eq(spv_get(block, "type"), spv_str("text"))) {
			const sp_val *said = spv_get(block, "text");

			parts->push(spv_truthy(said) ? spv_to_str(said) : "");
		} else {
			parts->push(sp_fmt("[%s omitted]",
						   spv_has(block, "type")
							   ? spv_to_str(spv_get(block, "type"))
							   : "content"));
		}
	}

	structured = spv_get(result, "structuredContent");

	if (!parts->len && structured)
		parts->push(sp_json_dumps_ex(structured, SP_JSON_UNICODE, -1));

	text = with_linked_files(this, sp_join("\n", parts));
	limit = this->config->max_result_chars;
	length = sp_cplen(text);

	if ((int64_t)length > limit)
		text = sp_fmt("%s\n[... %lld chars omitted: ask for less -- a narrower target, a "
			      "smaller depth, one item -- to see the rest]",
			      sp_cpslice(text, 0, limit), (long long)((int64_t)length - limit));

	return Invocation::create(text, spv_truthy(spv_get(result, "isError")));
}

/**
 * @brief The result with the files it links in the provider's output directory
 *        shown after it.
 *
 * A browser server writes the page snapshot it took after an action to a
 * file and links it, and that file is in no tree the turn may read. Only
 * files under the configured directory are opened.
 *
 * @param self  The provider.
 * @param text  The result.
 * @return The result, followed by the linked files' content.
 */

static const char *with_linked_files(McpProvider *self, const char *text)
{
	const char *root = self->config->linked_files;
	const char *base;
	Strv *links;
	Buf *shown;
	size_t i;

	if (sp_empty(root))
		return text;

	root = sp_path_realpath(root);

	if (!root) {
		sp_err_clear();
		root = sp_path_abspath(self->config->linked_files);
	}

	base = self->cwd;

	if (sp_empty(base)) {
		base = sp_fs_getcwd();

		if (!base) {
			sp_err_clear();
			base = ".";
		}
	}

	links = Strv::unique(Re::findall_p(LINK, 0, text));
	shown = Buf::create();
	shown->add(text);

	for (i = 0; i < links->len; i++) {
		char *head = NULL, *tail = NULL;
		const char *path, *common;
		char *body;

		sp_partition(links->items[i], "#", &head, &tail);
		path = sp_path_realpath(sp_path_join(base, head, NULL));

		if (!path) {
			sp_err_clear();
			continue;
		}

		common = sp_path_commonpath(Strv::of(root, path, NULL));

		if (!common)
			sp_err_clear();

		if (!sp_streq(common, root) || !sp_fs_is_file(path))
			continue;

		body = sp_fs_read_text_limit(path, self->config->max_result_chars + 1,
					     SP_DECODE_REPLACE);

		if (!body) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
			continue;
		}

		shown->addf("\n[linked file %s]\n%s", sp_path_basename(path),
			    sp_rstrip(body));
	}

	return shown->str();
}

/**
 * @brief Stops the server and forgets what it listed.
 *
 */

void McpProvider::close()
{
	Popen *process = this->io->process;
	Thread *thread = this->io->reader;

	this->io->process = NULL;
	this->io->reader = NULL;
	this->io->listed = NULL;

	if (!process)
		return;

	Popen::stdin_close(process);

	if (process->terminate() < 0 || !process->wait(3)) {
		sp_err_clear();
		process->kill();
		process->wait(3);
		sp_err_clear();
	}

	/* The reader reaches the end of the pipe once the server is gone. */

	if (thread && thread != Thread::current()) {
		Thread::join_timeout(thread, 1);
		sp_err_clear();
	}

	Popen::stdout_close(process);
}

/**
 * @brief Lists the tools, behind the capability provider interface.
 *
 * @param self  The McpProvider.
 * @return As McpProvider::list().
 */

static Vec *provider_list(void *self)
{
	return (static_cast<McpProvider*>(self))->list();
}

/**
 * @brief Calls one tool, behind the capability provider interface.
 *
 * @param self       The McpProvider.
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @return As McpProvider::invoke().
 */

static Invocation *provider_invoke(void *self, const char *name, const sp_val *arguments)
{
	return (static_cast<McpProvider*>(self))->invoke(name, arguments);
}

/**
 * @brief Stops the server, behind the capability provider interface.
 *
 * @param self  The McpProvider.
 */

static void provider_close(void *self)
{
	(static_cast<McpProvider*>(self))->close();
}

/**
 * @brief Why tools were left out of the last listing.
 *
 * @param self  The McpProvider.
 * @return The reasons, one per tool.
 */

static const Strv *provider_skipped(void *self)
{
	return ((McpProvider *)self)->skipped;
}

/**
 * @brief The provider for a registration, behind the capability provider interface.
 *
 * @param config  The registration.
 * @param cwd     Directory the server starts in; NULL inherits the current one.
 * @return The provider, bound to a new McpProvider; NULL with a
 *         pending error on failure.
 * @exception CapabilityError when the registration's protocol and transport
 *            are not MCP over stdio.
 */

struct capability_provider *McpProvider::provider_for(const ProviderConfig *config,
						      const char *cwd)
{
	struct capability_provider *provider;

	if (!sp_streq(config->protocol, "mcp") || !sp_streq(config->transport, "stdio"))
		return static_cast<struct capability_provider*>(sp_raise(&CapabilityError, "%s: %s over %s is not supported", config->id,
				config->protocol, config->transport));

	provider = SP_NEW(struct capability_provider);
	provider->self = McpProvider::create(config, cwd);
	provider->id = config->id;
	provider->list = provider_list;
	provider->invoke = provider_invoke;
	provider->close = provider_close;
	provider->skipped = provider_skipped;

	return provider;
}
