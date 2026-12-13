/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Follow a SPEAR session the ChatGPT bridge drives, from a terminal: the
 * loopback client of the bridge's read-only tools, and the follower that
 * prints a session's console with the messages sent to it, in order.
 */

#include <client/bridge/bridge_watch.h>

#include <math.h>
#include <unistd.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_term.h>
#include <common/sp_time.h>

SP_EXC_DEFINE(WatchError, Exception);
SP_EXC_DEFINE(BridgeUnreachable, WatchError);

/**
 * @brief Gives the bridge's loopback endpoint.
 *
 * @return "http://127.0.0.1:<port>/mcp", the port from SPEAR_BRIDGE_PORT as
 *         it stood when first asked, else 8765.
 */

const char *bridge_watch_default_url(void)
{
	static const char *url;

	if (!url)
		url = sp_fmt("http://127.0.0.1:%s/mcp", sp_env_get("SPEAR_BRIDGE_PORT", "8765"));

	return url;
}

/**
 * @brief Writes a value as text, None included.
 *
 * @param value  Any value; NULL is None.
 * @return The text a format would show.
 */

static char *text_of(const sp_val *value)
{
	return value ? spv_to_str(value) : sp_strdup("None");
}

/**
 * @brief Creates a client of one bridge.
 *
 * @param url    The bridge's MCP endpoint.
 * @param token  The bridge's token.
 * @return The client.
 */

struct client *client_new(const char *url, const char *token)
{
	struct client *self = SP_NEW(struct client);

	self->url = url;
	self->token = token;

	return self;
}

/**
 * @brief Calls one tool of the bridge and decodes its answer.
 *
 * Goes through the client's replacement when it has one, else through
 * client_call_base().
 *
 * @param self       The client.
 * @param name       The tool.
 * @param arguments  Its arguments dict.
 * @return The JSON value the tool answered; NULL with a pending error.
 * @exception WatchError, BridgeUnreachable, JSONDecodeError as
 *            client_call_base().
 */

sp_val *client_call(struct client *self, const char *name, const sp_val *arguments)
{
	if (self->call)
		return self->call(self->call_ctx, name, arguments);

	return client_call_base(self, name, arguments);
}

/**
 * @brief Makes the tools/call exchange itself, whatever replacement is set.
 *
 * What a replacement falls back on for the tools it does not handle. The
 * error says what failed and never what was sent: the request carries the
 * token.
 *
 * @param self       The client.
 * @param name       The tool.
 * @param arguments  Its arguments dict.
 * @return The JSON value the tool answered; NULL with a pending error.
 * @exception BridgeUnreachable when nothing answers, or with HTTP 5xx.
 * @exception WatchError for another HTTP error, an answer that is not JSON,
 *            a JSON-RPC error, or a tool error (its text is the message).
 * @exception JSONDecodeError when the tool's text is not JSON.
 */

sp_val *client_call_base(struct client *self, const char *name, const sp_val *arguments)
{
	sp_val *meta = spv_dict_of(
		"io.modelcontextprotocol/protocolVersion", spv_str(BRIDGE_WATCH_PROTOCOL),
		"io.modelcontextprotocol/clientInfo",
		spv_dict_of("name", spv_str("spear-connect-watch"), "version", spv_str("1"), NULL),
		"io.modelcontextprotocol/clientCapabilities", spv_dict(), NULL);
	sp_val *params = spv_dict_of("name", spv_str(name), "arguments", spv_copy(arguments),
				     "_meta", meta, NULL);
	char *body = sp_json_dumps(spv_dict_of("jsonrpc", spv_str("2.0"), "id", spv_int(1),
					       "method", spv_str("tools/call"), "params", params,
					       NULL));
	struct sp_http_req *request = sp_http_req_new("POST", self->url);
	struct sp_http_resp *response;
	struct sp_buf *text = sp_buf_new();
	sp_val *reply, *result, *item;

	sp_http_req_header(request, "Authorization", sp_cat("Bearer ", self->token, NULL));
	sp_http_req_header(request, "Content-Type", "application/json");
	sp_http_req_header(request, "Accept", "application/json, text/event-stream");
	sp_http_req_header(request, "MCP-Protocol-Version", BRIDGE_WATCH_PROTOCOL);
	sp_http_req_header(request, "Mcp-Method", "tools/call");
	sp_http_req_header(request, "Mcp-Name", name);
	request->body = body;
	request->body_len = strlen(body);
	request->connect_timeout = 30;
	request->read_timeout = 30;

	/*
	 * The error says what failed and never what was sent: the request
	 * carries the token.
	 */

	response = sp_http_request(request);

	if (!response) {
		const char *reason;

		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		reason = sp_err_msg();
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&BridgeUnreachable, "no bridge at %s (%s): spear-connect status",
				self->url, reason));
	}

	if (response->status >= 300) {
		const struct sp_exc_type *kind = response->status >= 500 ? &BridgeUnreachable :
									   &WatchError;

		return static_cast<sp_val*>(sp_raise(kind, "the bridge answered HTTP %d%s", response->status,
				response->status == 401 || response->status == 403 ?
					" (wrong token?)" : ""));
	}

	reply = sp_json_loads(response->body);

	if (!reply) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&WatchError, "the bridge's answer is not JSON"));
	}

	if (spv_has(reply, "error"))
		return static_cast<sp_val*>(sp_raise(&WatchError, "bridge error: %s",
				text_of(spv_get(spv_get(reply, "error"), "message"))));

	result = spv_get(reply, "result");

	SPV_LIST_FOREACH(spv_get(result, "content"), item) {
		if (spv_has(item, "text"))
			sp_buf_add(text, text_of(spv_get(item, "text")));
	}

	if (spv_truthy(spv_get(result, "isError")))
		return static_cast<sp_val*>(sp_raise(&WatchError, "%s", sp_buf_str(text)));

	return sp_json_loads(sp_buf_str(text));
}

/**
 * @brief Reads the bridge's token.
 *
 * SPEAR_BRIDGE_TOKEN when set, else the file <state_dir>/bridge/token.
 *
 * @param state_dir  SPEAR's state directory.
 * @return The token; NULL with a pending error.
 * @exception WatchError when neither holds one.
 */

char *bridge_watch_load_token(const char *state_dir)
{
	char *token = sp_strip(sp_env_get("SPEAR_BRIDGE_TOKEN", ""));
	char *path;

	if (!sp_empty(token))
		return token;

	path = sp_path_join(state_dir, "bridge", "token", NULL);
	token = sp_fs_read_text(path);

	if (token) {
		token = sp_strip(token);
	} else {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
		token = (char*)"";
	}

	if (sp_empty(token))
		return static_cast<char*>(sp_raise(&WatchError, "no bridge token in %s: is the bridge set up here?",
				path));

	return token;
}

/**
 * @brief Picks the most recently started session that has not exited.
 *
 * @param sessions  List of session dicts, as list_sessions gives them.
 * @return The session dict; NULL, with no error, when none is running.
 */

sp_val *bridge_watch_newest_running(const sp_val *sessions)
{
	sp_val *item, *found = NULL, *best_key = NULL;

	SPV_LIST_FOREACH(sessions, item) {
		sp_val *key;

		if (sp_startswith(text_of(spv_get(item, "state")), "exited"))
			continue;

		key = spv_has(item, "started") ? spv_get(item, "started") : spv_str("");

		if (!found || spv_cmp(key, best_key) > 0) {
			found = item;
			best_key = key;
		}
	}

	return found;
}

/**
 * @brief The default clock of a follower: the monotonic one.
 *
 * @param ctx  Unused.
 * @return Seconds.
 */

static double monotonic_clock(void *ctx)
{
	return sp_time_monotonic();
}

/**
 * @brief Creates the follower of one session.
 *
 * @param client     The bridge's tools.
 * @param session    The bridge session id.
 * @param state_dir  SPEAR's state directory.
 * @param out        Where to print.
 * @param tail       Console characters shown from before the start; negative
 *                   for all of it.
 * @param opts       Terminal mode and clock; NULL for the defaults.
 * @return The follower.
 */

struct follower *follower_new(struct client *client, const char *session,
			      const char *state_dir, FILE *out, int64_t tail,
			      const struct follower_opts *opts)
{
	struct follower *self = SP_NEW(struct follower);

	self->client = client;
	self->live = opts && opts->live ? spv_truthy(opts->live) : isatty(fileno(out));
	self->clock = opts && opts->clock ? opts->clock : monotonic_clock;
	self->clock_ctx = opts && opts->clock ? opts->clock_ctx : NULL;
	self->shown_live = "";
	self->live_printed = "";
	self->live_at = -INFINITY;
	self->progress_at = self->clock(self->clock_ctx);
	self->session = session;
	self->inputs = sp_path_join(state_dir, "bridge", "sessions", session, "inputs.jsonl",
				    NULL);
	self->out = out;
	self->cursor = NULL;
	self->tail = tail;
	self->state = NULL;
	self->shown_inputs = 0;
	self->shown_tasks = sp_set_new();
	self->pending = sp_vec_new();
	self->checked_transcript = 0.0;

	return self;
}

/**
 * @brief Prints text and flushes.
 *
 * @param self  The follower.
 * @param text  What to print, as is.
 */

void follower_write(struct follower *self, const char *text)
{
	fputs(text, self->out);
	fflush(self->out);
}

/**
 * @brief Records one message waiting to be shown.
 *
 * @param found  Where to add it (struct follower_message *).
 * @param at     Console position it was sent at; NULL if unknown.
 * @param kind   "prompt", "answer" or "request".
 * @param text   The message.
 */

static void add_message(struct sp_vec *found, sp_val *at, const char *kind, const char *text)
{
	struct follower_message *message = SP_NEW(struct follower_message);

	message->at = at;
	message->kind = kind;
	message->text = text;
	sp_vec_push(found, message);
}

/**
 * @brief Collects the requests of the recorded tasks not shown yet.
 *
 * What a bridge older than its record of the messages leaves: each turn's
 * request, read from the audit, at most every ten seconds.
 *
 * @param self  The follower.
 * @return The messages (struct follower_message *), with no position; NULL
 *         with a pending error that is neither a WatchError nor a
 *         ValueError.
 */

static struct sp_vec *transcript_requests(struct follower *self)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_buf *text = sp_buf_new();
	sp_val *cursor = spv_int(0);
	sp_val *tasks, *task;

	if (sp_time_monotonic() - self->checked_transcript < 10)
		return found;

	self->checked_transcript = sp_time_monotonic();

	for (;;) {
		sp_val *page = client_call(self->client, "transcript",
					   spv_dict_of("session", spv_str(self->session),
						       "cursor", cursor,
						       "max_chars", spv_int(BRIDGE_WATCH_PAGE),
						       NULL));

		if (!page) {
			if (!sp_err_is(&WatchError))
				return NULL;

			sp_err_clear();

			return found;
		}

		if (spv_has(page, "json"))
			sp_buf_add(text, text_of(spv_get(page, "json")));

		if (spv_has(page, "cursor"))
			cursor = spv_get(page, "cursor");

		if (!spv_truthy(spv_get(page, "more")))
			break;
	}

	tasks = text->len ? sp_json_loads(sp_buf_str(text)) : spv_list();

	if (!tasks && sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return found;
	}

	SPV_LIST_FOREACH(tasks, task) {
		sp_val *key = spv_truthy(spv_get(task, "task_id")) ? spv_get(task, "task_id") :
								     spv_get(task, "audit_session");
		sp_val *message;

		if (!sp_set_add(self->shown_tasks, spv_repr(key)))
			continue;

		SPV_LIST_FOREACH(spv_get(task, "conversation"), message) {
			sp_val *content, *block;
			char *request;

			if (!sp_streq(spv_get_str(message, "role"), "user"))
				continue;

			content = spv_get(message, "content");

			if (spv_is_str(content)) {
				request = sp_strdup(spv_as_str(content));
			} else {
				struct sp_strv *parts = sp_strv_new();

				SPV_LIST_FOREACH(content, block) {
					if (spv_is_dict(block))
						sp_strv_push(parts, spv_has(block, "text") ?
							     text_of(spv_get(block, "text")) : "");
				}

				request = sp_join("\n", parts);
			}

			sp_partition(request, "\n\n[Tools executed", &request, NULL);
			add_message(found, NULL, "request", request);
			break;
		}
	}

	return found;
}

/**
 * @brief Collects the messages not yet shown, with the console position
 *        they were sent at.
 *
 * Recorded by the bridge in inputs.jsonl; a bridge older than that record
 * leaves only each turn's request, read from the audit.
 *
 * @param self  The follower.
 * @return The messages (struct follower_message *); NULL with a pending
 *         error.
 */

static struct sp_vec *messages(struct follower *self)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *lines;
	char *text = sp_fs_read_text(self->inputs);

	if (!text) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return transcript_requests(self);
		}

		if (sp_err_is(&OSError)) {
			sp_err_clear();

			return found;
		}

		return NULL;
	}

	lines = sp_splitlines(text, false);

	for (size_t i = (size_t)self->shown_inputs; i < lines->len; i++) {
		sp_val *entry = sp_json_loads(lines->items[i]);
		sp_val *chars;

		if (!entry && sp_err()) {
			if (!sp_err_is(&ValueError))
				return NULL;

			sp_err_clear();
			continue;
		}

		chars = spv_get(entry, "console_chars");
		add_message(found, spv_int(spv_truthy(chars) ? spv_as_int(chars, 0) : 0),
			    spv_truthy(spv_get(entry, "mid_turn")) ? "answer" : "prompt",
			    spv_truthy(spv_get(entry, "text")) ? text_of(spv_get(entry, "text")) :
								 "");
	}

	self->shown_inputs = (int64_t)lines->len;

	return found;
}

/**
 * @brief Prints one message sent to the session, in its frame.
 *
 * @param self  The follower.
 * @param kind  "prompt", "answer" or "request".
 * @param text  The message.
 */

static void show_message(struct follower *self, const char *kind, const char *text)
{
	follower_write(self, sp_fmt("\n\033[1;36m▶ %s:\033[0m %s\n", kind, sp_rstrip(text)));
}

/**
 * @brief Erases the progress line drawn in place, if any.
 *
 * @param self  The follower.
 */

static void clear_live(struct follower *self)
{
	if (self->live && !sp_empty(self->shown_live)) {
		follower_write(self, "\r\033[K");
		self->shown_live = "";
	}
}

/**
 * @brief Prints a line of the watcher's own, never mixed into the progress
 *        line.
 *
 * @param self  The follower.
 * @param text  The notice, without its frame.
 */

void follower_notice(struct follower *self, const char *text)
{
	clear_live(self);
	follower_write(self, sp_fmt("\033[2m── %s ──\033[0m\n", text));
}

/**
 * @brief Orders waiting messages by console position, unknown ones as 0.
 *
 * @param a    First struct follower_message.
 * @param b    Second one.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_position(const void *a, const void *b, void *ctx)
{
	const struct follower_message *left = static_cast<const struct follower_message*>(a), *right = static_cast<const struct follower_message*>(b);
	int64_t x = left->at ? spv_as_int(left->at, 0) : 0;
	int64_t y = right->at ? spv_as_int(right->at, 0) : 0;

	return x < y ? -1 : x > y;
}

/**
 * @brief Prints finished console lines, each once, with the messages sent
 *        among them.
 *
 * @param self   The follower.
 * @param text   The finished lines.
 * @param start  Console position of their first character.
 */

static void finished(struct follower *self, const char *text, int64_t start)
{
	int64_t length = (int64_t)sp_cplen(text);
	struct sp_vec *due = sp_vec_new();

	for (size_t i = 0; i < self->pending->len; i++) {
		struct follower_message *message = static_cast<struct follower_message*>(self->pending->items[i]);

		if (!message->at || spv_as_int(message->at, 0) <= start + length)
			sp_vec_push(due, message);
	}

	sp_vec_sort(due, by_position, NULL);

	for (size_t i = 0; i < due->len; i++) {
		struct follower_message *message = static_cast<struct follower_message*>(due->items[i]);
		int64_t position = message->at && spv_as_int(message->at, 0) ?
					   spv_as_int(message->at, 0) : start;
		int64_t at = position - start > 0 ? position - start : 0;

		clear_live(self);
		follower_write(self, sp_cpslice(text, 0, at));
		text = sp_cpslice(text, at, SP_END);
		start += at;
		show_message(self, message->kind, message->text);
		sp_vec_pop(self->pending, sp_vec_index(self->pending, message));
	}

	if (*text) {
		clear_live(self);
		follower_write(self, text);
	}
}

/**
 * @brief Shows the line being drawn: a spinner, its time and token count.
 *
 * On a terminal it is redrawn in place. Off one, a changed line is printed
 * at most every FOLLOWER_LIVE_EVERY seconds, and a running session that
 * says nothing for FOLLOWER_HEARTBEAT seconds gets a notice.
 *
 * @param self   The follower.
 * @param line   The unfinished console line.
 * @param state  The session's state; NULL when unknown.
 */

static void progress(struct follower *self, const char *line, const char *state)
{
	double now;

	line = sp_rstrip(line);

	if (self->live) {
		int columns = 100;
		int width;
		char *shown;

		sp_term_size_fallback(&columns, NULL, 100, 24);
		width = columns - 12 > 20 ? columns - 12 : 20;
		shown = sp_fmt("%s\033[2m  ⟳ %s\033[0m", sp_cpslice(line, 0, width),
			       sp_time_strftime("%H:%M:%S", sp_time_now(), true));

		if (!sp_streq(shown, self->shown_live)) {
			follower_write(self, sp_cat("\r\033[K", shown, NULL));
			self->shown_live = shown;
		}

		return;
	}

	now = self->clock(self->clock_ctx);

	if (*line && !sp_streq(line, self->live_printed) &&
	    now - self->live_at >= FOLLOWER_LIVE_EVERY) {
		follower_write(self, sp_fmt("… %s\n", sp_strip(line)));
		self->live_printed = line;
		self->live_at = now;
		self->progress_at = now;
	} else if (sp_streq(state, "running") && now - self->progress_at >= FOLLOWER_HEARTBEAT) {
		follower_notice(self, sp_fmt("%s: running, no new output for %llds", self->session,
					     (long long)(now - self->progress_at)));
		self->progress_at = now;
	}
}

/**
 * @brief Tells whether two optional texts are the same, None included.
 *
 * @param a  First text; NULL for None.
 * @param b  Second text; NULL for None.
 * @return True when both are None or both hold the same text.
 */

static bool same_text(const char *a, const char *b)
{
	if (!a || !b)
		return a == b;

	return strcmp(a, b) == 0;
}

/**
 * @brief Counts the code points of a text before a byte offset.
 *
 * @param text    The text.
 * @param offset  A byte offset in it, at a character boundary.
 * @return The number of characters before it.
 */

static int64_t chars_before(const char *text, ssize_t offset)
{
	return (int64_t)sp_cplen(sp_strndup(text, (size_t)offset));
}

/**
 * @brief Prints what is new, and gives the session's state after it.
 *
 * The console is not append-only: a progress line is redrawn in place, so
 * the text after the last newline changes, and may shrink, from one read to
 * the next. Only finished lines advance the cursor; the unfinished one is
 * read again every time and shown as it is now.
 *
 * @param self  The follower.
 * @return The state; NULL when the bridge names none, or with a pending
 *         error, so test sp_err().
 * @exception WatchError when the bridge no longer has the session, and
 *            whatever client_call() raises.
 */

const char *follower_poll(struct follower *self)
{
	sp_val *listed, *mine = NULL, *item, *page = NULL, *cursor, *given;
	struct sp_vec *found;
	struct sp_buf *buffer = sp_buf_new();
	const char *text, *state;
	bool aligned = true;
	ssize_t cut;

	listed = client_call(self->client, "list_sessions", spv_dict());

	if (!listed)
		return NULL;

	SPV_LIST_FOREACH(spv_get(listed, "bridge_sessions"), item) {
		if (sp_streq(spv_get_str(item, "session"), self->session)) {
			mine = item;
			break;
		}
	}

	if (!mine)
		return static_cast<const char*>(sp_raise(&WatchError, "the bridge has no session %s", self->session));

	if (!self->cursor) {
		sp_val *chars = spv_get(mine, "console_chars");
		int64_t end = spv_truthy(chars) ? spv_as_int(chars, 0) : 0;
		int64_t start = self->tail >= 0 ? (end - self->tail > 0 ? end - self->tail : 0) : 0;

		self->cursor = spv_int(start);
		aligned = start == 0;
		follower_write(self, sp_fmt("\033[2m── following %s in %s (started %s, %s messages "
					    "sent)%s · Ctrl-C stops watching, not the session "
					    "──\033[0m\n",
					    self->session, text_of(spv_get(mine, "cwd")),
					    text_of(spv_get(mine, "started")),
					    text_of(spv_get(mine, "messages_sent")),
					    start ? sp_fmt(" — last %lld chars",
							   (long long)self->tail) : ""));
	}

	found = messages(self);

	if (!found)
		return NULL;

	sp_vec_extend(self->pending, found);
	cursor = self->cursor;

	for (;;) {
		page = client_call(self->client, "read_output",
				   spv_dict_of("session", spv_str(self->session), "cursor", cursor,
					       "max_chars", spv_int(BRIDGE_WATCH_PAGE), NULL));

		if (!page)
			return NULL;

		if (spv_has(page, "output"))
			sp_buf_add(buffer, text_of(spv_get(page, "output")));

		if (spv_has(page, "cursor"))
			cursor = spv_get(page, "cursor");

		if (!spv_truthy(spv_get(page, "more")))
			break;
	}

	text = sp_buf_str(buffer);

	/* A tail that starts inside a line starts at the next one. */

	if (!aligned) {
		ssize_t newline = sp_find(text, "\n");
		ssize_t skip = newline + 1;

		self->cursor = spv_int(spv_as_int(self->cursor, 0) + chars_before(text, skip));
		text += skip;
	}

	cut = sp_rfind(text, "\n") + 1;

	if (cut) {
		int64_t length = chars_before(text, cut);

		finished(self, sp_strndup(text, (size_t)cut), spv_as_int(self->cursor, 0));
		self->cursor = spv_int(spv_as_int(self->cursor, 0) + length);
		self->progress_at = self->clock(self->clock_ctx);
	}

	given = spv_get(page, "state");

	if (!spv_truthy(given))
		given = spv_get(mine, "state");

	state = given ? spv_to_str(given) : NULL;

	if (!same_text(state, self->state)) {
		follower_notice(self, sp_fmt("%s: %s", self->session, state ? state : "None"));
		self->state = state;
	}

	progress(self, text + cut, state);

	return state;
}

/**
 * @brief The default pause between polls: a real sleep, cut short by Ctrl-C.
 *
 * @param ctx      Unused.
 * @param seconds  How long.
 */

static void real_sleep(void *ctx, double seconds)
{
	sp_time_sleep(seconds);
}

/**
 * @brief Pauses through the watch's sleeper.
 *
 * @param opts     The watch's settings.
 * @param seconds  How long.
 * @return 0; -1 with the error the sleeper left pending.
 */

static int pause_for(const struct bridge_watch_watch_opts *opts, double seconds)
{
	if (opts->sleep)
		opts->sleep(opts->sleep_ctx, seconds);
	else
		real_sleep(NULL, seconds);

	return sp_err() ? -1 : 0;
}

/**
 * @brief Follows a session, or each newest running session in turn.
 *
 * A bridge that stops answering is waited for, unless the watch is to run
 * once. With no session named, a session that ends, or that a restarted
 * bridge no longer has, is followed by the next one, from its start.
 *
 * @param client     The bridge's tools.
 * @param state_dir  SPEAR's state directory.
 * @param session    The session to follow; NULL for the newest running one.
 * @param opts       How to run; NULL for BRIDGE_WATCH_WATCH_OPTS_DEFAULT.
 * @return 0 when the named session ended or the single pass is done; -1
 *         with a pending error.
 * @exception BridgeUnreachable in a single pass, when the bridge is silent.
 * @exception WatchError when the bridge does not have the named session.
 * @exception KeyboardInterrupt when interrupted.
 */

int bridge_watch_watch(struct client *client, const char *state_dir, const char *session,
		       const struct bridge_watch_watch_opts *opts)
{
	static const struct bridge_watch_watch_opts defaults = BRIDGE_WATCH_WATCH_OPTS_DEFAULT;
	FILE *out;
	bool waiting = false, unreachable = false;
	int64_t tail;

	opts = opts ? opts : &defaults;
	out = opts->out ? opts->out : stdout;
	tail = opts->tail;

	for (;;) {
		const char *current = session;
		struct follower *follower;
		int64_t failing = 0;
		bool gone = false;

		if (!current) {
			sp_val *listed = client_call(client, "list_sessions", spv_dict());

			if (!listed) {
				if (!sp_err_is(&BridgeUnreachable) || opts->once)
					return -1;

				if (!unreachable) {
					fprintf(out, "\033[2m── %s; retrying ──\033[0m\n", sp_err_msg());
					fflush(out);
					unreachable = true;
				}

				sp_err_clear();

				if (pause_for(opts, fmin(10.0, opts->interval * 4)) < 0)
					return -1;

				continue;
			}

			if (unreachable) {
				fputs("\033[2m── the bridge answers again ──\033[0m\n", out);
				fflush(out);
				unreachable = false;
			}

			current = spv_get_str(bridge_watch_newest_running(spv_get(listed,
										  "bridge_sessions")),
					      "session");
		}

		if (!current) {
			if (!waiting) {
				fputs("\033[2m── no bridge session is running: waiting for one "
				      "──\033[0m\n", out);
				fflush(out);
				waiting = true;
			}

			if (opts->once)
				return 0;

			if (pause_for(opts, opts->interval * 2) < 0)
				return -1;

			continue;
		}

		waiting = false;
		follower = follower_new(client, current, state_dir, out, tail,
					SP_TEMP(struct follower_opts, { .live = opts->live }));

		for (;;) {
			const char *state = follower_poll(follower);

			if (sp_err()) {
				if (sp_err_is(&BridgeUnreachable)) {
					if (opts->once)
						return -1;

					if (!failing)
						follower_notice(follower,
								sp_fmt("%s; retrying", sp_err_msg()));

					sp_err_clear();
					failing += 1;

					if (pause_for(opts, fmin(10.0, opts->interval *
								 pow(2, failing < 4 ? failing : 4))) < 0)
						return -1;

					continue;
				}

				if (!sp_err_is(&WatchError))
					return -1;

				/* A restarted bridge has none of its former sessions. */

				if (session || !failing)
					return -1;

				sp_err_clear();
				follower_notice(follower, sp_fmt("%s is gone from the bridge", current));
				gone = true;
				break;
			}

			if (failing) {
				follower_notice(follower, "the bridge answers again");
				failing = 0;
			}

			if (opts->once)
				return 0;

			if (state && sp_startswith(state, "exited"))
				break;

			if (pause_for(opts, opts->interval) < 0)
				return -1;
		}

		clear_live(follower);

		if (session)
			return 0;

		if (gone)
			continue;

		/* The next session is followed from its start. */

		tail = -1;
	}
}

/**
 * @brief Runs "spear-connect watch".
 *
 * @param argc  Number of arguments, the program name included.
 * @param argv  [SESSION_ID] [--state-dir DIR] [--url URL] [--interval S]
 *              [--tail CHARS] [--once].
 * @return 0; 1 on a watch error; 2 on a usage error; 130 when interrupted.
 */

int bridge_watch_main(int argc, char **argv)
{
	struct sp_args_parser_opt popts = {
		.prog = "spear-connect watch",
		.description = "Follow a SPEAR session started from ChatGPT (read-only).",
	};
	struct bridge_watch_watch_opts opts = BRIDGE_WATCH_WATCH_OPTS_DEFAULT;
	struct sp_args *parser = sp_args_new(&popts);
	const char *session, *state_dir, *token;
	struct client *client;
	sp_val *args;
	int status;

	sp_args_add(parser, "session", SP_TEMP(struct sp_args_opt, {
		.nargs = SP_ARGS_NARGS_OPTIONAL,
		.help = "a bridge session id; default: the newest running one, waiting for "
			"one if none" }));
	sp_args_add(parser, "--state-dir", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_STATE_DIR", "/state")) }));
	sp_args_add(parser, "--url", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_env_get("SPEAR_BRIDGE_URL", bridge_watch_default_url())) }));
	sp_args_add(parser, "--interval", SP_TEMP(struct sp_args_opt, { .dflt = spv_float(1.0),
		.type = &sp_args_type_float,
		.help = "seconds between polls" }));
	sp_args_add(parser, "--tail", SP_TEMP(struct sp_args_opt, { .dflt = spv_int(4000),
		.type = &sp_args_type_int,
		.help = "console characters shown from before the start (-1: all)" }));
	sp_args_add(parser, "--once", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE, .help = "print what is there, then stop" }));
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	session = sp_args_get_str(args, "session");

	if (session && !sp_isalnum(sp_replace(session, "-", ""))) {
		sp_args_error(parser, "a session id is letters and digits");

		return sp_args_exit_code();
	}

	sp_sigint_install();
	state_dir = sp_args_get_str(args, "state_dir");
	opts.interval = spv_as_float(sp_args_get(args, "interval"), 1.0);
	opts.tail = sp_args_get_int(args, "tail", 4000);
	opts.once = spv_truthy(sp_args_get(args, "once"));
	token = bridge_watch_load_token(state_dir);
	status = -1;

	if (token) {
		client = client_new(sp_args_get_str(args, "url"), token);
		status = bridge_watch_watch(client, state_dir, session, &opts);
	}

	if (status == 0)
		return 0;

	if (sp_err_is(&KeyboardInterrupt)) {
		sp_err_clear();
		fputs("\n", stdout);

		return 130;
	}

	if (sp_err_is(&WatchError)) {
		fprintf(stderr, "spear-connect watch: %s\n", sp_err_msg());
		sp_err_clear();

		return 1;
	}

	return 1;
}
