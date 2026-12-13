/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The model backend, the context window and one chat completion request.
 */

#include <client/cli/model_io.h>

#include <stdio.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_term.h>
#include <common/sp_time.h>

#include <client/cli/chat_settings.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_routing.h>
#include <client/models/model_backend.h>
#include <client/models/openai_client.h>
#include <client/state/session_replay.h>

#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_DIM TERMINAL_UI_C_DIM
#define C_OK TERMINAL_UI_C_OK
#define C_RST TERMINAL_UI_C_RST
#define C_WARN TERMINAL_UI_C_WARN

static bool ctx_limit_ready;
static int64_t ctx_limit;
static const char *ctx_source;
static const char *tool_guide_file;
static const char *tool_guide;

/**
 * @brief Reads the provider and the model named on the command line.
 *
 * Reads the small provider surface without changing the default backend.
 *
 * @param argv      The arguments after the program name.
 * @param provider  Receives the provider name.
 * @param model     Receives the model name, or NULL.
 * @return 0, or -1 with a pending error.
 * @exception ModelBackendConfigurationError when the provider is neither of the two.
 */

int model_io_model_provider_from_argv(const struct sp_strv *argv, const char **provider,
				      const char **model)
{
	const char *chosen = "openai-compatible";
	const char *named = NULL;
	size_t index = 0;

	while (argv && index < argv->len) {
		const char *arg = argv->items[index];

		if (sp_streq(arg, "--provider") && index + 1 < argv->len) {
			chosen = argv->items[index + 1];
			index++;
		} else if (sp_startswith(arg, "--provider=")) {
			chosen = arg + strlen("--provider=");
		} else if (sp_streq(arg, "--model") && index + 1 < argv->len) {
			named = argv->items[index + 1];
			index++;
		} else if (sp_startswith(arg, "--model=")) {
			named = arg + strlen("--model=");
		}

		index++;
	}

	if (!sp_streq(chosen, "openai-compatible") && !sp_streq(chosen, "anthropic"))
		return SP_RAISE_INT(&ModelBackendConfigurationError,
				    "--provider must be openai-compatible or anthropic");

	*provider = chosen;
	*model = named;

	return 0;
}

/**
 * @brief Offers an interactive `ant auth login` when no Anthropic credential resolves.
 *
 * A non-interactive run fails closed with the manual instructions instead of
 * hanging on a prompt nobody sees. The login needs the network, a browser and
 * write access to the credential directory, none of which a tool call is
 * ever granted, hence a plain child process outside the sandbox.
 *
 * @return 0 when a credential is available, or -1 with a pending error.
 * @exception ModelBackendConfigurationError when there is no terminal, the
 *            operator declined, `ant` is missing or could not run, or the
 *            sign-in did not complete.
 */

int model_io_offer_anthropic_login(void)
{
	struct sp_proc_result *done;
	char *answer;
	char *ant;

	if (model_backend_anthropic_credentials_available())
		return 0;

	if (!sp_term_isatty(0))
		return SP_RAISE_INT(&ModelBackendConfigurationError,
				    "no Anthropic credential and no terminal to open a session: "
				    "export ANTHROPIC_API_KEY, or run `ant auth login` first");

	sp_print("%sNo Anthropic credential found "
		 "(no ANTHROPIC_API_KEY, no `ant` session).%s",
		 C_WARN, C_RST);
	sp_print("Open a browser to sign in now?");
	sp_print("  %s❯%s 1. Yes, run `ant auth login` %s(Enter)%s", C_ACCENT, C_RST, C_DIM, C_RST);
	sp_print("    2. No, abort");

	answer = sp_term_input("  ");

	if (answer) {
		answer = sp_lower(sp_strip(answer));
	} else {
		if (!sp_err_is(&EOFError) && !sp_err_is(&KeyboardInterrupt))
			return -1;

		sp_err_clear();
		answer = (char*)"2";
	}

	if (!sp_empty(answer) && !sp_streq(answer, "1") && !sp_streq(answer, "o") &&
	    !sp_streq(answer, "y") && !sp_streq(answer, "oui") && !sp_streq(answer, "yes"))
		return SP_RAISE_INT(&ModelBackendConfigurationError, "Anthropic sign-in declined");

	ant = sp_fs_which("ant", NULL);

	if (!ant)
		return SP_RAISE_INT(&ModelBackendConfigurationError, "`ant` is not on PATH — %s",
				    MODEL_IO_ANT_INSTALL_HINT);

	/*
	 * No timeout and no output capture: the program prints the authorize
	 * URL when it cannot reach a browser, and that text is the user's only
	 * way through.
	 */

	done = sp_proc_run(sp_strv_of(ant, "auth", "login", NULL), NULL);

	if (!done) {
		char *reason;

		if (!sp_err_is(&OSError))
			return -1;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return SP_RAISE_INT(&ModelBackendConfigurationError,
				    "could not run `ant auth login`: %s", reason);
	}

	if (!model_backend_anthropic_credentials_available())
		return SP_RAISE_INT(&ModelBackendConfigurationError,
				    "sign-in did not complete — check `ant auth status`");

	sp_print("%sAnthropic session open.%s", C_OK, C_RST);

	return 0;
}

/**
 * @brief Builds the model backend the command line and the environment ask for.
 *
 * Provider construction only; tools and security stay outside this boundary.
 *
 * @param argv      The arguments after the program name.
 * @param provider  Receives the provider name.
 * @return The backend; NULL with a pending error.
 * @exception ModelBackendConfigurationError on a bad provider or a failed sign-in.
 * @exception ReplayConditionsError when a recording of the agent core states no conditions.
 */

struct model_backend *model_io_create_model_backend(const struct sp_strv *argv,
						    const char **provider)
{
	struct openai_compatible_backend_opts openai_opts = { 0 };
	struct anthropic_backend_opts anthropic_opts = { 0 };
	struct openai_compatible_backend *compatible;
	struct openai_client_opts client_opts = { 0 };
	struct anthropic_backend *anthropic;
	struct openai_client *client;
	const char *model;

	if (model_io_model_provider_from_argv(argv, provider, &model) < 0)
		return NULL;

	/*
	 * A replayed session needs no provider at all: no login is offered, no
	 * server is contacted, no key is read, so a replay costs nothing and can
	 * run offline.
	 *
	 * The replay is classified by what it holds: turns of raw core calls
	 * mark a session that ran the agent core, and such a recording is
	 * refused unless its conditions are stated, since they configure the
	 * runtime before the first call. A recording older than conditions
	 * opens as before.
	 */

	if (!sp_empty(sp_strip(sp_env_get(SESSION_REPLAY_REPLAY_ENV, "")))) {
		struct model_backend *backend = session_replay_wrap(NULL, false);
		struct replay_backend *replay;

		if (!backend)
			return NULL;

		replay = replay_backend_cast(backend);

		if (replay) {
			bool stated = spv_truthy(replay->conditions);

			if (replay->raw_turns && replay->raw_turns->len && !stated) {
				session_replay_refuse_without_conditions(replay);

				return NULL;
			}

			if (stated)
				replay_backend_apply_runtime_conditions(replay);
		}

		return backend;
	}

	if (sp_streq(*provider, "anthropic")) {
		if (model_io_offer_anthropic_login() < 0)
			return NULL;

		anthropic_opts.model = !sp_empty(model) ? model : "claude-sonnet-5";
		anthropic = anthropic_backend_new(NULL, &anthropic_opts);

		if (!anthropic)
			return NULL;

		return session_replay_wrap(anthropic_backend_as_model_backend(anthropic), false);
	}

	client_opts.base_url = chat_settings_llama_server_url();
	client_opts.api_key = "not-needed";
	client = openai_client_new(&client_opts);

	if (!client)
		return NULL;

	openai_opts.model = model;
	compatible = openai_compatible_backend_new(client, &openai_opts);

	if (!compatible)
		return NULL;

	return session_replay_wrap(openai_compatible_backend_as_model_backend(compatible), false);
}

/**
 * @brief Makes a text history strictly alternate between user and assistant.
 *
 * Without this, an orphan turn (an unsaved empty response) malformed the
 * prompt, the model emitted its end token at once, and empty replies
 * cascaded.
 *
 * @param history  A list of {"role", "content"} dicts.
 * @return A new list of new {"role", "content"} dicts.
 */

sp_val *model_io_sanitize_history(const sp_val *history)
{
	sp_val *clean = spv_list();
	size_t i;

	for (i = 0; i < spv_len(history); i++) {
		const sp_val *m = spv_at(history, (int64_t)i);
		const char *content = sp_strip(spv_str_or(spv_get(m, "content"), ""));
		const sp_val *role = spv_get(m, "role");
		size_t count = spv_len(clean);

		if (sp_empty(content))
			continue;

		if (count && spv_eq(spv_get(spv_at(clean, (int64_t)count - 1), "role"), role)) {
			sp_val *last = spv_at(clean, (int64_t)count - 1);

			spv_set_str(last, "content",
				    sp_cat(spv_str_or(spv_get(last, "content"), ""), "\n\n", content, NULL));
		} else {
			sp_val *item = spv_dict();

			spv_set(item, "role", spv_copy(role));
			spv_set_str(item, "content", content);
			spv_append(clean, item);
		}
	}

	return clean;
}

/**
 * @brief Settles the initial context window and its source from the environment.
 *
 * @return 0, or -1 with a pending error.
 * @exception ValueError when SPEAR_CTX is not an integer.
 */

static int ctx_init(void)
{
	char *fallback;
	int64_t value;

	if (ctx_limit_ready)
		return 0;

	fallback = sp_fmt("%d", MODEL_IO_DEFAULT_CTX);
	value = sp_to_int(sp_env_get("SPEAR_CTX", fallback));
	SP_PROPAGATE(-1);
	ctx_limit = value;

	if (!ctx_source)
		ctx_source = !sp_empty(sp_env_get("SPEAR_CTX", NULL)) ? "SPEAR_CTX" : "default";

	ctx_limit_ready = true;

	return 0;
}

/**
 * @brief Gives the context window the session plans against, in tokens.
 *
 * @return The window; 0 with a pending error when SPEAR_CTX is not an integer.
 * @exception ValueError when SPEAR_CTX is not an integer.
 */

int64_t model_io_ctx_limit(void)
{
	if (ctx_init() < 0)
		return 0;

	return ctx_limit;
}

/**
 * @brief Sets the context window the session plans against.
 *
 * @param tokens  The window, in tokens.
 */

void model_io_set_ctx_limit(int64_t tokens)
{
	ctx_limit = tokens;
	ctx_limit_ready = true;
}

/**
 * @brief Says where the context window came from.
 *
 * @return The source.
 */

const char *model_io_ctx_source(void)
{
	if (!ctx_source)
		ctx_source = !sp_empty(sp_env_get("SPEAR_CTX", NULL)) ? "SPEAR_CTX" : "default";

	return ctx_source;
}

/**
 * @brief Sets where the context window came from.
 *
 * @param source  The source, as it is to be shown.
 */

void model_io_set_ctx_source(const char *source)
{
	ctx_source = source;
}

/**
 * @brief Fetches one endpoint of the model server and decodes its JSON.
 *
 * @param url      The endpoint.
 * @param timeout  Seconds allowed.
 * @return The decoded answer; NULL with a pending error.
 */

static sp_val *fetch_json(const char *url, double timeout)
{
	struct sp_http_req *req = sp_http_req_new("GET", url);
	struct sp_http_resp *resp;

	req->connect_timeout = timeout;
	req->read_timeout = timeout;
	req->follow_redirects = true;
	resp = sp_http_request(req);

	if (!resp || sp_http_raise_for_status(resp) < 0)
		return NULL;

	return sp_json_loads(sp_utf8_replace(resp->body, resp->body_len));
}

/**
 * @brief Names the pending error of a probe as the failure list reports it.
 *
 * A refused status, a connection that could not be made and a read that ran
 * out of time are named as the standard URL opener names them.
 *
 * @return The name.
 */

static const char *failure_name(void)
{
	if (sp_err_is(&HTTPStatusError))
		return "HTTPError";

	if (sp_err_is(&HTTPTimeoutError))
		return "TimeoutError";

	if (sp_err_is(&HTTPError))
		return "URLError";

	return sp_err_type()->name;
}

/**
 * @brief Picks the per-slot window out of a `/props` answer.
 *
 * @param data  The decoded answer.
 * @return default_generation_settings.n_ctx, or NULL; NULL with a pending
 *         error when the answer is not shaped as a dict.
 * @exception AttributeError when the answer or its settings are not dicts.
 */

static sp_val *pick_props(const sp_val *data)
{
	const sp_val *settings;

	if (!spv_is_dict(data))
		return static_cast<sp_val*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

	settings = spv_get(data, "default_generation_settings");

	if (!spv_truthy(settings))
		return NULL;

	if (!spv_is_dict(settings))
		return static_cast<sp_val*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

	return (sp_val *)spv_get(settings, "n_ctx");
}

/**
 * @brief Picks the first stated max_model_len out of a `/v1/models` answer.
 *
 * @param data  The decoded answer.
 * @return The first truthy max_model_len of a dict in "data", or NULL; NULL
 *         with a pending error when the answer is not shaped as expected.
 * @exception AttributeError when the answer is not a dict.
 * @exception TypeError when "data" cannot be iterated.
 */

static sp_val *pick_models(const sp_val *data)
{
	const sp_val *items;
	size_t i;

	if (!spv_is_dict(data))
		return static_cast<sp_val*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

	items = spv_get(data, "data");

	if (!spv_truthy(items) || spv_is_str(items) || spv_is_dict(items))
		return NULL;

	if (!spv_is_list(items))
		return static_cast<sp_val*>(sp_raise(&TypeError, "object is not iterable"));

	for (i = 0; i < spv_len(items); i++) {
		const sp_val *item = spv_at(items, (int64_t)i);

		if (spv_is_dict(item) && spv_truthy(spv_get(item, "max_model_len")))
			return (sp_val *)spv_get(item, "max_model_len");
	}

	return NULL;
}

/**
 * @brief Asks the model server which context window it serves.
 *
 * The default is a guess, and too small a guess is not harmless: a turn
 * budgeted far below the real window compacts its history for nothing and
 * spends the rest of the turn re-reading what the summaries dropped.
 *
 * @param api_base  The server's base URL.
 * @param timeout   Seconds allowed per request.
 * @param where     Receives the endpoint, or the reasons nothing was stated.
 * @return The window in tokens, or 0 when the server did not state one.
 */

int64_t model_io_served_context_window(const char *api_base, double timeout, const char **where)
{
	static const char *const paths[] = { "/props", "/v1/models" };
	struct sp_strv *failures = sp_strv_new();
	char *root;
	size_t i;

	root = sp_re_sub_p("/v1/?$", 0, "", sp_rstrip_chars(api_base ? api_base : "", "/"), 0);

	if (!root) {
		*where = sp_fmt("%s: %s", paths[0], sp_err_type()->name);
		sp_err_clear();

		return 0;
	}

	for (i = 0; i < 2; i++) {
		sp_val *data = fetch_json(sp_cat(root, paths[i], NULL), timeout);
		sp_val *value = NULL;

		if (data || !sp_err())
			value = i == 0 ? pick_props(data) : pick_models(data);

		if (sp_err()) {
			if (!sp_err_is(&Exception)) {
				*where = "";

				return 0;
			}

			sp_strv_push(failures, sp_fmt("%s: %s", paths[i], failure_name()));
			sp_err_clear();
			continue;
		}

		if (spv_is_int(value) && spv_as_int(value, 0) > 0) {
			*where = paths[i];

			return spv_as_int(value, 0);
		}

		sp_strv_push(failures, sp_fmt("%s: no window stated", paths[i]));
	}

	*where = sp_join("; ", failures);

	return 0;
}

/**
 * @brief Settles the context window: an explicit SPEAR_CTX, else the server, else the default.
 *
 * @param env           The environment as a dict of strings; NULL for the process's own.
 * @param api_base      The server's base URL.
 * @param provider      Provider name; NULL for "openai-compatible".
 * @param discover      Asks the server; NULL for model_io_served_context_window().
 * @param discover_ctx  Passed to @p discover.
 * @param source        Receives where the window came from.
 * @return The window in tokens; 0 with a pending error.
 * @exception ValueError when SPEAR_CTX is set and is not an integer.
 */

int64_t model_io_resolve_context_window(const sp_val *env, const char *api_base,
					const char *provider, model_io_discover_fn discover,
					void *discover_ctx, const char **source)
{
	const char *explicit_;
	const char *where = "";
	int64_t value;

	if (env)
		explicit_ = spv_str_or(spv_get(env, "SPEAR_CTX"), "");
	else
		explicit_ = sp_env_get("SPEAR_CTX", "");

	explicit_ = sp_strip(explicit_ ? explicit_ : "");

	if (!sp_empty(explicit_)) {
		value = sp_to_int(explicit_);
		SP_PROPAGATE(0);
		*source = "SPEAR_CTX";

		return value;
	}

	if (sp_streq(provider ? provider : "openai-compatible", "anthropic")) {
		*source = "default: provider not asked";

		return MODEL_IO_DEFAULT_CTX;
	}

	if (discover)
		value = discover(discover_ctx, api_base, &where);
	else
		value = model_io_served_context_window(api_base, 5, &where);

	SP_PROPAGATE(0);

	if (value) {
		*source = sp_fmt("server %s", where);

		return value;
	}

	*source = sp_fmt("default: server did not report a window — %s", where);

	return MODEL_IO_DEFAULT_CTX;
}

/**
 * @brief Estimates the tokens of a text: a quarter of its characters, plus one.
 *
 * @param length  The text's length in characters.
 * @return The estimate.
 */

static int64_t approx_tokens(int64_t length)
{
	return length / 4 + 1;
}

/**
 * @brief Measures a message's content as the budget counts it.
 *
 * @param m  The message dict.
 * @return Characters of a text content, items of a list, 0 when it is empty.
 */

static int64_t content_length(const sp_val *m)
{
	const sp_val *content = spv_get(m, "content");

	if (!spv_truthy(content))
		return 0;

	if (spv_is_str(content))
		return (int64_t)sp_cplen(spv_as_str(content));

	return (int64_t)spv_len(content);
}

/**
 * @brief Estimates the tokens of a whole request.
 *
 * @param msgs  The list of message dicts.
 * @return The estimate, four tokens of overhead per message included.
 */

static int64_t total_tokens(const sp_val *msgs)
{
	int64_t total = 0;
	size_t i;

	for (i = 0; i < spv_len(msgs); i++)
		total += approx_tokens(content_length(spv_at(msgs, (int64_t)i))) + 4;

	return total;
}

/**
 * @brief Gives a message's content when it is text.
 *
 * @param m  The message dict.
 * @return The content, "" when it is empty or not text.
 */

static const char *content_text(const sp_val *m)
{
	const sp_val *content = spv_get(m, "content");

	return spv_is_str(content) ? spv_as_str(content) : "";
}

/**
 * @brief Shrinks a request so that the prompt and the reply fit the context window.
 *
 * A prompt plus the requested output overflowing the window gets a 400 from
 * the server and the whole turn is lost.
 *
 * @param messages  A list of chat-completion message dicts; left untouched.
 * @param max_out   Tokens reserved for the reply.
 * @return A new list of shallow duplicates of the messages, shortened as needed.
 */

sp_val *model_io_enforce_ctx_budget(const sp_val *messages, int64_t max_out)
{
	sp_val *msgs = spv_list();
	int64_t budget;
	size_t count;
	size_t i;

	for (i = 0; i < spv_len(messages); i++)
		spv_append(msgs, spv_copy(spv_at(messages, (int64_t)i)));

	count = spv_len(msgs);

	/* Leave a margin. */

	budget = model_io_ctx_limit() - max_out - 768;

	if (total_tokens(msgs) <= budget)
		return msgs;

	/* The "## Retrieved Context" tail of the system message goes first. */

	for (i = 0; i < count; i++) {
		sp_val *m = spv_at(msgs, (int64_t)i);
		const char *content = content_text(m);
		char *head, *rag;
		int64_t over, keep;

		if (!spv_eq(spv_get(m, "role"), spv_str("system")) ||
		    !sp_contains(content, "## Retrieved Context"))
			continue;

		sp_partition(content, "## Retrieved Context", &head, &rag);
		over = (total_tokens(msgs) - budget) * 4;
		keep = (int64_t)sp_cplen(rag) - over - 200;

		if (keep < 0)
			keep = 0;

		if (keep)
			spv_set_str(m, "content",
				    sp_cat(head, "## Retrieved Context", sp_cpslice(rag, 0, keep),
					   "\n…(retrieved context trimmed to fit)…", NULL));
		else
			spv_set_str(m, "content",
				    sp_cat(head, "## (retrieved context dropped to fit window)", NULL));

		break;
	}

	/* Then large tool and result payloads, oldest first. */

	for (i = 1; i < count; i++) {
		sp_val *m = spv_at(msgs, (int64_t)i);
		const char *c;
		bool is_result;

		if (total_tokens(msgs) <= budget)
			break;

		c = content_text(m);
		is_result = spv_eq(spv_get(m, "role"), spv_str("tool")) ||
			    sp_contains(c, "[tool result]") || sp_contains(c, "executed tool") ||
			    sp_contains(c, "Result of ");

		if (is_result && sp_cplen(c) > 1500)
			spv_set_str(m, "content", sp_cat(sp_cpslice(c, 0, 1200), "\n…(trimmed)…", NULL));
	}

	/* Last resort: the oldest history bodies, the last three kept intact. */

	for (i = 1; i + 3 < count; i++) {
		sp_val *m = spv_at(msgs, (int64_t)i);
		const char *c;

		if (total_tokens(msgs) <= budget)
			break;

		c = content_text(m);

		if (sp_cplen(c) > 600)
			spv_set_str(m, "content", sp_cat(sp_cpslice(c, 0, 500), "\n…(trimmed)…", NULL));
	}

	return msgs;
}

/**
 * @brief Turns a persisted text history into typed conversation messages.
 *
 * The persisted text history is kept unchanged.
 *
 * @param history  A list of {"role", "content"} dicts.
 * @return A vector of struct conversation_message *; NULL with a pending error.
 */

struct sp_vec *model_io_canonical_history(const sp_val *history)
{
	struct sp_vec *messages = sp_vec_new();
	size_t i;

	for (i = 0; i < spv_len(history); i++) {
		const sp_val *message = spv_at(history, (int64_t)i);
		const sp_val *role = spv_get(message, "role");
		struct conversation_message *item;

		if (!role)
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "'role'"));

		item = conversation_message_of(
			spv_str_or(role, ""), NULL,
			text_block_new(spv_str_or(spv_get(message, "content"), "")), NULL);

		if (!item)
			return NULL;

		sp_vec_push(messages, item);
	}

	return messages;
}

/**
 * @brief Tool call being assembled from the deltas of a stream.
 */

struct pending_call {
	sp_val *index;     /**< The delta's index, as the server sent it. */
	const char *id;    /**< NULL until a delta names it. */
	struct sp_buf *name;
	struct sp_buf *args;
};

/**
 * @brief What the streaming consumer accumulates.
 */

struct chat_stream {
	struct spinner *spinner;
	struct sp_buf *content;
	struct sp_vec *calls; /**< Of struct pending_call *, in order of first sight. */
	int64_t ntok;
	char *last_line;
	int64_t consec_repeats;
};

/**
 * @brief Finds or creates the call a tool-call delta belongs to.
 *
 * @param stream  The consumer's state.
 * @param index   The delta's index.
 * @return The call.
 */

static struct pending_call *pending_call_for(struct chat_stream *stream, const sp_val *index)
{
	struct pending_call *call;
	size_t i;

	for (i = 0; i < stream->calls->len; i++) {
		call = SP_VEC_AT(struct pending_call, stream->calls, i);

		if (spv_eq(call->index, index))
			return call;
	}

	call = SP_NEW(struct pending_call);
	call->index = spv_copy(index);
	call->name = sp_buf_new();
	call->args = sp_buf_new();
	sp_vec_push(stream->calls, call);

	return call;
}

/**
 * @brief Watches the reply for a death loop after a chunk that ended a line.
 *
 * A real death loop repeats the same long line many times in a row. Counting
 * total occurrences trips on legitimately repeated code lines and truncates
 * valid file rewrites, so only consecutive identical long lines count.
 *
 * @param stream  The consumer's state.
 * @return true when the reply must be cut here.
 */

static bool repetition_loop(struct chat_stream *stream)
{
	struct sp_strv *parts = sp_rsplit_n(sp_rstrip(sp_buf_str(stream->content)), "\n", 1);
	char *line = sp_strip(parts->items[parts->len - 1]);

	if (sp_cplen(line) <= 20)
		return false;

	if (stream->last_line && sp_streq(line, stream->last_line)) {
		stream->consec_repeats++;
	} else {
		stream->last_line = line;
		stream->consec_repeats = 0;
	}

	return stream->consec_repeats >= 8;
}

/**
 * @brief Takes one chunk of the streamed completion.
 *
 * @param ctx    The consumer's state.
 * @param chunk  The chunk object.
 * @return 0 to go on, 1 to close the stream on a repetition loop.
 */

static int on_chunk(void *ctx, sp_val *chunk)
{
	struct chat_stream *stream = static_cast<struct chat_stream*>(ctx);
	const sp_val *choices = spv_get(chunk, "choices");
	const sp_val *d, *text, *tool_calls;
	size_t i;

	if (!spv_truthy(choices))
		return 0;

	d = spv_get(spv_at(choices, 0), "delta");

	if (!d)
		return 0;

	text = spv_get(d, "content");

	if (spv_truthy(text)) {
		sp_buf_add(stream->content, spv_as_str(text));
		stream->ntok++;

		if (sp_contains(spv_as_str(text), "\n") && repetition_loop(stream)) {
			sp_buf_add(stream->content, "\n\n(repetition loop detected — "
						    "response truncated)");

			return 1;
		}
	}

	tool_calls = spv_get(d, "tool_calls");

	if (spv_truthy(tool_calls)) {
		for (i = 0; i < spv_len(tool_calls); i++) {
			const sp_val *tcd = spv_at(tool_calls, (int64_t)i);
			struct pending_call *e = pending_call_for(stream, spv_get(tcd, "index"));
			const sp_val *function = spv_get(tcd, "function");
			const sp_val *id = spv_get(tcd, "id");

			if (spv_truthy(id))
				e->id = spv_as_str(id);

			if (spv_truthy(function)) {
				const sp_val *name = spv_get(function, "name");
				const sp_val *arguments = spv_get(function, "arguments");

				if (spv_truthy(name))
					sp_buf_add(e->name, spv_as_str(name));

				if (spv_truthy(arguments))
					sp_buf_add(e->args, spv_as_str(arguments));
			}
		}

		stream->ntok++;
	}

	if (stream->spinner)
		stream->spinner->tokens = stream->ntok;

	return 0;
}

/**
 * @brief Orders two pending calls by their index.
 *
 * @param a    First call.
 * @param b    Second call.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int compare_calls(const void *a, const void *b, void *ctx)
{
	const struct pending_call *x = static_cast<const struct pending_call*>(a), *y = static_cast<const struct pending_call*>(b);

	return spv_cmp(x->index, y->index);
}

/**
 * @brief Waits between two attempts, an interruption included.
 *
 * @param seconds  How long to wait.
 * @return 0, or -1 with a pending error.
 */

static int pause_for(double seconds)
{
	return sp_time_sleep(seconds);
}

/**
 * @brief Runs one streaming chat completion with native tool calls.
 *
 * Streams so that the spinner can show a live generated-token count. The big
 * model can still be loading when the server's health check already answers,
 * so the first completion gets a 503 "Loading model": it is waited out
 * instead of crashing the chat.
 *
 * @param client     The chat-completions client.
 * @param messages   A list of chat-completion message dicts.
 * @param use_tools  Offers the session's tools.
 * @param spinner    Shown the loading state and the live token count; may be NULL.
 * @param text       Receives the reply's text.
 * @param calls      Receives a list of {"id", "name", "arguments"} dicts.
 * @return 0, or -1 with a pending error.
 * @exception RuntimeError when the server never became ready, or kept
 *            emitting an unparseable tool call.
 * @exception APIStatusError for any other error status of the server.
 */

int model_io_chat_once(struct openai_client *client, const sp_val *messages, bool use_tools,
		       struct spinner *spinner, char **text, sp_val **calls)
{
	struct chat_stream stream = { 0 };
	int64_t tool_parse_retries = 0;
	bool streamed = false;
	sp_val *extra_body;
	sp_val *request;
	int64_t max_out;
	sp_val *sized;
	double temp;
	int attempt;
	size_t i;

	max_out = sp_to_int(sp_env_get("SPEAR_MAX_TOKENS", "8192"));
	SP_PROPAGATE(-1);
	sized = model_io_enforce_ctx_budget(messages, max_out);

	/*
	 * llama.cpp ignores the model name; vLLM matches it against its served
	 * model name, hence SPEAR_MODEL_NAME.
	 */

	request = spv_dict_of("model", spv_str(sp_env_get("SPEAR_MODEL_NAME", "qwen4")),
			      "messages", sized, NULL);

	/*
	 * A low temperature gives conservative, consistent edits; if it starves
	 * the sampler into repetition loops, raise SPEAR_TEMP toward 0.7.
	 */

	temp = sp_to_float(sp_env_get("SPEAR_TEMP", "0.25"));
	SP_PROPAGATE(-1);
	spv_set_float(request, "temperature", temp);
	spv_set_float(request, "top_p", 0.8);

	/*
	 * Big enough that a full file rewrite completes instead of being cut
	 * mid-tool-call: a truncated tool call cannot be parsed or applied.
	 */

	spv_set_int(request, "max_tokens", max_out);

	/*
	 * Thinking is disabled: otherwise the model may open a block that never
	 * closes and the whole response ends up outside the content. Both
	 * penalty spellings are sent; each backend ignores the other's.
	 */

	extra_body = spv_dict_of("chat_template_kwargs",
				 spv_dict_of("enable_thinking", spv_bool(false), NULL), "top_k",
				 spv_int(20), "repeat_penalty", spv_float(1.05),
				 "repetition_penalty", spv_float(1.05), NULL);
	spv_set(request, "extra_body", extra_body);

	if (use_tools)
		spv_set(request, "tools", tool_routing_tools());

	stream.spinner = spinner;
	stream.content = sp_buf_new();
	stream.calls = sp_vec_new();

	/* About ten minutes at most, five seconds between tries. */

	for (attempt = 0; attempt < 120; attempt++) {
		bool opened = false;
		int64_t status;
		char *message;

		if (openai_client_chat_completions_stream(client, request, on_chunk, &stream,
							  &opened) == 0) {
			streamed = true;
			break;
		}

		if (opened)
			return -1;

		if (sp_err_is(&APIStatusError)) {
			status = openai_client_err_status_code();
			message = sp_lower(sp_err_msg());

			if (status == 503 && sp_contains(message, "loading")) {
				sp_err_clear();

				if (spinner) {
					spinner->label = "Loading model (first request)…";
				} else {
					char *msg = sp_cat("  model still loading",
							   sp_repeat(".", attempt % 4), NULL);

					fprintf(stdout, "\r%s%s   %s", C_DIM, msg, C_RST);
					fflush(stdout);
				}

				if (pause_for(5) < 0)
					return -1;

				continue;
			}

			/*
			 * 500: the model emitted a tool call whose JSON arguments the
			 * server could not parse. Sampling varies, so a few retries
			 * usually yield a well-formed call.
			 */

			if (status == 500 && sp_contains(message, "tool call")) {
				sp_err_clear();
				tool_parse_retries++;

				if (tool_parse_retries <= 3) {
					if (spinner)
						spinner->label = "Retrying (malformed tool call)…";

					if (pause_for(1) < 0)
						return -1;

					continue;
				}

				return SP_RAISE_INT(&RuntimeError,
						    "the model kept emitting an unparseable tool call "
						    "(bad JSON quoting). Rephrase your request or try "
						    "again.");
			}

			return -1;
		}

		if (sp_err_is(&APIConnectionError)) {
			/* Server not up yet or restarting: the same patient wait. */

			sp_err_clear();

			if (pause_for(5) < 0)
				return -1;

			continue;
		}

		return -1;
	}

	if (!streamed)
		return SP_RAISE_INT(&RuntimeError, "llama-server never became ready (still loading "
						   "after ~10 min) — check llama-server.log");

	sp_vec_sort(stream.calls, compare_calls, NULL);
	*calls = spv_list();

	for (i = 0; i < stream.calls->len; i++) {
		struct pending_call *e = SP_VEC_AT(struct pending_call, stream.calls, i);
		const char *id = !sp_empty(e->id) ? e->id : sp_fmt("call_%s", spv_to_str(e->index));

		spv_append(*calls, spv_dict_of("id", spv_str(id), "name",
					       spv_str(sp_buf_str(e->name)), "arguments",
					       spv_str(sp_buf_str(e->args)), NULL));
	}

	*text = sp_strdup(sp_buf_str(stream.content));

	return 0;
}

/**
 * @brief Reads the first of several token counts a usage dict states.
 *
 * @param usage  The usage dict, or NULL.
 * @param names  Keys to try in order, ended by NULL.
 * @return The first integer found, or NULL.
 */

static __attribute__((unused)) sp_val *usage_token(const sp_val *usage,
						    const char *const *names)
{
	size_t i;

	if (!spv_truthy(usage))
		return NULL;

	for (i = 0; names[i]; i++) {
		const sp_val *value = spv_get(usage, names[i]);

		if (spv_is_int(value) || spv_is_bool(value))
			return (sp_val *)value;
	}

	return NULL;
}

/**
 * @brief Gives the path of the editable tool-usage rules.
 *
 * Tuning the model's tool behaviour is an edit of that file, not of the code.
 *
 * @return `tool-guide.md` in the application directory.
 */

const char *model_io_tool_guide_file(void)
{
	if (!tool_guide_file)
		tool_guide_file = sp_fmt("%s/tool-guide.md", chat_settings_app_dir());

	return tool_guide_file;
}

/**
 * @brief Reads the tool-usage rules from the guide file.
 *
 * @return The file's stripped content after two newlines, or the fallback;
 *         NULL with a pending error when the file is not valid text.
 */

char *model_io_load_tool_guide(void)
{
	char *content = sp_fs_read_text(model_io_tool_guide_file());

	if (!content) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return MODEL_IO_TOOL_GUIDE_FALLBACK;
	}

	content = sp_strip(content);

	return !sp_empty(content) ? sp_cat("\n\n", content, NULL) : MODEL_IO_TOOL_GUIDE_FALLBACK;
}

/**
 * @brief Gives the session's tool-usage rules, loaded once on first use.
 *
 * @return The rules.
 */

const char *model_io_tool_guide(void)
{
	if (!tool_guide)
		tool_guide = model_io_load_tool_guide();

	return tool_guide;
}
