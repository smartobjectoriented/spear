/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A SPEAR session driven over MCP, for an assistant that is not SPEAR: the
 * sessions the bridge starts on pipes, the audit it reads back, the local
 * supervisor it may start, the JSON-RPC exchange of both protocol eras, and
 * the HTTP server that carries it on the loopback behind a token.
 */

#include <client/bridge/chatgpt_bridge.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_httpd.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_thread.h>
#include <common/sp_time.h>

#include <client/agent/integration/agent_context.h>
#include <client/bridge/bridge_subscriptions.h>
#include <client/bridge/bridge_webhooks.h>
#include <client/models/thinking.h>
#include <client/state/result_store.h>
#include <client/supervisor/local_supervisor.h>
#include <client/supervisor/local_supervisor_review.h>

SP_EXC_DEFINE(chatgpt_bridge_ToolError, Exception);

/*
 * Console escapes a reader never sees: CSI sequences, OSC strings, and the
 * markers that bracket the invisible part of a prompt.
 */

#define ANSI_PATTERN                                                                   \
	"\\x1b\\[[0-?]*[ -/]*[@-~]|\\x1b\\][^\\x07\\x1b]*(?:\\x07|\\x1b\\\\)|[\\x01\\x02]"
#define ID_PATTERN "^[A-Za-z0-9_.-]{1,128}$"

/**
 * @brief Gives the directory the client is installed in.
 *
 * The default state directory, and where the default launcher,
 * spear-chat.sh, is looked for.
 *
 * @return Its absolute path.
 */

const char *chatgpt_bridge_app_dir(void)
{
	return sp_app_dir();
}

/**
 * @brief Gives the serverInfo the bridge announces.
 *
 * @return {"name": "spear-bridge", "version": "2"}; shared, never modified.
 */

sp_val *chatgpt_bridge_server_info(void)
{
	static sp_val *info;

	if (!info)
		info = spv_dict_of("name", spv_str(CHATGPT_BRIDGE_SERVER_NAME),
				   "version", spv_str("2"), NULL);

	return info;
}

/**
 * @brief Lists the revisions that carry their version on every request.
 *
 * @return The versions; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_modern_versions(void)
{
	static const struct sp_strv *versions;

	if (!versions)
		versions = sp_strv_of("2026-07-28", NULL);

	return versions;
}

/**
 * @brief Lists the revisions that open a session with initialize.
 *
 * @return The versions, newest first; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_legacy_versions(void)
{
	static const struct sp_strv *versions;

	if (!versions)
		versions = sp_strv_of("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", NULL);

	return versions;
}

/**
 * @brief Lists every revision served: the modern ones, then the legacy ones.
 *
 * @return The versions; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_supported_versions(void)
{
	static struct sp_strv *versions;

	if (!versions) {
		struct sp_strv *all = sp_strv_copy(chatgpt_bridge_modern_versions());

		sp_strv_extend(all, chatgpt_bridge_legacy_versions());
		versions = all;
	}

	return versions;
}

/**
 * @brief Lists the origins a request may name when the operator adds none.
 *
 * A request that names another Origin is refused: no page in a browser
 * drives the bridge.
 *
 * @return ChatGPT's origins; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_default_origins(void)
{
	static const struct sp_strv *origins;

	if (!origins)
		origins = sp_strv_of("https://chatgpt.com", "https://chat.openai.com", NULL);

	return origins;
}

/**
 * @brief Lists the flags a client may add when the operator names none.
 *
 * Which corpus, and whether the stored conversation is used. A backend or
 * permission flag is the operator's decision.
 *
 * @return The flags; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_default_allowed(void)
{
	static const struct sp_strv *allowed;

	if (!allowed)
		allowed = sp_strv_of("--fresh", "--here", "--single-root", "--corpus", "--project",
				     "--checkout", "--with", "--without", NULL);

	return allowed;
}

/**
 * @brief Gives the spear-chat flags that are followed by a value.
 *
 * @return The flags; shared, never modified.
 */

const struct sp_set *chatgpt_bridge_takes_value(void)
{
	static const struct sp_set *flags;

	if (!flags)
		flags = sp_set_of("--corpus", "--project", "--checkout", "--with", "--without",
				  "--provider", "--model", "--pod-host", "--pod-port", "--record",
				  "--replay", NULL);

	return flags;
}

/**
 * @brief Gives the program a supervisor is started through.
 *
 * @return SPEAR_SUPERVISOR_LAUNCHER as it stood when first asked, else
 *         /usr/local/bin/spear-supervisor.
 */

const char *chatgpt_bridge_supervisor_launcher(void)
{
	static const char *launcher;

	if (!launcher)
		launcher = sp_env_get("SPEAR_SUPERVISOR_LAUNCHER", "/usr/local/bin/spear-supervisor");

	return launcher;
}

/**
 * @brief Lists the reviewers a supervisor may be started with.
 *
 * @return "predicate", "local", "openai"; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_reviewers(void)
{
	static const struct sp_strv *reviewers;

	if (!reviewers)
		reviewers = sp_strv_of("predicate", "local", "openai", NULL);

	return reviewers;
}

/**
 * @brief Lists the repair architects a supervisor may be started with.
 *
 * @return "" (none), "local", "openai"; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_repairs(void)
{
	static const struct sp_strv *repairs;

	if (!repairs)
		repairs = sp_strv_of("", "local", "openai", NULL);

	return repairs;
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
 * @brief Names the type of a value, as an error message names it.
 *
 * @param value  Any value; NULL is None.
 * @return "NoneType", "bool", "int", "float", "str", "list" or "dict".
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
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
 * @brief Converts a value to an integer as an explicit integer conversion
 *        does: numbers truncated, numeric text read, anything else refused.
 *
 * @param value  The value; NULL is None.
 * @param out    Set to the integer.
 * @return 0; -1 with a pending error.
 * @exception ValueError for text that is not an integer, or a NaN.
 * @exception OverflowError for an infinity.
 * @exception TypeError for None, a list or a dict.
 */

static int to_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
	case SPV_INT:
		*out = spv_as_int(value, 0);

		return 0;
	case SPV_FLOAT: {
		double number = spv_as_float(value, 0);

		if (number != number)
			return SP_RAISE_INT(&ValueError, "cannot convert float NaN to integer");

		if (number > 9.2e18 || number < -9.2e18)
			return SP_RAISE_INT(&OverflowError,
					    "cannot convert float infinity to integer");

		*out = (int64_t)number;

		return 0;
	}
	case SPV_STR:
		if (sp_parse_int(spv_as_str(value), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(value)));
	default:
		return SP_RAISE_INT(&TypeError,
				    "int() argument must be a string, a bytes-like object or a "
				    "real number, not '%s'",
				    type_name(value));
	}
}

/**
 * @brief Reads an integer argument of a tool, with its default.
 *
 * @param arguments  The tool's arguments.
 * @param key        The argument.
 * @param dflt       Its value when absent.
 * @param out        Set to the integer.
 * @return 0; -1 with a pending error, as to_int().
 */

static int arg_int(const sp_val *arguments, const char *key, int64_t dflt, int64_t *out)
{
	if (!spv_has(arguments, key)) {
		*out = dflt;

		return 0;
	}

	return to_int(spv_get(arguments, key), out);
}

/**
 * @brief Gives the pattern of the console escapes clean() removes.
 *
 * @return The compiled pattern.
 */

static const struct sp_re *ansi(void)
{
	static const struct sp_re *pattern;

	if (!pattern)
		pattern = sp_re_compile(ANSI_PATTERN, 0);

	return pattern;
}

/**
 * @brief Gives the pattern of an audit session id.
 *
 * @return The compiled pattern.
 */

static const struct sp_re *id_pattern(void)
{
	static const struct sp_re *pattern;

	if (!pattern)
		pattern = sp_re_compile(ID_PATTERN, 0);

	return pattern;
}

/**
 * @brief Reduces console bytes to what a reader sees.
 *
 * No colour, no control sequence, and a line redrawn with a carriage return
 * once, in its last state.
 *
 * @param raw  The console as the session wrote it.
 * @return The cleaned text.
 */

char *chatgpt_bridge_clean(const char *raw)
{
	char *text = sp_re_sub(ansi(), "", sp_replace(raw, "\r\n", "\n"), 0);
	struct sp_strv *lines = sp_split(text, "\n");

	/* A status line redrawn with \r leaves only its last state. */

	for (size_t i = 0; i < lines->len; i++) {
		ssize_t at = sp_rfind(lines->items[i], "\r");

		if (at >= 0)
			lines->items[i] = lines->items[i] + at + 1;
	}

	return sp_join("\n", lines);
}

/**
 * @brief Cuts a slice of a text from a cursor.
 *
 * Positions count characters, not bytes.
 *
 * @param text       The whole text.
 * @param cursor     Where to start: a number, numeric text, or None for 0;
 *                   clamped to the text.
 * @param max_chars  Most characters to return.
 * @param end        Set to where the next slice starts.
 * @param more       Set when text remains after it.
 * @return The slice; NULL with a pending error.
 * @exception ValueError, TypeError when the cursor is not a number.
 */

char *chatgpt_bridge_page(const char *text, const sp_val *cursor, int64_t max_chars,
			  int64_t *end, bool *more)
{
	int64_t length = (int64_t)sp_cplen(text), start = 0, stop;

	if (spv_truthy(cursor) && to_int(cursor, &start) < 0)
		return NULL;

	start = start < 0 ? 0 : start > length ? length : start;
	stop = start + max_chars < length ? start + max_chars : length;
	*end = stop;
	*more = stop < length;

	return sp_cpslice(text, start, stop);
}

/**
 * @brief Gives the reasons a reader is allowed to state.
 *
 * The runtime's own vocabulary of terminal reasons, read from its source
 * rather than copied.
 *
 * @return The reason values; shared, never modified.
 */

const struct sp_set *turn_recording_known_reasons(void)
{
	static struct sp_set *reasons;

	if (!reasons) {
		struct sp_set *all = sp_set_new();

		for (int reason = RUNTIME_TERMINAL_REASON_COMPLETED;
		     reason <= RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED; reason++)
			sp_set_add(all, runtime_terminal_reason_str(static_cast<runtime_terminal_reason>(reason)));

		reasons = all;
	}

	return reasons;
}

/**
 * @brief Names the recording of one session.
 *
 * @param path  Its turns.jsonl.
 * @return The reader.
 */

struct turn_recording *turn_recording_new(const char *path)
{
	struct turn_recording *self = SP_NEW(struct turn_recording);

	self->path = path;

	return self;
}

/**
 * @brief Takes the cursor for the next submission.
 *
 * An absent recording is a session that has not written a turn yet: its
 * cursor is the empty file's own. A file that cannot be read at all, or that
 * changed between being named and being opened, yields no cursor rather
 * than a confident 0.
 *
 * @param self  The recording.
 * @return The cursor; NULL, with no error, when there is none.
 */

struct turn_recording_cursor *turn_recording_end(const struct turn_recording *self)
{
	struct turn_recording_cursor *cursor;
	struct sp_stat named, opened;
	off_t position;
	int fd;

	if (sp_fs_stat(self->path, &named) < 0) {
		bool missing = sp_err_is(&FileNotFoundError);

		sp_err_clear();

		if (!missing)
			return NULL;

		cursor = SP_NEW(struct turn_recording_cursor);
		cursor->missing = true;

		return cursor;
	}

	fd = sp_fd_open(self->path, O_RDONLY, 0);

	if (fd < 0) {
		sp_err_clear();

		return NULL;
	}

	/*
	 * The identity is device and inode, not size or mtime: those change as
	 * the recording grows, which is the normal case. A file that changed
	 * between stat and open, or that is not a file one reads, gives no
	 * trustworthy end.
	 */

	if (sp_fd_stat(fd, &opened) < 0 || S_ISDIR(opened.mode) || opened.dev != named.dev ||
	    opened.ino != named.ino) {
		sp_err_clear();
		sp_fd_close(fd);
		sp_err_clear();

		return NULL;
	}

	position = lseek(fd, 0, SEEK_END);
	sp_fd_close(fd);
	sp_err_clear();

	if (position < 0)
		return NULL;

	cursor = SP_NEW(struct turn_recording_cursor);
	cursor->position = position;
	cursor->dev = opened.dev;
	cursor->ino = opened.ino;
	cursor->missing = false;

	return cursor;
}

/**
 * @brief Reads the bytes a turn appended to the recording after a cursor.
 *
 * The identity is checked on the descriptor that was read, so a file swapped
 * between the stat and the open cannot pass for the one meant.
 *
 * @param self    The recording.
 * @param cursor  The cursor taken at submission.
 * @param window  Set to the bytes from the cursor to the size the file has.
 * @return True when the window was read whole from the same file.
 */

static bool recording_window(const struct turn_recording *self,
			     const struct turn_recording_cursor *cursor, struct sp_buf *window)
{
	int64_t start = cursor->missing ? 0 : cursor->position, wanted;
	struct sp_stat opened;
	char chunk[65536];
	int fd = sp_fd_open(self->path, O_RDONLY, 0);

	if (fd < 0) {
		sp_err_clear();

		return false;
	}

	if (sp_fd_stat(fd, &opened) < 0 || S_ISDIR(opened.mode) ||
	    (!cursor->missing && (opened.dev != cursor->dev || opened.ino != cursor->ino)) ||
	    opened.size < start || lseek(fd, start, SEEK_SET) < 0) {
		sp_err_clear();
		sp_fd_close(fd);
		sp_err_clear();

		return false;
	}

	wanted = opened.size - start;

	while ((int64_t)window->len < wanted) {
		size_t room = (size_t)(wanted - (int64_t)window->len);
		ssize_t got = sp_fd_read(fd, chunk, room < sizeof(chunk) ? room : sizeof(chunk));

		if (got < 0) {
			sp_err_clear();
			sp_fd_close(fd);
			sp_err_clear();

			return false;
		}

		if (got == 0)
			break;

		sp_buf_addn(window, chunk, (size_t)got);
	}

	sp_fd_close(fd);
	sp_err_clear();

	/*
	 * A short read means the last line may be half written: no reason
	 * rather than a stale or partial one.
	 */

	return (int64_t)window->len == wanted;
}

/**
 * @brief Reads the reason a turn ended with, from the bytes after a cursor.
 *
 * The window is what the submission's own turn appended. A file replaced,
 * truncated or rewritten under the cursor reads as no reason. Only one
 * complete turn_end in the window is taken; none if the window is
 * ambiguous, holds a line that is not a record, or carries a reason that is
 * not a known one.
 *
 * @param self    The recording.
 * @param cursor  The cursor taken at submission; NULL for none.
 * @return The reason; NULL, with no error, when none may be stated.
 */

const char *turn_recording_reason(const struct turn_recording *self,
				  const struct turn_recording_cursor *cursor)
{
	struct sp_buf *window = sp_buf_new();
	const char *found = NULL;
	struct sp_strv *lines;

	if (!cursor || !recording_window(self, cursor, window))
		return NULL;

	/* A NUL byte is never part of a record. */

	if (strlen(sp_buf_str(window)) != window->len)
		return NULL;

	lines = sp_split(sp_replace(sp_replace(sp_buf_str(window), "\r\n", "\n"), "\r", "\n"),
			 "\n");

	for (size_t i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		sp_val *record, *reason;

		if (!*sp_strip_chars(line, " \t\n\r\x0b\x0c"))
			continue;

		/*
		 * A line that is not a record is a partial write, or a file
		 * rewritten under the cursor: no reason to take either way.
		 */

		if (!sp_utf8_valid(line, strlen(line)))
			return NULL;

		record = sp_json_loads(line);

		if (!record) {
			sp_err_clear();

			return NULL;
		}

		if (!spv_is_dict(record))
			return NULL;

		if (!sp_streq(spv_get_str(record, "kind"), "turn_end"))
			continue;

		/* Ambiguous: two markers for one submission. */

		if (found)
			return NULL;

		reason = spv_get(record, "terminal_reason");

		if (!spv_is_str(reason) ||
		    !sp_set_has(turn_recording_known_reasons(), spv_as_str(reason)))
			return NULL;

		found = spv_as_str(reason);
	}

	return found;
}

/**
 * @brief The child of a session and the pipes it was started with.
 */

struct spear_process_child {
	struct sp_popen *popen;
};

static void read_console(void *ctx);
static char *observe_locked(struct spear_process *self);

/**
 * @brief Starts a session and the thread that reads its console.
 *
 * The child runs in a process group of its own, so an interrupt reaches the
 * whole turn as Ctrl-C at a terminal does, and nothing of the bridge.
 *
 * @param session_id  The bridge session id.
 * @param command     The launcher and its arguments.
 * @param cwd         Working directory of the session.
 * @param env         Its whole environment: a dict of name to text.
 * @param log_dir     Existing directory for console.log, inputs.jsonl and
 *                    the session's trace and turn recording.
 * @param sink        Takes each turn's end; NULL for none.
 * @param sink_ctx    Passed to the sink.
 * @param group       Supervision group; NULL for none.
 * @return The running session; NULL with a pending error.
 * @exception OSError when the console log cannot be opened or the launcher
 *            cannot be started.
 */

struct spear_process *spear_process_new(const char *session_id, const struct sp_strv *command,
					const char *cwd, const sp_val *env,
					const char *log_dir, bridge_events_sink_fn sink,
					void *sink_ctx, const char *group)
{
	struct spear_process *self = SP_NEW(struct spear_process);
	struct sp_proc_opts opts = { 0 };
	struct sp_strv *envp;

	self->session_id = session_id;
	self->group = group;
	self->command = sp_strv_copy(command);
	self->cwd = cwd;
	self->started = sp_time_now();
	self->log_dir = log_dir;
	self->trace_file = sp_path_join(log_dir, "trace.jsonl", NULL);
	self->turns_file = sp_path_join(log_dir, "turns.jsonl", NULL);

	/*
	 * What was sent, as sent: the console of a piped session never echoes
	 * it, and an operator following the session needs the question beside
	 * its answer.
	 */

	self->inputs_file = sp_path_join(log_dir, "inputs.jsonl", NULL);
	self->raw = sp_buf_new();
	self->prompts = 0;
	self->sent = 0;
	self->pending = NULL;
	self->last_reason = NULL;
	self->lock = sp_cond_new();
	self->tracker = turn_tracker_new(session_id, SP_TEMP(struct turn_tracker_opts, {
		.sink = sink, .sink_ctx = sink_ctx, .group = group }));
	self->turns = turn_recording_new(self->turns_file);
	self->console = fopen(sp_path_join(log_dir, "console.log", NULL), "a");

	if (!self->console)
		return static_cast<struct spear_process*>(sp_raise_errno(errno, sp_path_join(log_dir, "console.log", NULL)));

	/*
	 * Its own process group, so an interrupt reaches the whole turn as
	 * Ctrl-C at a terminal does, and nothing of the bridge.
	 */

	envp = sp_env_to_envp(env);
	opts.cwd = self->cwd;
	opts.env = envp;
	opts.stdin_mode = SP_PROC_PIPE;
	opts.stdout_mode = SP_PROC_PIPE;
	opts.stderr_mode = SP_PROC_STDOUT;
	opts.start_new_session = true;
	self->process = SP_NEW(struct spear_process_child);
	self->process->popen = sp_popen_new(command, &opts);

	if (!self->process->popen) {
		struct sp_err_state *error = sp_err_fetch();

		fclose(self->console);
		sp_err_restore(error);

		return NULL;
	}

	self->reader = sp_thread_spawn(read_console, self, "spear-session-reader", true);

	if (!self->reader)
		return NULL;

	return self;
}

/**
 * @brief Body of the reader thread: takes the session's output as it comes.
 *
 * The reader is the first to see the prompt come back, and may be the only
 * one: a turn may end with no call but it.
 *
 * @param ctx  The struct spear_process.
 */

static void read_console(void *ctx)
{
	struct spear_process *self = static_cast<struct spear_process*>(ctx);
	size_t mark = strlen(CHATGPT_BRIDGE_PROMPT_MARK);

	for (;;) {
		struct sp_buf *bytes = sp_buf_new();
		size_t length = 0;
		char *chunk = sp_popen_stdout_read(self->process->popen, 65536, &length);
		const char *text, *tail;
		size_t kept;

		if (!chunk || !length) {
			sp_err_clear();
			break;
		}

		/* A NUL byte cannot be kept in the console text: it is dropped. */

		for (size_t i = 0; i < length; i++) {
			if (chunk[i])
				sp_buf_addc(bytes, chunk[i]);
		}

		text = sp_utf8_replace(bytes->data ? bytes->data : "", bytes->len);

		sp_cond_acquire(self->lock);
		kept = self->raw->len < mark ? self->raw->len : mark;
		tail = sp_strndup((self->raw->data ? self->raw->data : "") + self->raw->len - kept,
				  kept);
		sp_buf_add(self->raw, text);
		self->prompts += (int64_t)sp_count(sp_cat(tail, text, NULL),
						    CHATGPT_BRIDGE_PROMPT_MARK) -
				 (int64_t)sp_count(tail, CHATGPT_BRIDGE_PROMPT_MARK);
		fputs(text, self->console);
		fflush(self->console);
		observe_locked(self);
		sp_err_clear();
		sp_cond_notify_all(self->lock);
		sp_cond_release(self->lock);
	}

	sp_popen_wait(self->process->popen, SP_NO_TIMEOUT);
	sp_err_clear();
	sp_popen_stdout_close(self->process->popen);

	sp_cond_acquire(self->lock);
	fclose(self->console);
	self->console = NULL;
	observe_locked(self);
	sp_err_clear();
	sp_cond_notify_all(self->lock);
	sp_cond_release(self->lock);
}

/**
 * @brief Tells whether the session's process still runs.
 *
 * @param self  The session.
 * @return True until it has exited.
 */

bool spear_process_alive(const struct spear_process *self)
{
	return !sp_popen_poll(self->process->popen);
}

/**
 * @brief Names the session's state.
 *
 * Every message is answered by a prompt once its turn is over; the first
 * prompt is the session being ready.
 *
 * @param self  The session.
 * @return "idle", "running" or "exited (<status>)".
 */

char *spear_process_state(struct spear_process *self)
{
	if (!spear_process_alive(self))
		return sp_fmt("exited (%d)", sp_popen_returncode(self->process->popen));

	/*
	 * Every message is answered by a prompt once its turn is over; the
	 * first prompt is the session being ready.
	 */

	return sp_strdup(self->prompts > self->sent ? "idle" : "running");
}

/**
 * @brief Keeps the reason of the turn that just ended, from the recording.
 *
 * Only a turn_end the session appended after this submission's own cursor;
 * a turn still running, or one that ended with no marker, gets none. The
 * reason is kept for as long as the session lives: a question asked next
 * has not earned one yet.
 *
 * @param self   The session, its lock held.
 * @param state  The state just read.
 */

static void turn_reason_locked(struct spear_process *self, const char *state)
{
	if (!sp_streq(state, "idle") || !self->pending)
		return;

	self->last_reason = turn_recording_reason(self->turns, self->pending);
	self->pending = NULL;
}

/**
 * @brief Reads the state, and ends the open turn whenever it has ended.
 *
 * Every thread that may see a turn leave "running" goes through here under
 * the one lock, so the end of a turn is emitted once, from whichever saw it
 * first: the prompt came back ("idle"), or the session stopped on it. The
 * session's first prompt ends nothing: no turn was sent yet.
 *
 * @param self  The session, its lock held.
 * @return The state.
 */

static char *observe_locked(struct spear_process *self)
{
	char *state = spear_process_state(self);

	if (sp_streq(state, "idle")) {
		turn_reason_locked(self, state);
		turn_tracker_finish(self->tracker, BRIDGE_EVENTS_OUTCOME_IDLE, NULL, NULL, NULL);
	} else if (!sp_streq(state, "running")) {
		/*
		 * The session left on the open turn: the end is the interrupt
		 * the bridge marked for it, else the exit.
		 */

		turn_tracker_finish(self->tracker,
				    turn_tracker_marked_interrupted(self->tracker) ?
					    BRIDGE_EVENTS_OUTCOME_INTERRUPTED :
					    BRIDGE_EVENTS_OUTCOME_EXITED,
				    NULL, NULL, NULL);
	}

	return state;
}

/**
 * @brief Reads the state and emits the end of the open turn if it has ended.
 *
 * @param self  The session.
 * @return The state, as spear_process_state().
 */

char *spear_process_observe(struct spear_process *self)
{
	char *state;

	sp_cond_acquire(self->lock);
	state = observe_locked(self);
	sp_cond_release(self->lock);

	return state;
}

/**
 * @brief Writes a message to the session.
 *
 * A message to an idle session is a submitted turn; one sent while a turn
 * runs is the answer to the question it asks, and starts no turn of its own.
 * A multi-line message is sent as one bracketed paste. The message is also
 * recorded beside the console.
 *
 * @param self     The session.
 * @param message  The text; line ends are normalised.
 * @return True when a turn was running; false also on error, so test
 *         sp_err().
 * @exception chatgpt_bridge_ToolError when the session has exited.
 * @exception OSError when the record or the session's pipe cannot be written.
 */

bool spear_process_send(struct spear_process *self, const char *message)
{
	char *text, *data, *line;
	sp_val *record;
	bool busy;
	int status;

	if (!spear_process_alive(self))
		return sp_raise(&chatgpt_bridge_ToolError, "session %s has exited",
				self->session_id), false;

	text = sp_strip_chars(sp_replace(message, "\r\n", "\n"), "\n");

	if (sp_contains(text, "\n"))
		data = sp_cat(CHATGPT_BRIDGE_PASTE_START, text, CHATGPT_BRIDGE_PASTE_END, "\n", NULL);
	else
		data = sp_cat(text, "\n", NULL);

	/*
	 * An answer to a question asked mid-turn starts no turn of its own, so
	 * it awaits no prompt of its own either.
	 */

	sp_cond_acquire(self->lock);
	busy = sp_streq(observe_locked(self), "running");

	if (!busy) {
		/*
		 * A submitted turn: the reason describe() showed belonged to the
		 * turn now closed, and only a turn_end appended after the
		 * recording's present end belongs to this one.
		 */

		self->sent += 1;
		turn_tracker_start_turn(self->tracker, NULL);
		self->last_reason = NULL;
		self->pending = turn_recording_end(self->turns);
	}

	record = spv_dict_of("time", spv_str(sp_time_strftime("%Y-%m-%dT%H:%M:%S%z",
							      sp_time_now(), true)),
			     "text", spv_str(text), "mid_turn", spv_bool(busy),
			     "console_chars",
			     spv_int((int64_t)sp_cplen(chatgpt_bridge_clean(
				     self->raw->data ? self->raw->data : ""))),
			     NULL);
	line = sp_cat(sp_json_dumps_ex(record, SP_JSON_UNICODE, -1), "\n", NULL);
	status = sp_fs_append_text(self->inputs_file, line);
	sp_cond_release(self->lock);

	if (status < 0)
		return false;

	if (sp_popen_stdin_write(self->process->popen, data, strlen(data)) < 0)
		return false;

	return busy;
}

/**
 * @brief Waits for the running turn to finish.
 *
 * @param self     The session.
 * @param seconds  Longest wait.
 * @return The state when the wait ended.
 */

char *spear_process_wait(struct spear_process *self, double seconds)
{
	double deadline = sp_time_monotonic() + seconds;
	char *state;

	sp_cond_acquire(self->lock);

	while (sp_streq(observe_locked(self), "running")) {
		double left = deadline - sp_time_monotonic();

		if (left <= 0)
			break;

		sp_cond_wait(self->lock, left < 1.0 ? left : 1.0);
	}

	state = observe_locked(self);
	sp_cond_release(self->lock);

	return state;
}

/**
 * @brief Gives the console so far, cleaned.
 *
 * @param self  The session.
 * @return The text, as chatgpt_bridge_clean() leaves it.
 */

char *spear_process_text(struct spear_process *self)
{
	char *text;

	sp_cond_acquire(self->lock);
	text = chatgpt_bridge_clean(self->raw->data ? self->raw->data : "");
	sp_cond_release(self->lock);

	return text;
}

/**
 * @brief Interrupts the running turn, as Ctrl-C at the terminal.
 *
 * @param self  The session.
 */

void spear_process_interrupt(struct spear_process *self)
{
	/*
	 * The mark rides the lock with the observation, so an interrupt either
	 * ends the turn it reached or marked nothing.
	 */

	sp_cond_acquire(self->lock);

	if (sp_streq(spear_process_state(self), "running"))
		turn_tracker_mark_interrupted(self->tracker);

	sp_cond_release(self->lock);

	if (spear_process_alive(self))
		sp_popen_killpg(self->process->popen, SIGINT);
}

/**
 * @brief Ends the session: asks, then terminates, then kills.
 *
 * @param self   The session.
 * @param grace  Seconds given to each step (10 for a tool call).
 */

void spear_process_stop(struct spear_process *self, double grace)
{
	struct sp_popen *child = self->process->popen;

	if (!spear_process_alive(self))
		return;

	if (sp_popen_stdin_write(child, "exit\n", 5) == 0) {
		sp_popen_stdin_close(child);
	} else if (sp_err_is(&OSError)) {
		sp_err_clear();
	} else {
		return;
	}

	if (!sp_popen_wait(child, grace)) {
		if (sp_err())
			return;

		if (sp_popen_killpg(child, SIGTERM) < 0)
			return;

		if (!sp_popen_wait(child, grace)) {
			if (sp_err())
				return;

			if (sp_popen_killpg(child, SIGKILL) < 0)
				return;
		}
	}

	/* The turn an interrupted or stopped session was on ends here. */

	spear_process_observe(self);
}

/**
 * @brief Describes the session for list_sessions and start_session.
 *
 * @param self  The session.
 * @return A dict: session, state, cwd, command, started, messages_sent,
 *         console_chars, group and last_terminal_reason when there is one,
 *         and the tracker's observation of the turns.
 */

sp_val *spear_process_describe(struct spear_process *self)
{
	sp_val *out = spv_dict_of(
		"session", spv_str(self->session_id),
		"state", spv_str(spear_process_state(self)),
		"cwd", spv_str(self->cwd),
		"command", spv_from_strv(self->command),
		"started", spv_str(sp_time_strftime("%Y-%m-%dT%H:%M:%S", self->started, true)),
		"messages_sent", spv_int(self->sent),
		"console_chars", spv_int((int64_t)sp_cplen(spear_process_text(self))), NULL);

	/*
	 * Additive: the tracker's observation of the turns. A client that reads
	 * it verifies its own dispatch against it; one that does not sees keys
	 * it ignores.
	 */

	if (!sp_empty(self->group))
		spv_set_str(out, "group", self->group);

	if (!sp_empty(self->last_reason))
		spv_set_str(out, "last_terminal_reason", self->last_reason);

	spv_update(out, turn_tracker_describe(self->tracker));

	return out;
}

/**
 * @brief Reads the pid a file records, while it still runs the supervisor.
 *
 * A pid reused by another program is not reported as one.
 *
 * @param pid_file  The file the supervisor's launcher writes.
 * @return The pid as an int; NULL, with no error, when none runs.
 */

sp_val *chatgpt_bridge_supervisor_alive(const char *pid_file)
{
	struct sp_bytes *cmdline;
	char *text = sp_fs_read_text(pid_file);
	int64_t pid;

	/*
	 * A recorded pid is the supervisor's only while it is alive and still
	 * runs the supervisor program; a pid reused by another program is not.
	 */

	if (!text || !sp_parse_int(sp_strip(text), &pid)) {
		if (sp_err() && !sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return NULL;
	}

	cmdline = sp_fs_read_bytes(sp_fmt("/proc/%lld/cmdline", (long long)pid));

	if (!cmdline) {
		if (sp_err_is(&OSError))
			sp_err_clear();

		return NULL;
	}

	for (size_t i = 0; i < cmdline->len; i++) {
		static const char name[] = "spear-supervisor";
		size_t n = sizeof(name) - 1;

		if (i + n <= cmdline->len && memcmp(cmdline->data + i, name, n) == 0)
			return pid > 0 ? spv_int(pid) : NULL;
	}

	return NULL;
}

/**
 * @brief Reads the persisted supervisor state, as ids, states and counts.
 *
 * @param state_dir  SPEAR's state directory.
 * @return A dict: controller, plan_fingerprint (16 characters), session,
 *         stop_reason, items (id, state, turn, expected_turn); NULL, with no
 *         error, when there is no readable state.
 */

sp_val *chatgpt_bridge_supervisor_state(const char *state_dir)
{
	char *text = sp_fs_read_text(sp_path_join(state_dir, "supervisor", "state.json", NULL));
	sp_val *record, *items = spv_list(), *item, *fingerprint;

	record = text ? sp_json_loads(text) : NULL;

	if (!record) {
		if (sp_err() && !sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return NULL;
	}

	if (!spv_is_dict(record))
		return NULL;

	SPV_LIST_FOREACH(spv_get(record, "items"), item) {
		if (spv_is_dict(item))
			spv_append(items, spv_dict_of("id", spv_get(item, "id"),
						      "state", spv_get(item, "state"),
						      "turn", spv_get(item, "turn"),
						      "expected_turn", spv_get(item, "expected_turn"),
						      NULL));
	}

	fingerprint = spv_get(record, "plan_fingerprint");

	return spv_dict_of("controller", spv_get(record, "controller"),
			   "plan_fingerprint",
			   spv_str(sp_cpslice(spv_truthy(fingerprint) ? text_of(fingerprint) : "",
					      0, 16)),
			   "session", spv_get(record, "session"),
			   "stop_reason", spv_get(record, "stop_reason"),
			   "items", items, NULL);
}

/**
 * @brief Gives the directory the launcher records its supervisor pid in.
 *
 * @param env  An environment, a dict of name to text; NULL for the process's.
 * @return SPEAR_SUPERVISOR_RUN, else /tmp/spear-supervisor.
 */

char *chatgpt_bridge_supervisor_run_dir(const sp_val *env)
{
	const char *dir;

	if (env)
		dir = spv_has(env, "SPEAR_SUPERVISOR_RUN") ?
			      text_of(spv_get(env, "SPEAR_SUPERVISOR_RUN")) : "/tmp/spear-supervisor";
	else
		dir = sp_env_get("SPEAR_SUPERVISOR_RUN", "/tmp/spear-supervisor");

	return sp_path_pure(dir);
}

/**
 * @brief Names the audit of one state directory.
 *
 * @param state_dir  SPEAR's state directory.
 * @return The reader.
 */

struct audit_reader *audit_reader_new(const char *state_dir)
{
	struct audit_reader *self = SP_NEW(struct audit_reader);

	self->state_dir = state_dir;
	self->sessions = sp_path_join(state_dir, "audit", "sessions", NULL);
	self->results = sp_path_join(state_dir, "audit", "tool-results", NULL);

	return self;
}

/**
 * @brief Finds the directory of a recorded session.
 *
 * @param self      The reader.
 * @param audit_id  The audit session id; NULL when not a string.
 * @return The directory; NULL with a pending ToolError.
 */

static char *session_dir(const struct audit_reader *self, const char *audit_id)
{
	char *path;

	if (!audit_id || !sp_re_fullmatch(id_pattern(), audit_id))
		return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "malformed audit session id"));

	path = sp_path_join(self->sessions, audit_id, NULL);

	if (!sp_fs_is_file(sp_path_join(path, "snapshot.json", NULL)))
		return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "no recorded SPEAR session %s", audit_id));

	return path;
}

/**
 * @brief A recorded session found by audit_reader_list().
 */

struct audit_entry {
	double written;
	const char *name;
};

/**
 * @brief Orders recorded sessions newest first, then by name, descending.
 *
 * @param a    First struct audit_entry.
 * @param b    Second one.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int newest_first(const void *a, const void *b, void *ctx)
{
	const struct audit_entry *left = static_cast<const struct audit_entry*>(a), *right = static_cast<const struct audit_entry*>(b);

	if (left->written != right->written)
		return left->written > right->written ? -1 : 1;

	return -strcmp(left->name, right->name);
}

/**
 * @brief Lists recorded sessions, most recently written first.
 *
 * @param self   The reader.
 * @param since  Epoch seconds: only sessions written from then on; NULL for
 *               all.
 * @param limit  Most sessions to list (20 for a tool call).
 * @return A list of {"audit_session", "written"} dicts.
 */

sp_val *audit_reader_list(const struct audit_reader *self, const sp_val *since, int64_t limit)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *names;
	sp_val *out = spv_list();

	if (!sp_fs_is_dir(self->sessions))
		return out;

	names = sp_fs_listdir(self->sessions);

	if (!names) {
		sp_err_clear();

		return out;
	}

	for (size_t i = 0; i < names->len; i++) {
		struct sp_stat info;
		struct audit_entry *entry;

		if (sp_fs_stat(sp_path_join(self->sessions, names->items[i], "snapshot.json", NULL),
			       &info) < 0) {
			sp_err_clear();
			continue;
		}

		if (since && info.mtime < spv_as_float(since, 0))
			continue;

		entry = SP_NEW(struct audit_entry);
		entry->written = info.mtime;
		entry->name = names->items[i];
		sp_vec_push(found, entry);
	}

	sp_vec_sort(found, newest_first, NULL);

	for (size_t i = 0; i < found->len && (int64_t)i < limit; i++) {
		const struct audit_entry *entry = static_cast<const struct audit_entry*>(found->items[i]);

		spv_append(out, spv_dict_of("audit_session", spv_str(entry->name),
					    "written",
					    spv_str(sp_time_strftime("%Y-%m-%dT%H:%M:%S",
								     entry->written, true)),
					    NULL));
	}

	return out;
}

/**
 * @brief Reads a recorded session's snapshot.
 *
 * @param self      The reader.
 * @param audit_id  The audit session id; NULL when the caller gave something
 *                  that is not a string.
 * @return The snapshot's JSON value; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when the id is malformed, names no
 *            recorded session, or its snapshot cannot be read.
 */

sp_val *audit_reader_snapshot(const struct audit_reader *self, const char *audit_id)
{
	char *dir = session_dir(self, audit_id), *text;
	sp_val *snapshot;

	if (!dir)
		return NULL;

	text = sp_fs_read_text(sp_path_join(dir, "snapshot.json", NULL));
	snapshot = text ? sp_json_loads(text) : NULL;

	if (!snapshot && sp_err()) {
		char *reason;

		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "unreadable snapshot of %s: %s", audit_id,
				reason));
	}

	return snapshot;
}

/**
 * @brief Reads the full text behind a result reference, checked against its
 *        hash.
 *
 * @param self       The reader.
 * @param reference  A result_<sha256> reference; NULL when the caller gave
 *                   something that is not a string.
 * @return The stored text; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when there is no store, no such
 *            result, or the store refuses the reference.
 */

char *audit_reader_result(const struct audit_reader *self, const char *reference)
{
	char *text;

	if (!sp_fs_is_dir(self->results))
		return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "no tool-result store"));

	if (!reference)
		return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "malformed result reference"));

	text = result_store_get_text(result_store_new(self->results), reference, NULL);

	if (!text) {
		char *reason;

		if (sp_err_is(&KeyError)) {
			sp_err_clear();

			return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "no stored result %s", reference));
		}

		if (!sp_err_is(&ResultStoreError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<char*>(sp_raise(&chatgpt_bridge_ToolError, "%s", reason));
	}

	return text;
}

/**
 * @brief Lists every tool call of a recorded session, its result in full.
 *
 * The trajectory keeps what the model was shown; a reference names the
 * output it was cut from, and that output is returned when the store has it.
 *
 * @param self      The reader.
 * @param audit_id  The audit session id.
 * @return A dict: audit_session, task_id, in_flight, calls; NULL with a
 *         pending error.
 * @exception chatgpt_bridge_ToolError as audit_reader_snapshot().
 */

sp_val *audit_reader_tool_results(const struct audit_reader *self, const char *audit_id)
{
	sp_val *snapshot = audit_reader_snapshot(self, audit_id), *calls = spv_list(), *step;
	int64_t index = -1;

	if (!snapshot)
		return NULL;

	SPV_LIST_FOREACH(spv_get(snapshot, "trajectory"), step) {
		sp_val *result, *reference;
		const char *source = "trajectory";

		index += 1;

		if (!spv_is_dict(step))
			continue;

		result = spv_get(step, "result");
		reference = spv_get(step, "result_reference");

		/*
		 * The trajectory keeps what the model was shown; a reference
		 * names the output it was cut from.
		 */

		if (spv_truthy(reference)) {
			char *full = audit_reader_result(self, spv_as_str(reference));

			if (full) {
				result = spv_str(full);
				source = "result_store";
			} else if (sp_err_is(&chatgpt_bridge_ToolError)) {
				source = sp_fmt("trajectory (%s)", sp_err_msg());
				sp_err_clear();
			} else {
				return NULL;
			}
		}

		spv_append(calls, spv_dict_of("index", spv_int(index), "tool", spv_get(step, "tool"),
					      "arguments", spv_get(step, "arguments"),
					      "status", spv_get(step, "status"),
					      "action_id", spv_get(step, "action_id"),
					      "result_reference", reference,
					      "result_source", spv_str(source), "result", result,
					      NULL));
	}

	return spv_dict_of("audit_session", spv_str(audit_id),
			   "task_id", spv_get(snapshot, "task_id"),
			   "in_flight", spv_get(snapshot, "in_flight"), "calls", calls, NULL);
}

/**
 * @brief Builds a property schema of one JSON type.
 *
 * @param type  "string" or "integer".
 * @return {"type": type}.
 */

static sp_val *typed(const char *type)
{
	return spv_dict_of("type", spv_str(type), NULL);
}

/**
 * @brief Builds the schema of a wait_seconds argument.
 *
 * @return An integer from 0 to CHATGPT_BRIDGE_MAX_WAIT.
 */

static sp_val *wait_schema(void)
{
	return spv_dict_of("type", spv_str("integer"), "minimum", spv_int(0),
			   "maximum", spv_int(CHATGPT_BRIDGE_MAX_WAIT), NULL);
}

/**
 * @brief Builds the schema of a max_chars argument.
 *
 * @return An integer from 1000 to CHATGPT_BRIDGE_MAX_CHARS.
 */

static sp_val *chars_schema(void)
{
	return spv_dict_of("type", spv_str("integer"), "minimum", spv_int(1000),
			   "maximum", spv_int(CHATGPT_BRIDGE_MAX_CHARS), NULL);
}

/**
 * @brief Builds an object schema.
 *
 * @param properties  The properties dict.
 * @param required    The required names; NULL for none.
 * @return The schema, with no additional property allowed.
 */

static sp_val *object_schema(sp_val *properties, sp_val *required)
{
	sp_val *schema = spv_dict_of("type", spv_str("object"), "properties", properties, NULL);

	if (required)
		spv_set(schema, "required", required);

	spv_set_bool(schema, "additionalProperties", false);

	return schema;
}

/**
 * @brief Builds one tool definition, before its title and hints.
 *
 * @param name         The tool's name.
 * @param description  What it does.
 * @param schema       Its input schema.
 * @return {name, description, inputSchema}.
 */

static sp_val *tool(const char *name, const char *description, sp_val *schema)
{
	return spv_dict_of("name", spv_str(name), "description", spv_str(description),
			   "inputSchema", schema, NULL);
}

/**
 * @brief Builds behaviour hints.
 *
 * @param read_only    readOnlyHint.
 * @param destructive  destructiveHint.
 * @param idempotent   idempotentHint.
 * @param open_world   openWorldHint.
 * @return The hints dict.
 */

static sp_val *hints(bool read_only, bool destructive, bool idempotent, bool open_world)
{
	return spv_dict_of("readOnlyHint", spv_bool(read_only),
			   "destructiveHint", spv_bool(destructive),
			   "idempotentHint", spv_bool(idempotent),
			   "openWorldHint", spv_bool(open_world), NULL);
}

/**
 * @brief Gives each tool's title and behaviour hints.
 *
 * What each tool does to the world, for a client deciding whether to ask
 * first.
 *
 * @return A dict of tool name to a [title, hints dict] list; shared, never
 *         modified.
 */

sp_val *chatgpt_bridge_annotations(void)
{
	static sp_val *annotations;
	sp_val *reader;

	if (annotations)
		return annotations;

	/*
	 * A turn started by send runs SPEAR's own tools: it can edit and
	 * delete files, run commands, and search and fetch from the public web;
	 * an answer sent mid-turn can be the approval that lets it. Every
	 * reader only reads what SPEAR recorded on this machine.
	 */

	reader = hints(true, false, true, false);
	annotations = spv_dict_of(
		"start_session", spv_list_of(2, spv_str("Start SPEAR session"),
					     hints(false, false, false, false)),
		"send", spv_list_of(2, spv_str("Send to SPEAR session"),
				    hints(false, true, false, true)),
		"wait", spv_list_of(2, spv_str("Wait for SPEAR turn"), reader),
		"read_output", spv_list_of(2, spv_str("Read SPEAR console"), reader),
		"interrupt", spv_list_of(2, spv_str("Interrupt SPEAR turn"),
					 hints(false, true, true, false)),
		"stop_session", spv_list_of(2, spv_str("Stop SPEAR session"),
					    hints(false, true, true, false)),
		"list_sessions", spv_list_of(2, spv_str("List SPEAR sessions"), reader),
		"tool_results", spv_list_of(2, spv_str("SPEAR tool results"), reader),
		"transcript", spv_list_of(2, spv_str("SPEAR transcript"), reader),
		"result", spv_list_of(2, spv_str("SPEAR stored result"), reader),
		"trace", spv_list_of(2, spv_str("SPEAR runtime trace"), reader),
		"model_turns", spv_list_of(2, spv_str("SPEAR model turns"), reader),
		"supervisor_status", spv_list_of(2, spv_str("Supervisor state"), reader),
		"supervisor_start", spv_list_of(2, spv_str("Start the local supervisor"),
						hints(false, false, false, false)),
		NULL);

	return annotations;
}

/**
 * @brief Builds the tool definitions, before their titles and hints.
 *
 * @return The list of {name, description, inputSchema}.
 */

static sp_val *bare_tools(void)
{
	sp_val *session_only = object_schema(spv_dict_of("session", typed("string"), NULL),
					     spv_list_of(1, spv_str("session")));

	return spv_list_of(
		14,
		tool("start_session",
		     "Start a SPEAR chat session (spear-chat, the real launcher, sandbox "
		     "included) in a working directory. Waits up to wait_seconds for its "
		     "first prompt and returns a session id and the console; while state "
		     "is 'running' it is still starting: poll wait.",
		     object_schema(spv_dict_of(
			     "cwd", spv_dict_of("type", spv_str("string"), "description",
						spv_str("Working directory; must be under a root "
							"the bridge serves. Default: the first "
							"root."),
						NULL),
			     "args", spv_dict_of("type", spv_str("array"), "items", typed("string"),
						 "description",
						 spv_str("Extra spear-chat flags the operator "
							 "allows."),
						 NULL),
			     "group", spv_dict_of("type", spv_str("string"), "description",
						  spv_str("A supervision group the operator "
							  "authorized: the end of each turn of the "
							  "session is then sent as a "
							  "spear.turn.finished event to the "
							  "subscribers of that group."),
						  NULL),
			     "wait_seconds", wait_schema(), NULL),
			     NULL)),
		tool("send",
		     "Send a message to a SPEAR session: a request, an answer to a question it "
		     "asked (an approval, a choice), or an operator command (/... or !...). "
		     "Waits up to wait_seconds for the turn to finish and returns the console "
		     "output it produced.",
		     object_schema(spv_dict_of("session", typed("string"), "message", typed("string"),
					       "wait_seconds", wait_schema(), NULL),
				   spv_list_of(2, spv_str("session"), spv_str("message")))),
		tool("wait", "Wait for a running turn to finish; returns the new console output.",
		     object_schema(spv_dict_of("session", typed("string"), "cursor", typed("integer"),
					       "wait_seconds", wait_schema(), NULL),
				   spv_list_of(1, spv_str("session")))),
		tool("read_output", "The session console from a cursor (0 = from the start), paged.",
		     object_schema(spv_dict_of("session", typed("string"), "cursor", typed("integer"),
					       "max_chars", chars_schema(), NULL),
				   spv_list_of(1, spv_str("session")))),
		tool("interrupt", "Interrupt the running turn, as Ctrl-C at the terminal.",
		     session_only),
		tool("stop_session", "End a SPEAR session.",
		     object_schema(spv_dict_of("session", typed("string"), NULL),
				   spv_list_of(1, spv_str("session")))),
		tool("list_sessions",
		     "The bridge's sessions, and SPEAR's recorded (audit) sessions, newest first.",
		     object_schema(spv_dict(), NULL)),
		tool("tool_results",
		     "Every tool call SPEAR made, with its arguments, status and COMPLETE result "
		     "(full output from the result store when the model was shown a cut). Name "
		     "a bridge session (its recorded sessions are used) or an audit_session. "
		     "Paged by characters.",
		     object_schema(spv_dict_of("session", typed("string"),
					       "audit_session", typed("string"),
					       "cursor", typed("integer"), "max_chars", chars_schema(),
					       NULL),
				   NULL)),
		tool("transcript",
		     "The conversation exactly as SPEAR's model had it: system-side and user "
		     "messages, the model's text and tool calls, and each tool result it was "
		     "shown. Paged by characters.",
		     object_schema(spv_dict_of("session", typed("string"),
					       "audit_session", typed("string"),
					       "cursor", typed("integer"), "max_chars", chars_schema(),
					       NULL),
				   NULL)),
		tool("result", "The stored bytes of one result reference (result_<sha256>), paged.",
		     object_schema(spv_dict_of("reference", typed("string"),
					       "cursor", typed("integer"), "max_chars", chars_schema(),
					       NULL),
				   spv_list_of(1, spv_str("reference")))),
		tool("trace",
		     "The runtime trace of a bridge session: model calls, tool calls, "
		     "verification, budgets, guards, as JSONL events. Paged.",
		     object_schema(spv_dict_of("session", typed("string"), "cursor", typed("integer"),
					       "max_chars", chars_schema(), NULL),
				   spv_list_of(1, spv_str("session")))),
		tool("model_turns",
		     "Every model response of a bridge session, in order: its text, the tool "
		     "calls it made, stop reason and usage (JSONL). The file is a SPEAR "
		     "--replay recording. Paged.",
		     object_schema(spv_dict_of("session", typed("string"), "cursor", typed("integer"),
					       "max_chars", chars_schema(), NULL),
				   spv_list_of(1, spv_str("session")))),
		tool("supervisor_status",
		     "The local supervisor's state: whether one runs, its pid, and the durable "
		     "state of its plan -- controller state, stop reason and each item's id, "
		     "state and turn. Ids, states and counts only; never the plan's text or any "
		     "console output. A tool call with no arguments.",
		     object_schema(spv_dict(), NULL)),
		tool("supervisor_start",
		     "Start the local supervisor over an explicit, finite, operator-authored "
		     "plan: the same launcher an operator's terminal uses (spear-supervisor "
		     "start). The plan names the worker session; it must exist on this machine "
		     "and pass the supervisor's own plan validation. The reviewer is an "
		     "explicit choice -- 'predicate' (the plan's own acceptance predicates), "
		     "'local' (the operator's loopback endpoint) or 'openai' (the separate API "
		     "provider) -- and is checked against this machine's configuration, never "
		     "defaulted. No credential may be given here: an 'openai' reviewer needs "
		     "the key in the bridge's own environment. Refused while another "
		     "supervisor runs. The answer carries the worker session, the plan's "
		     "fingerprint and the item count -- never the plan's text.",
		     object_schema(
			     spv_dict_of(
				     "plan_path",
				     spv_dict_of("type", spv_str("string"), "description",
						 spv_str("Absolute path to the operator's plan JSON "
							 "document."),
						 NULL),
				     "reviewer",
				     spv_dict_of("enum", spv_from_strv(chatgpt_bridge_reviewers()),
						 "description",
						 spv_str("Who judges a finished turn; explicit, "
							 "never defaulted."),
						 NULL),
				     "repair",
				     spv_dict_of("enum",
						 spv_list_of(2, spv_str("local"), spv_str("openai")),
						 "description",
						 spv_str("The bounded-recovery repair architect, a "
							 "separate explicit choice; absent means no "
							 "retry is ever requested."),
						 NULL),
				     "interval",
				     spv_dict_of("type", spv_str("integer"), "minimum", spv_int(1),
						 "maximum", spv_int(CHATGPT_BRIDGE_MAX_REVIEWER_WAIT),
						 "description",
						 spv_str("Seconds between the supervisor's polls "
							 "(default 5)."),
						 NULL),
				     NULL),
			     spv_list_of(2, spv_str("plan_path"), spv_str("reviewer")))));
}

/**
 * @brief Gives the tool definitions tools/list answers with.
 *
 * @return A list of dicts: name, description, inputSchema, title,
 *         annotations; shared, never modified.
 */

sp_val *chatgpt_bridge_tools(void)
{
	static sp_val *tools;
	sp_val *all, *item;

	if (tools)
		return tools;

	all = spv_list();

	SPV_LIST_FOREACH(bare_tools(), item) {
		sp_val *annotation = spv_get(chatgpt_bridge_annotations(), spv_get_str(item, "name"));

		spv_set(item, "title", spv_at(annotation, 0));
		spv_set(item, "annotations", spv_copy(spv_at(annotation, 1)));
		spv_append(all, item);
	}

	tools = all;

	return tools;
}

/**
 * @brief Gives the names of the tools.
 *
 * @return The names; shared, never modified.
 */

const struct sp_set *chatgpt_bridge_tool_names(void)
{
	static struct sp_set *names;

	if (!names) {
		struct sp_set *all = sp_set_new();
		sp_val *item;

		SPV_LIST_FOREACH(chatgpt_bridge_tools(), item)
			sp_set_add(all, spv_get_str(item, "name"));

		names = all;
	}

	return names;
}

/**
 * @brief Passes a turn's end to the sinks a bridge feeds.
 */

struct bridge_sinks {
	bridge_events_sink_fn sink;		/**< The one a test gives; NULL for none. */
	void *sink_ctx;
	struct event_service *service;		/**< NULL without events. */
};

/**
 * @brief Gives a turn's end to the test's sink, then to the event service.
 *
 * Both are called under the session's lock: neither blocks. A sink that
 * fails stops the fan-out there.
 *
 * @param ctx    The struct bridge_sinks.
 * @param event  The event dict.
 */

static void fan_sinks(void *ctx, sp_val *event)
{
	struct bridge_sinks *sinks = static_cast<struct bridge_sinks*>(ctx);

	if (sinks->sink) {
		sinks->sink(sinks->sink_ctx, event);

		if (sp_err())
			return;
	}

	if (sinks->service)
		event_service_publish(sinks->service, event);
}

/**
 * @brief The event service's way to learn a live session's group.
 *
 * @param ctx      The struct bridge.
 * @param session  A bridge session id.
 * @return The group; NULL for an unknown session.
 */

static const char *group_of_session(void *ctx, const char *session)
{
	return bridge_session_group(static_cast<struct bridge*>(ctx), session);
}

/**
 * @brief Creates a bridge, and attaches it to its event service.
 *
 * @param launcher   The program a session is started with.
 * @param roots      Directories sessions may run in; the first is the
 *                   default.
 * @param state_dir  SPEAR's state directory.
 * @param log_root   Directory each session gets its log directory under.
 * @param opts       The rest; NULL for the defaults.
 * @return The bridge, with no session.
 */

struct bridge *bridge_new(const char *launcher, const struct sp_strv *roots,
			  const char *state_dir, const char *log_root,
			  const struct bridge_opts *opts)
{
	struct bridge *self = SP_NEW(struct bridge);
	const struct sp_strv *allowed = opts && opts->allowed ? opts->allowed :
							       chatgpt_bridge_default_allowed();
	bridge_events_sink_fn sink = opts ? opts->event_sink : NULL;

	self->launcher = launcher;
	self->thinking = opts ? opts->thinking : NULL;
	self->roots = sp_strv_new();

	for (size_t i = 0; roots && i < roots->len; i++) {
		char *root = sp_path_resolve(roots->items[i], false);

		sp_strv_push(self->roots, root ? root : sp_path_abspath(roots->items[i]));
		sp_err_clear();
	}

	self->state_dir = state_dir;
	self->audit = audit_reader_new(state_dir);
	self->log_root = log_root;
	self->spear_args = opts && opts->spear_args ? sp_strv_copy(opts->spear_args) :
						       sp_strv_new();
	self->allowed = sp_set_from_strv(allowed);
	self->env = spv_copy(opts && opts->env ? opts->env : sp_environ());

	/*
	 * Each completion event goes to the MCP event service, which delivers
	 * it to the subscribers of the session's group, and to a sink a test
	 * may give.
	 */

	self->event_service = opts ? opts->event_service : NULL;
	self->groups = self->event_service ? sp_set_copy(self->event_service->groups) :
					     sp_set_new();

	if (sink && !self->event_service) {
		self->event_sink = sink;
		self->event_sink_ctx = opts->event_sink_ctx;
	} else if (sink || self->event_service) {
		struct bridge_sinks *sinks = SP_NEW(struct bridge_sinks);

		sinks->sink = sink;
		sinks->sink_ctx = opts->event_sink_ctx;
		sinks->service = self->event_service;
		self->event_sink = fan_sinks;
		self->event_sink_ctx = sinks;
	}

	self->sessions = sp_map_new();
	self->lock = sp_lock_new();

	/* The shared tables are built once here, before any request thread. */

	chatgpt_bridge_tool_names();
	chatgpt_bridge_takes_value();
	turn_recording_known_reasons();
	id_pattern();
	ansi();

	if (self->event_service)
		event_service_attach(self->event_service, group_of_session, self);

	return self;
}

/**
 * @brief Tells the supervision group of a live session of this bridge.
 *
 * @param self        The bridge.
 * @param session_id  A bridge session id.
 * @return The group; NULL for an unknown or exited session, or one in no
 *         group.
 */

const char *bridge_session_group(struct bridge *self, const char *session_id)
{
	struct spear_process *process;

	sp_lock_acquire(self->lock);
	process = static_cast<struct spear_process*>(sp_map_get(self->sessions, session_id));
	sp_lock_release(self->lock);

	return process && spear_process_alive(process) ? process->group : NULL;
}

/**
 * @brief Finds the session a tool call names.
 *
 * @param self       The bridge.
 * @param arguments  The tool's arguments; "session" names it.
 * @return The session; NULL with a pending ToolError.
 */

static struct spear_process *session_of(struct bridge *self, const sp_val *arguments)
{
	sp_val *name = spv_get(arguments, "session");
	struct spear_process *found = NULL;

	sp_lock_acquire(self->lock);

	if (spv_is_str(name))
		found = static_cast<struct spear_process*>(sp_map_get(self->sessions, spv_as_str(name)));

	sp_lock_release(self->lock);

	if (!found)
		return static_cast<struct spear_process*>(sp_raise(&chatgpt_bridge_ToolError, "no bridge session %s; see list_sessions",
				spv_repr(name)));

	return found;
}

/**
 * @brief Decides the working directory of a new session.
 *
 * @param self       The bridge.
 * @param requested  The cwd argument; NULL or empty for the first root.
 * @return The resolved directory; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when it is under no served root or is
 *            not a directory.
 * @exception TypeError when it is not text.
 */

static const char *cwd_of(struct bridge *self, const sp_val *requested)
{
	char *path;
	bool served = false;

	if (!spv_truthy(requested))
		return static_cast<const char*>(self->roots->len ? self->roots->items[0] :
					  sp_raise(&IndexError, "list index out of range"));

	if (!spv_is_str(requested))
		return static_cast<const char*>(sp_raise(&TypeError, "expected str, bytes or os.PathLike object, not %s",
				type_name(requested)));

	path = sp_path_resolve(sp_path_expanduser(spv_as_str(requested)), false);

	if (!path)
		return NULL;

	for (size_t i = 0; i < self->roots->len; i++) {
		if (sp_path_is_relative_to(path, self->roots->items[i]))
			served = true;
	}

	if (!served)
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError, "%s is under none of the served roots: %s",
				path, sp_join(", ", self->roots)));

	if (!sp_fs_is_dir(path))
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError, "%s is not a directory", path));

	return path;
}

/**
 * @brief Checks the spear-chat flags a client asks for.
 *
 * Each flag must be one the operator allows; a flag that takes a value must
 * be followed by one.
 *
 * @param self       The bridge.
 * @param requested  The args argument: a list, or what iterates like one.
 * @return The arguments as given; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for a flag not allowed or missing its
 *            value.
 * @exception TypeError when the argument cannot be iterated.
 */

static sp_val *args_of(struct bridge *self, const sp_val *requested)
{
	sp_val *args = spv_list();
	size_t index = 0;

	if (spv_is_list(requested)) {
		args = spv_copy(requested);
	} else if (spv_is_dict(requested)) {
		args = spv_from_strv(spv_keys(requested));
	} else if (spv_is_str(requested)) {
		const char *p = spv_as_str(requested);

		while (*p) {
			const char *start = p;

			sp_utf8_next(&p);
			spv_append(args, spv_str(sp_strndup(start, (size_t)(p - start))));
		}
	} else if (spv_truthy(requested)) {
		return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(requested)));
	}

	while (index < spv_len(args)) {
		sp_val *flag = spv_at(args, (int64_t)index);
		char *name = NULL;

		if (spv_is_str(flag))
			sp_partition(spv_as_str(flag), "=", &name, NULL);

		if (!name || !sp_set_has(self->allowed, name))
			return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
					"flag %s is not allowed by this bridge (allowed: %s)",
					spv_repr(flag), sp_join(", ", sp_set_sorted(self->allowed))));

		if (sp_set_has(chatgpt_bridge_takes_value(), spv_as_str(flag))) {
			index += 1;

			if (index >= spv_len(args))
				return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "%s needs a value",
						spv_as_str(flag)));
		}

		index += 1;
	}

	return args;
}

/**
 * @brief Names the recorded sessions a reading tool is about.
 *
 * The audit_session named, or every session recorded since the bridge
 * session started, oldest first.
 *
 * @param self       The bridge.
 * @param arguments  session or audit_session.
 * @return The audit ids, a list of values; NULL with a pending ToolError.
 */

static sp_val *audit_ids(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process;
	sp_val *found, *out = spv_list();

	if (spv_truthy(spv_get(arguments, "audit_session")))
		return spv_list_of(1, spv_get(arguments, "audit_session"));

	if (!spv_truthy(spv_get(arguments, "session")))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "name a session or an audit_session"));

	process = session_of(self, arguments);

	if (!process)
		return NULL;

	found = audit_reader_list(self->audit, spv_float(process->started - 1), 1000);

	for (int64_t i = (int64_t)spv_len(found) - 1; i >= 0; i--)
		spv_append(out, spv_get(spv_at(found, i), "audit_session"));

	return out;
}

/**
 * @brief Pages a session's console from a cursor.
 *
 * @param process    The session.
 * @param cursor     Where to start.
 * @param max_chars  Most characters.
 * @return {session, state, output, cursor, more}; NULL with a pending error.
 */

static sp_val *output_of(struct spear_process *process, const sp_val *cursor, int64_t max_chars)
{
	int64_t end;
	bool more;
	char *text = chatgpt_bridge_page(spear_process_text(process), cursor, max_chars, &end,
					 &more);

	if (!text)
		return NULL;

	return spv_dict_of("session", spv_str(process->session_id),
			   "state", spv_str(spear_process_state(process)), "output", spv_str(text),
			   "cursor", spv_int(end), "more", spv_bool(more), NULL);
}

/**
 * @brief Reads the cursor argument of a tool, 0 when absent.
 *
 * @param arguments  The tool's arguments.
 * @return The value given; an int 0 when absent.
 */

static const sp_val *cursor_arg(const sp_val *arguments)
{
	return spv_has(arguments, "cursor") ? spv_get(arguments, "cursor") : spv_int(0);
}

/**
 * @brief Reads the max_chars argument of a tool, bounded.
 *
 * @param arguments  The tool's arguments.
 * @param out        Set to the limit, from 1000 to CHATGPT_BRIDGE_MAX_CHARS.
 * @return 0; -1 with a pending error, as to_int().
 */

static int limit_of(const sp_val *arguments, int64_t *out)
{
	int64_t given;

	if (arg_int(arguments, "max_chars", CHATGPT_BRIDGE_DEFAULT_CHARS, &given) < 0)
		return -1;

	given = given < CHATGPT_BRIDGE_MAX_CHARS ? given : CHATGPT_BRIDGE_MAX_CHARS;
	*out = given > 1000 ? given : 1000;

	return 0;
}

/**
 * @brief Reads the wait_seconds argument of a tool, bounded above.
 *
 * @param arguments  The tool's arguments.
 * @param out        Set to the seconds, at most CHATGPT_BRIDGE_MAX_WAIT.
 * @return 0; -1 with a pending error, as to_int().
 */

static int wait_of(const sp_val *arguments, int64_t *out)
{
	int64_t given;

	if (arg_int(arguments, "wait_seconds", CHATGPT_BRIDGE_DEFAULT_WAIT, &given) < 0)
		return -1;

	*out = given < CHATGPT_BRIDGE_MAX_WAIT ? given : CHATGPT_BRIDGE_MAX_WAIT;

	return 0;
}

/**
 * @brief Pages a large record as its JSON text, so none is cut silently.
 *
 * @param value      The record.
 * @param arguments  cursor and max_chars.
 * @return {json, cursor, total_chars, more}; NULL with a pending error.
 */

static sp_val *paged_json(const sp_val *value, const sp_val *arguments)
{
	char *text = sp_json_dumps_ex(value, SP_JSON_UNICODE, 1), *body;
	int64_t limit, end;
	bool more;

	if (!text || limit_of(arguments, &limit) < 0)
		return NULL;

	body = chatgpt_bridge_page(text, cursor_arg(arguments), limit, &end, &more);

	if (!body)
		return NULL;

	return spv_dict_of("json", spv_str(body), "cursor", spv_int(end),
			   "total_chars", spv_int((int64_t)sp_cplen(text)), "more", spv_bool(more),
			   NULL);
}

/**
 * @brief States the operator's thinking profile in a session's environment.
 *
 * Any budget the environment carried is dropped first, so a session never
 * inherits one by accident.
 *
 * @param self  The bridge.
 * @param env   The session's environment, changed in place.
 */

static void thinking_env(struct bridge *self, sp_val *env)
{
	if (!self->thinking)
		return;

	spv_pop_key(env, "SPEAR_THINKING_BUDGET");
	spv_set_str(env, "SPEAR_THINKING", self->thinking->profile);

	if (self->thinking->budget)
		spv_set_str(env, "SPEAR_THINKING_BUDGET", spv_to_str(self->thinking->budget));
}

/**
 * @brief Tool start_session: starts a session and waits for its first prompt.
 *
 * @param self       The bridge.
 * @param arguments  cwd, args, group, wait_seconds.
 * @return The session's description, the thinking profile when one is
 *         stated, and the console from its start; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for a group, a directory or a flag
 *            the operator does not allow.
 * @exception OSError when the session cannot be started.
 */

sp_val *bridge_start_session(struct bridge *self, const sp_val *arguments)
{
	sp_val *group = spv_get(arguments, "group"), *args, *env, *out, *output;
	struct sp_strv *command;
	struct spear_process *process;
	const char *cwd;
	char *session_id, *log_dir;
	int64_t wait;

	if (group && (!spv_is_str(group) || !sp_set_has(self->groups, spv_as_str(group))))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
				"group %s is not a supervision group the operator authorized%s",
				sp_repr(sp_cpslice(text_of(group), 0, 64)),
				sp_set_len(self->groups) ?
					sp_fmt(" (authorized: %s)",
					       sp_join(", ", sp_set_sorted(self->groups))) :
					" (none is: events are off)"));

	cwd = cwd_of(self, spv_get(arguments, "cwd"));

	if (!cwd)
		return NULL;

	args = args_of(self, spv_get(arguments, "args"));

	if (!args)
		return NULL;

	command = sp_strv_of(self->launcher, NULL);
	sp_strv_extend(command, self->spear_args);
	session_id = sp_slice(sp_uuid4_hex(), 0, 12);
	log_dir = sp_path_join(self->log_root, session_id, NULL);

	if (sp_fs_mkdir(log_dir, 0700, true, false) < 0)
		return NULL;

	for (size_t i = 0; i < spv_len(args); i++) {
		sp_val *arg = spv_at(args, (int64_t)i);

		if (!spv_is_str(arg))
			return static_cast<sp_val*>(sp_raise(&TypeError, "expected str, bytes or os.PathLike object, not %s",
					type_name(arg)));

		sp_strv_push(command, spv_as_str(arg));
	}

	/*
	 * The trace and the turn recording only observe: the trace is
	 * metadata, the recording is every model turn, which the snapshot does
	 * not keep, and is what --replay later runs the harness against
	 * without the model.
	 */

	env = spv_copy(self->env);
	spv_set_str(env, "SPEAR_TRACE", "1");
	spv_set_str(env, "SPEAR_TRACE_FILE", sp_path_join(log_dir, "trace.jsonl", NULL));
	spv_set_str(env, "SPEAR_RECORD_TURNS", sp_path_join(log_dir, "turns.jsonl", NULL));
	spv_set_str(env, "SPEAR_BRIDGE_SESSION", session_id);

	if (spv_truthy(group))
		spv_set(env, "SPEAR_BRIDGE_GROUP", group);

	thinking_env(self, env);
	process = spear_process_new(session_id, command, cwd, env, log_dir, self->event_sink,
				    self->event_sink_ctx, spv_as_str(group));

	if (!process)
		return NULL;

	sp_lock_acquire(self->lock);
	sp_map_set(self->sessions, session_id, process);
	sp_lock_release(self->lock);

	if (wait_of(arguments, &wait) < 0)
		return NULL;

	spear_process_wait(process, (double)wait);
	out = spear_process_describe(process);

	if (self->thinking)
		spv_set_str(out, "thinking", thinking_policy_describe(self->thinking));

	output = output_of(process, spv_int(0), CHATGPT_BRIDGE_DEFAULT_CHARS);

	if (!output)
		return NULL;

	spv_update(out, output);

	return out;
}

/**
 * @brief Tool send: sends a message and waits for the turn to finish.
 *
 * @param self       The bridge.
 * @param arguments  session, message, wait_seconds.
 * @return The console the message produced, with a note when it was sent
 *         mid-turn; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown or exited session, or
 *            an empty message.
 */

sp_val *bridge_send(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process = session_of(self, arguments);
	sp_val *message, *result;
	int64_t cursor, wait;
	bool was_busy;

	if (!process)
		return NULL;

	message = spv_get(arguments, "message");

	if (!spv_is_str(message) || sp_empty(sp_strip(spv_as_str(message))))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "message must be non-empty text"));

	cursor = (int64_t)sp_cplen(spear_process_text(process));
	was_busy = spear_process_send(process, spv_as_str(message));

	if (sp_err())
		return NULL;

	sp_time_sleep(0.2);
	sp_err_clear();

	if (wait_of(arguments, &wait) < 0)
		return NULL;

	spear_process_wait(process, (double)wait);
	result = output_of(process, spv_int(cursor), CHATGPT_BRIDGE_DEFAULT_CHARS);

	if (result && was_busy)
		spv_set_str(result, "note", "sent while a turn was running: read as the answer to "
					    "the question it is asking");

	return result;
}

/**
 * @brief Tool wait: waits for a running turn to finish.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, wait_seconds.
 * @return The console from the cursor; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_wait(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process = session_of(self, arguments);
	int64_t wait;

	if (!process || wait_of(arguments, &wait) < 0)
		return NULL;

	spear_process_wait(process, (double)wait);

	return output_of(process, cursor_arg(arguments), CHATGPT_BRIDGE_DEFAULT_CHARS);
}

/**
 * @brief Tool read_output: the session console from a cursor, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {session, state, output, cursor, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_read_output(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process = session_of(self, arguments);
	int64_t limit;

	if (!process || limit_of(arguments, &limit) < 0)
		return NULL;

	return output_of(process, cursor_arg(arguments), limit);
}

/**
 * @brief Tool interrupt: interrupts the running turn.
 *
 * @param self       The bridge.
 * @param arguments  session.
 * @return {session, state}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_interrupt(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process = session_of(self, arguments);

	if (!process)
		return NULL;

	spear_process_interrupt(process);

	if (sp_err())
		return NULL;

	spear_process_wait(process, 10);

	return spv_dict_of("session", spv_str(process->session_id),
			   "state", spv_str(spear_process_state(process)), NULL);
}

/**
 * @brief Tool stop_session: ends a session.
 *
 * @param self       The bridge.
 * @param arguments  session.
 * @return {session, state}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_stop_session(struct bridge *self, const sp_val *arguments)
{
	struct spear_process *process = session_of(self, arguments);

	if (!process)
		return NULL;

	spear_process_stop(process, 10);

	if (sp_err())
		return NULL;

	return spv_dict_of("session", spv_str(process->session_id),
			   "state", spv_str(spear_process_state(process)), NULL);
}

/**
 * @brief Tool list_sessions: the bridge's sessions and the recorded ones.
 *
 * @param self       The bridge.
 * @param arguments  None is read.
 * @return {bridge_sessions, audit_sessions}.
 */

sp_val *bridge_list_sessions(struct bridge *self, const sp_val *arguments)
{
	sp_val *mine = spv_list();
	struct sp_vec *processes;

	sp_lock_acquire(self->lock);
	processes = sp_map_values(self->sessions);

	for (size_t i = 0; i < processes->len; i++)
		spv_append(mine, spear_process_describe(static_cast<struct spear_process*>(processes->items[i])));

	sp_lock_release(self->lock);

	return spv_dict_of("bridge_sessions", mine,
			   "audit_sessions", audit_reader_list(self->audit, NULL, 20), NULL);
}

/**
 * @brief Gathers the completion events of the bridge's sessions.
 *
 * A recent window, per session, as the trackers keep them.
 *
 * @param self  The bridge.
 * @return A list of event dicts, session by session.
 */

sp_val *bridge_events(struct bridge *self)
{
	struct sp_vec *processes;
	sp_val *out = spv_list();

	sp_lock_acquire(self->lock);
	processes = sp_map_values(self->sessions);
	sp_lock_release(self->lock);

	for (size_t i = 0; i < processes->len; i++) {
		struct spear_process *process = static_cast<struct spear_process*>(processes->items[i]);

		spv_extend(out, turn_tracker_events(process->tracker));
	}

	return out;
}

/**
 * @brief Tool tool_results: every tool call made, with its complete result.
 *
 * @param self       The bridge.
 * @param arguments  session or audit_session, cursor, max_chars.
 * @return {json, cursor, total_chars, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when neither is named, or the audit
 *            cannot be read.
 */

sp_val *bridge_tool_results(struct bridge *self, const sp_val *arguments)
{
	sp_val *ids = audit_ids(self, arguments), *recorded = spv_list(), *id;

	if (!ids)
		return NULL;

	SPV_LIST_FOREACH(ids, id) {
		sp_val *calls = audit_reader_tool_results(self->audit, spv_as_str(id));

		if (!calls)
			return NULL;

		spv_append(recorded, calls);
	}

	return paged_json(recorded, arguments);
}

/**
 * @brief Finds the request as first submitted, from the task's start event.
 *
 * The model's conversation may append tool output to the user message; the
 * immutable task_started event records the actual request before any such
 * augmentation. Only exactly one such event, of the snapshot's own task and
 * session, from the user, with a non-blank objective, says so.
 *
 * @param snapshot  The recorded session's snapshot.
 * @param audit_id  Its audit session id.
 * @return The request; NULL when none can be stated.
 */

static sp_val *original_request(const sp_val *snapshot, const sp_val *audit_id)
{
	sp_val *task_id = spv_get(snapshot, "task_id");
	sp_val *state = spv_get(snapshot, "working_state"), *event, *found = NULL, *data;
	sp_val *objective;
	size_t count = 0;

	if (!spv_truthy(state))
		state = spv_dict();

	SPV_LIST_FOREACH(spv_get(state, "events"), event) {
		if (spv_is_dict(event) &&
		    sp_streq(spv_get_str(event, "event_type"), "task_started")) {
			found = event;
			count += 1;
		}
	}

	if (!spv_eq(spv_get(snapshot, "session_id"), audit_id) || !spv_is_str(task_id) ||
	    sp_empty(spv_as_str(task_id)) || !spv_eq(spv_get(state, "task_id"), task_id) ||
	    count != 1)
		return NULL;

	data = spv_get(found, "data");
	objective = spv_is_dict(data) ? spv_get(data, "objective") : NULL;

	if (sp_streq(spv_get_str(found, "source"), "user") &&
	    spv_eq(spv_get(found, "task_id"), task_id) && spv_is_str(objective) &&
	    !sp_empty(sp_strip(spv_as_str(objective))))
		return objective;

	return NULL;
}

/**
 * @brief Tool transcript: the conversation exactly as the model had it.
 *
 * Each recorded session also carries the request as first submitted, when
 * the audit holds exactly one start event that says so.
 *
 * @param self       The bridge.
 * @param arguments  session or audit_session, cursor, max_chars.
 * @return {json, cursor, total_chars, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when neither is named, or the audit
 *            cannot be read.
 */

sp_val *bridge_transcript(struct bridge *self, const sp_val *arguments)
{
	sp_val *ids = audit_ids(self, arguments), *out = spv_list(), *id;

	if (!ids)
		return NULL;

	SPV_LIST_FOREACH(ids, id) {
		sp_val *snapshot = audit_reader_snapshot(self->audit, spv_as_str(id));
		sp_val *conversation;

		if (!snapshot)
			return NULL;

		conversation = spv_get(snapshot, "conversation");
		spv_append(out, spv_dict_of("audit_session", id,
					    "task_id", spv_get(snapshot, "task_id"),
					    "original_request", original_request(snapshot, id),
					    "conversation",
					    spv_truthy(conversation) ? conversation : spv_list(),
					    NULL));
	}

	return paged_json(out, arguments);
}

/**
 * @brief Tool result: the stored text of one result reference, paged.
 *
 * @param self       The bridge.
 * @param arguments  reference, cursor, max_chars.
 * @return {result, cursor, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError as audit_reader_result().
 */

sp_val *bridge_result(struct bridge *self, const sp_val *arguments)
{
	char *text = audit_reader_result(self->audit, spv_get_str(arguments, "reference"));
	int64_t limit, end;
	bool more;
	char *body;

	if (!text || limit_of(arguments, &limit) < 0)
		return NULL;

	body = chatgpt_bridge_page(text, cursor_arg(arguments), limit, &end, &more);

	if (!body)
		return NULL;

	return spv_dict_of("result", spv_str(body), "cursor", spv_int(end), "more", spv_bool(more),
			   NULL);
}

/**
 * @brief Reads and validates the operator's plan document.
 *
 * Only the launcher is asked to run it; what the bridge needs for its checks
 * is the plan's session and shape, which the supervisor's own validation
 * states. The plan's text never appears in the answer.
 *
 * @param arguments  plan_path.
 * @param path       Set to the resolved path of the plan.
 * @return The validated plan; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when the path is missing, names no
 *            file, or the document is not a runnable plan.
 */

static sp_val *plan_of(const sp_val *arguments, char **path)
{
	sp_val *requested = spv_get(arguments, "plan_path"), *plan;
	char *text;

	if (!spv_is_str(requested) || sp_empty(sp_strip(spv_as_str(requested))))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
				"supervisor_start needs plan_path: the explicit, finite, "
				"operator-authored plan JSON document"));

	*path = sp_path_resolve(sp_path_expanduser(spv_as_str(requested)), false);

	if (!*path)
		return NULL;

	if (!sp_fs_is_file(*path))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "the plan %s does not exist", *path));

	text = sp_fs_read_text(*path);

	if (!text && !sp_err_is(&ValueError))
		return NULL;

	plan = text ? sp_json_loads(text) : NULL;

	if (plan)
		plan = local_supervisor_validate_plan(plan);

	if (!plan) {
		char *reason;

		if (!sp_err_is(&ValueError) && !sp_err_is(&PlanError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "the plan %s is not a runnable plan: %s",
				*path, reason));
	}

	return plan;
}

/**
 * @brief Reads a setting of the bridge's environment, stripped.
 *
 * @param env    The bridge's environment.
 * @param first  The variable read first.
 * @param other  The one read when the first is empty; NULL for none.
 * @return The value; "" when neither holds one.
 */

static char *setting(const sp_val *env, const char *first, const char *other)
{
	const sp_val *value = spv_get(env, first);

	if (!spv_truthy(value) && other)
		value = spv_get(env, other);

	return sp_strip(spv_truthy(value) ? text_of(value) : "");
}

/**
 * @brief Checks the explicit reviewer choice against the bridge's own
 *        configuration.
 *
 * The caller may only select: a configuration the environment does not hold
 * is refused here, never filled in, never silently switched. The OpenAI key
 * is read from the bridge's environment when the choice names it, and
 * reaches the supervisor only through the launcher's environment.
 *
 * @param self       The bridge.
 * @param arguments  reviewer.
 * @param env        Set to the variables the launcher is given for it.
 * @return The reviewer; NULL with a pending ToolError.
 */

static const char *reviewer_of(struct bridge *self, const sp_val *arguments, sp_val **env)
{
	sp_val *given = spv_get(arguments, "reviewer");
	const char *reviewer = spv_as_str(given);
	char *api_base = setting(self->env, "SPEAR_API_BASE", NULL);
	char *model = setting(self->env, "SPEAR_MODEL_NAME", "SPEAR_SUPERVISOR_OPENAI_MODEL");
	char *key = setting(self->env, "SPEAR_SUPERVISOR_OPENAI_API_KEY", NULL);

	if (!reviewer || !sp_strv_contains(chatgpt_bridge_reviewers(), reviewer))
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
				"reviewer must be one of ('predicate', 'local', 'openai'), "
				"explicitly named; there is no default"));

	*env = spv_dict();

	if (sp_streq(reviewer, "local")) {
		/*
		 * The operator's own loopback endpoint: never a default, never a
		 * remote host, checked before anything launches.
		 */

		if (sp_empty(api_base) || sp_empty(model))
			return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
					"the reviewer 'local' needs the bridge's own configuration: "
					"SPEAR_API_BASE and SPEAR_MODEL_NAME are not both set"));

		if (!local_supervisor_review_validate_endpoint(api_base, model)) {
			char *reason;

			if (!sp_err_is(&ReviewConfigError))
				return NULL;

			reason = sp_strdup(sp_err_msg());
			sp_err_clear();

			return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
					"the reviewer 'local' is not configurable: %s", reason));
		}

		*env = spv_dict_of("SPEAR_API_BASE", spv_str(api_base),
				   "SPEAR_MODEL_NAME", spv_str(model), NULL);

		return reviewer;
	}

	if (sp_streq(reviewer, "openai")) {
		/*
		 * A separate, explicitly selected provider: the model must be
		 * named and the key in the bridge's environment, never a tool
		 * argument, never echoed.
		 */

		if (sp_empty(model))
			return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
					"the reviewer 'openai' needs SPEAR_SUPERVISOR_OPENAI_MODEL in "
					"the bridge's environment: there is no default model"));

		if (sp_empty(key))
			return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
					"the reviewer 'openai' needs SPEAR_SUPERVISOR_OPENAI_API_KEY "
					"in the bridge's environment: the key is the operator's, set "
					"where the bridge runs; it is never accepted in a tool "
					"argument"));

		*env = spv_dict_of("SPEAR_SUPERVISOR_OPENAI_MODEL", spv_str(model), NULL);
	}

	return reviewer;
}

/**
 * @brief Checks the bounded-recovery repair architect, a separate explicit
 *        choice never implied by the reviewer's, by the same rules.
 *
 * @param self       The bridge.
 * @param arguments  repair.
 * @param env        Set to the variables the launcher is given for it.
 * @return The repair architect, "" for none; NULL with a pending ToolError.
 */

static const char *repair_of(struct bridge *self, const sp_val *arguments, sp_val **env)
{
	sp_val *given = spv_get(arguments, "repair");
	const char *repair = spv_truthy(given) ? spv_as_str(given) : "";
	char *api_base = setting(self->env, "SPEAR_API_BASE", NULL);
	char *model = setting(self->env, "SPEAR_MODEL_NAME", "SPEAR_SUPERVISOR_OPENAI_MODEL");
	char *key = setting(self->env, "SPEAR_SUPERVISOR_OPENAI_API_KEY", NULL);

	if (!repair || !sp_strv_contains(chatgpt_bridge_repairs(), repair))
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
				"repair must be one of ('', 'local', 'openai') (absent or 'local' "
				"or 'openai'); there is no default"));

	*env = spv_dict();

	if (!*repair)
		return repair;

	if (sp_streq(repair, "local")) {
		if (sp_empty(api_base) || sp_empty(model))
			return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
					"the repair architect 'local' needs the bridge's own "
					"configuration: SPEAR_API_BASE and SPEAR_MODEL_NAME are not "
					"both set"));

		*env = spv_dict_of("SPEAR_API_BASE", spv_str(api_base),
				   "SPEAR_MODEL_NAME", spv_str(model), NULL);

		return repair;
	}

	if (sp_empty(model))
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
				"the repair architect 'openai' needs SPEAR_SUPERVISOR_OPENAI_MODEL "
				"in the bridge's environment: there is no default model"));

	if (sp_empty(key))
		return static_cast<const char*>(sp_raise(&chatgpt_bridge_ToolError,
				"the repair architect 'openai' needs "
				"SPEAR_SUPERVISOR_OPENAI_API_KEY in the bridge's environment: it is "
				"never accepted in a tool argument"));

	*env = spv_dict_of("SPEAR_SUPERVISOR_OPENAI_MODEL", spv_str(model), NULL);

	return repair;
}

/**
 * @brief Builds the launcher's environment: the bridge's plus the caller's.
 *
 * A launch from the bridge must not carry the bridge's own secret into the
 * supervisor: it reads the token from the state file, as the operator's
 * terminal launch does. The state directory and the runtime directory
 * default to this bridge's.
 *
 * @param self  The bridge.
 * @param env   The reviewer's and the repair architect's variables.
 * @return The environment dict.
 */

static sp_val *launcher_env(struct bridge *self, const sp_val *env)
{
	sp_val *launch_env = spv_copy(self->env);

	spv_pop_key(launch_env, "SPEAR_BRIDGE_TOKEN");
	spv_update(launch_env, env);
	spv_setdefault(launch_env, "SPEAR_STATE_DIR", spv_str(self->state_dir));
	spv_setdefault(launch_env, "SPEAR_SUPERVISOR_RUN",
		       spv_str(chatgpt_bridge_supervisor_run_dir(self->env)));

	return launch_env;
}

/**
 * @brief Starts the local supervisor through a given launcher.
 *
 * @param self       The bridge.
 * @param arguments  plan_path, reviewer, repair, interval.
 * @param launcher   The launcher; NULL for chatgpt_bridge_supervisor_launcher().
 * @return As bridge_supervisor_start().
 */

static sp_val *supervisor_start_with(struct bridge *self, const sp_val *arguments,
				     const char *launcher)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	struct sp_strv *command;
	sp_val *plan, *reviewer_env = NULL, *repair_env = NULL, *env, *started;
	const char *reviewer, *repair;
	char *plan_path = NULL, *pid_file, *out, *err;
	int64_t interval;

	plan = plan_of(arguments, &plan_path);

	if (!plan)
		return NULL;

	reviewer = reviewer_of(self, arguments, &reviewer_env);

	if (!reviewer)
		return NULL;

	repair = repair_of(self, arguments, &repair_env);

	if (!repair)
		return NULL;

	launcher = launcher ? launcher : chatgpt_bridge_supervisor_launcher();

	if (!sp_fs_is_file(launcher))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
				"the supervisor launcher %s is not in this image", launcher));

	/*
	 * One supervisor at a time: the recorded pid, while it still runs the
	 * supervisor, is a running one. The launcher's own check and the
	 * supervisor's locks are the enforcement; this is the same refusal at
	 * the tool's own door.
	 */

	pid_file = sp_path_join(chatgpt_bridge_supervisor_run_dir(self->env), "supervisor.pid",
				NULL);

	if (chatgpt_bridge_supervisor_alive(pid_file))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
				"a supervisor already runs: stop it first (spear-supervisor stop), "
				"or read supervisor_status"));

	if (arg_int(arguments, "interval", 5, &interval) < 0)
		return NULL;

	command = sp_strv_of(launcher, "start", "--plan", plan_path, "--worker",
			     spv_get_str(plan, "session"), "--reviewer", reviewer, "--interval",
			     sp_int_str(interval < CHATGPT_BRIDGE_MAX_REVIEWER_WAIT ?
						interval : CHATGPT_BRIDGE_MAX_REVIEWER_WAIT),
			     NULL);

	if (*repair) {
		sp_strv_push(command, "--repair");
		sp_strv_push(command, repair);
	}

	/*
	 * The launcher's stdout is what it says and its stderr what it warns:
	 * bounded, and what the operator's terminal sees. The answer carries
	 * neither the plan's text nor any environment.
	 */

	env = spv_copy(reviewer_env);
	spv_update(env, repair_env);
	opts.cwd = self->roots->len ? self->roots->items[0] : NULL;
	opts.env = sp_env_to_envp(launcher_env(self, env));
	opts.capture_output = true;
	opts.text = true;
	opts.stdin_mode = SP_PROC_DEVNULL;
	opts.timeout = 60;
	opts.raise_timeout = true;
	done = sp_proc_run(command, &opts);

	if (!done)
		return NULL;

	out = sp_cpslice(sp_strip(done->out ? done->out : ""), -2000, SP_END);
	err = sp_cpslice(sp_strip(done->err ? done->err : ""), -2000, SP_END);

	if (done->returncode != 0)
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError,
				"the supervisor refused to start (exit %d): %s", done->returncode,
				*err ? err : out));

	started = chatgpt_bridge_supervisor_alive(pid_file);

	return spv_dict_of("state", spv_str(started ? "started" : "unknown"), "pid", started,
			   "session", spv_get(plan, "session"),
			   "plan_fingerprint",
			   spv_str(sp_slice(local_supervisor_plan_fingerprint(plan), 0, 16)),
			   "reviewer", spv_str(reviewer), "repair", *repair ? spv_str(repair) : NULL,
			   "items", spv_int((int64_t)spv_len(spv_get(plan, "items"))),
			   "output", spv_str(out), NULL);
}

/**
 * @brief Tool supervisor_start: starts the local supervisor over a plan.
 *
 * The plan is the operator's, read and validated; the reviewer and the
 * repair architect are explicit choices checked against the bridge's own
 * environment. A key, when a configuration names one, reaches the
 * supervisor only through the launcher's environment. Refused while another
 * supervisor runs.
 *
 * @param self       The bridge.
 * @param arguments  plan_path, reviewer, repair, interval.
 * @return {state, pid, session, plan_fingerprint, reviewer, repair, items,
 *         output}, never the plan's text; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError naming what is missing or refused.
 */

sp_val *bridge_supervisor_start(struct bridge *self, const sp_val *arguments)
{
	return supervisor_start_with(self, arguments, NULL);
}

/**
 * @brief Tool supervisor_status: whether a supervisor runs, and its state.
 *
 * @param self       The bridge.
 * @param arguments  None is read.
 * @return {running, pid, state}.
 */

sp_val *bridge_supervisor_status(struct bridge *self, const sp_val *arguments)
{
	char *pid_file = sp_path_join(chatgpt_bridge_supervisor_run_dir(self->env),
				      "supervisor.pid", NULL);
	sp_val *pid = chatgpt_bridge_supervisor_alive(pid_file);

	return spv_dict_of("running", spv_bool(pid != NULL), "pid", pid,
			   "state", chatgpt_bridge_supervisor_state(self->state_dir), NULL);
}

/**
 * @brief Pages one of a session's own files.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @param turns      The turn recording; false for the trace.
 * @return {jsonl, cursor, more, file}; NULL with a pending error.
 */

static sp_val *session_file(struct bridge *self, const sp_val *arguments, bool turns)
{
	struct spear_process *process = session_of(self, arguments);
	const char *path;
	char *text, *body;
	int64_t limit, end;
	bool more;

	if (!process)
		return NULL;

	path = turns ? process->turns_file : process->trace_file;
	text = sp_fs_read_text(path);

	if (!text) {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();
		text = (char*)"";
	}

	if (limit_of(arguments, &limit) < 0)
		return NULL;

	body = chatgpt_bridge_page(text, cursor_arg(arguments), limit, &end, &more);

	if (!body)
		return NULL;

	return spv_dict_of("jsonl", spv_str(body), "cursor", spv_int(end), "more", spv_bool(more),
			   "file", spv_str(path), NULL);
}

/**
 * @brief Tool trace: the runtime trace of a session, as JSONL, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {jsonl, cursor, more, file}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_trace(struct bridge *self, const sp_val *arguments)
{
	return session_file(self, arguments, false);
}

/**
 * @brief Tool model_turns: every model response of a session, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {jsonl, cursor, more, file}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_model_turns(struct bridge *self, const sp_val *arguments)
{
	return session_file(self, arguments, true);
}

/**
 * @brief A tool of the bridge.
 */

typedef sp_val *(*bridge_tool_fn)(struct bridge *self, const sp_val *arguments);

/**
 * @brief Runs one tool by name.
 *
 * @param self       The bridge.
 * @param name       One of chatgpt_bridge_tool_names().
 * @param arguments  The tool's arguments; must be a dict.
 * @return What the tool answers; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown tool, arguments that
 *            are not an object, and whatever the tool refuses with.
 */

sp_val *bridge_call(struct bridge *self, const char *name, const sp_val *arguments)
{
	static const struct {
		const char *name;
		bridge_tool_fn run;
	} table[] = {
		{ "start_session", bridge_start_session },
		{ "send", bridge_send },
		{ "wait", bridge_wait },
		{ "read_output", bridge_read_output },
		{ "interrupt", bridge_interrupt },
		{ "stop_session", bridge_stop_session },
		{ "list_sessions", bridge_list_sessions },
		{ "tool_results", bridge_tool_results },
		{ "transcript", bridge_transcript },
		{ "result", bridge_result },
		{ "trace", bridge_trace },
		{ "model_turns", bridge_model_turns },
		{ "supervisor_status", bridge_supervisor_status },
		{ "supervisor_start", bridge_supervisor_start },
	};

	if (!name || !sp_set_has(chatgpt_bridge_tool_names(), name))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "unknown tool: %s", name ? name : "None"));

	if (!spv_is_dict(arguments))
		return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "arguments must be an object"));

	for (size_t i = 0; i < SP_ARRAY_LEN(table); i++) {
		if (sp_streq(table[i].name, name))
			return table[i].run(self, arguments);
	}

	return static_cast<sp_val*>(sp_raise(&chatgpt_bridge_ToolError, "unknown tool: %s", name));
}

/**
 * @brief Stops every session, then the event service.
 *
 * The sessions run in process groups of their own, so a signal to the
 * bridge does not reach them: the bridge ends them rather than orphan them.
 *
 * @param self  The bridge.
 */

void bridge_close(struct bridge *self)
{
	struct sp_vec *running;

	sp_lock_acquire(self->lock);
	running = sp_map_values(self->sessions);
	sp_lock_release(self->lock);

	for (size_t i = 0; i < running->len; i++) {
		spear_process_stop(static_cast<struct spear_process*>(running->items[i]), 5);
		sp_err_clear();
	}

	if (self->event_service)
		event_service_close(self->event_service, 3.0);
}

/**
 * @brief Gives the instructions a client is told, events included when on.
 *
 * @param bridge  The bridge.
 * @return The text.
 */

char *chatgpt_bridge_instructions(const struct bridge *bridge)
{
	return sp_cat(CHATGPT_BRIDGE_INSTRUCTIONS,
		      bridge && bridge->event_service ? CHATGPT_BRIDGE_EVENTS_INSTRUCTIONS : "",
		      NULL);
}

/**
 * @brief Gives the capabilities the server announces.
 *
 * @param bridge  The bridge.
 * @return {"tools": {}}, and the event service's own when there is one.
 */

sp_val *chatgpt_bridge_capabilities(const struct bridge *bridge)
{
	sp_val *out = spv_dict_of("tools", spv_dict(), NULL);

	if (bridge && bridge->event_service)
		spv_update(out, event_service_capabilities(bridge->event_service));

	return out;
}

/**
 * @brief Creates a reply.
 *
 * @param status  HTTP status.
 * @param body    JSON body; NULL for none.
 * @param log     Dict of log fields; NULL for none.
 * @return The reply.
 */

struct reply *reply_new(int64_t status, sp_val *body, sp_val *log)
{
	struct reply *self = SP_NEW(struct reply);

	self->status = status;
	self->body = body;
	self->log = log ? log : spv_dict();

	return self;
}

/**
 * @brief Tells whether a character shows as itself when written.
 *
 * A character is printable when a quoted literal of it needs no escape; the
 * quote and the backslash are escaped although they are printable.
 *
 * @param cp  The code point.
 * @return True when printable.
 */

static bool printable_cp(uint32_t cp)
{
	char encoded[5] = { 0 };

	if (cp == '\'' || cp == '\\')
		return true;

	sp_utf8_encode(cp, encoded);

	return sp_cplen(sp_repr(encoded)) == 3;
}

/**
 * @brief Reduces a value to a short token fit for the exchange log.
 *
 * @param value  Any value; NULL is None.
 * @param limit  Most characters kept.
 * @return Its printable characters without spaces, cut to the limit; "-"
 *         when none is left.
 */

static char *printable(const sp_val *value, int64_t limit)
{
	struct sp_buf *kept = sp_buf_new();
	const char *p = text_of(value);
	char *text;

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);

		if (cp != ' ' && printable_cp(cp))
			sp_buf_addcp(kept, cp);
	}

	text = sp_cpslice(sp_buf_str(kept), 0, limit);

	return *text ? text : sp_strdup("-");
}

/**
 * @brief Names a client for the log, from its clientInfo.
 *
 * @param info  The clientInfo; anything that is not a dict names none.
 * @return "name/version"; NULL for none.
 */

static char *client_name(const sp_val *info)
{
	if (!spv_is_dict(info))
		return NULL;

	return printable(spv_str(sp_cat(spv_has(info, "name") ? text_of(spv_get(info, "name")) :
							       "?",
					"/",
					spv_has(info, "version") ?
						text_of(spv_get(info, "version")) : "?",
					NULL)),
			 64);
}

/**
 * @brief Decodes an Mcp-Name header value, Base64 sentinel included.
 *
 * @param value  The header value.
 * @return The name; NULL when the encoded form is malformed.
 */

static char *header_value(const char *value)
{
	struct sp_bytes decoded;

	if (!sp_startswith(value, "=?base64?") || !sp_endswith(value, "?="))
		return sp_strdup(value);

	decoded = sp_b64decode(sp_slice(value, 9, -2), true);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	if (!sp_utf8_valid((const char *)decoded.data, decoded.len))
		return NULL;

	return sp_strndup((const char *)decoded.data, decoded.len);
}

/**
 * @brief Decides a request's protocol era and the version it is served at.
 *
 * An initialize opens a legacy session whatever else it carries. Any other
 * request is modern when its _meta names a version, or when its header
 * names one no handshake revision has; without either it is a legacy
 * request, and a missing header means 2025-03-26.
 *
 * @param method          The request's method.
 * @param header_version  MCP-Protocol-Version; NULL when absent.
 * @param meta_version    The _meta version; NULL when absent.
 * @param version         Set to the version served at; NULL for none.
 * @return "legacy" or "modern".
 */

static const char *era_of(const char *method, const char *header_version,
			  const sp_val *meta_version, sp_val **version)
{
	if (sp_streq(method, "initialize")) {
		*version = NULL;

		return "legacy";
	}

	if (meta_version) {
		*version = spv_copy(meta_version);

		return "modern";
	}

	if (!header_version) {
		*version = spv_str("2025-03-26");

		return "legacy";
	}

	*version = spv_str(header_version);

	if (sp_strv_contains(chatgpt_bridge_legacy_versions(), header_version))
		return "legacy";

	return "modern";
}

/**
 * @brief Maps the reason of a refused events/subscribe to its log category.
 *
 * The three reasons this bridge itself rejects with, and nothing derived
 * from a request.
 *
 * @param reason  The refusal's data.reason; NULL for none.
 * @return The category; "unknown" for any other reason.
 */

static const char *denial_category(const char *reason)
{
	if (sp_streq(reason, "an authenticated principal is required"))
		return "principal_required";

	if (sp_streq(reason, "not a supervision group the operator authorized"))
		return "group_not_authorized";

	if (sp_streq(reason, "not a supervised session of this group"))
		return "session_not_in_group";

	return "unknown";
}

/**
 * @brief Builds a JSON-RPC error answer.
 *
 * @param ident  The request id; NULL for none.
 * @param code   The error code.
 * @param text   The message.
 * @param data   The data; NULL for none.
 * @return The answer.
 */

static sp_val *rpc_error(const sp_val *ident, int64_t code, const char *text, sp_val *data)
{
	sp_val *error = spv_dict_of("code", spv_int(code), "message", spv_str(text), NULL);

	if (data)
		spv_set(error, "data", data);

	return spv_dict_of("jsonrpc", spv_str("2.0"), "id", spv_copy(ident), "error", error, NULL);
}

/**
 * @brief Builds a JSON-RPC result; a modern one carries resultType and the
 *        server's name.
 *
 * @param ident   The request id.
 * @param result  The result dict.
 * @param modern  Whether the request is of the modern era.
 * @return The answer.
 */

static sp_val *rpc_result(const sp_val *ident, sp_val *result, bool modern)
{
	if (modern) {
		result = spv_copy(result);
		spv_set_str(result, "resultType", "complete");
		spv_set(result, "_meta",
			spv_dict_of(CHATGPT_BRIDGE_META_SERVER, chatgpt_bridge_server_info(), NULL));
	}

	return spv_dict_of("jsonrpc", spv_str("2.0"), "id", spv_copy(ident), "result", result,
			   NULL);
}

/**
 * @brief Builds a tool's answer content.
 *
 * @param text   The text.
 * @param error  Whether it reports a failure.
 * @return {content: [{type: text, text}], isError}.
 */

static sp_val *content(const char *text, bool error)
{
	return spv_dict_of("content",
			   spv_list_of(1, spv_dict_of("type", spv_str("text"), "text", spv_str(text),
						      NULL)),
			   "isError", spv_bool(error), NULL);
}

/**
 * @brief A modern request's refusal: code, message and data.
 */

struct refusal {
	int64_t code;
	const char *message;
	sp_val *data;
};

/**
 * @brief Checks a modern request against its headers.
 *
 * @param method          The request's method.
 * @param params          Its params.
 * @param headers         Its headers, names in lower case.
 * @param header_version  MCP-Protocol-Version; NULL when absent.
 * @param meta_version    The _meta version; NULL when absent.
 * @return The refusal; NULL when the request may be served.
 */

static struct refusal *modern_failure(const char *method, const sp_val *params,
				      const sp_val *headers, const char *header_version,
				      const sp_val *meta_version)
{
	struct refusal *out = SP_NEW(struct refusal);
	const sp_val *version = spv_truthy(meta_version) ? meta_version :
				header_version ? spv_str(header_version) : NULL;
	const char *sent = spv_get_str(headers, "mcp-method");
	const char *named = spv_get_str(headers, "mcp-name");

	if (header_version && meta_version && !spv_eq(spv_str(header_version), meta_version)) {
		out->code = CHATGPT_BRIDGE_HEADER_MISMATCH;
		out->message = sp_fmt("Header mismatch: MCP-Protocol-Version header '%s' does not "
				      "match body '%s'",
				      printable(spv_str(header_version), 64),
				      printable(meta_version, 64));

		return out;
	}

	if (!spv_is_str(version) ||
	    !sp_strv_contains(chatgpt_bridge_modern_versions(), spv_as_str(version))) {
		out->code = CHATGPT_BRIDGE_UNSUPPORTED_VERSION;
		out->message = "Unsupported protocol version";
		out->data = spv_dict_of("supported", spv_from_strv(chatgpt_bridge_supported_versions()),
					"requested",
					spv_is_str(version) ? spv_copy(version) : NULL, NULL);

		return out;
	}

	if (sent && !sp_streq(sent, method)) {
		out->code = CHATGPT_BRIDGE_HEADER_MISMATCH;
		out->message = "Header mismatch: Mcp-Method header does not match the body method";

		return out;
	}

	if (named && (sp_streq(method, "tools/call") ||
		      sp_strv_contains(bridge_subscriptions_named_methods(), method))) {
		char *decoded = header_value(named);
		sp_val *name = spv_get(params, "name");
		bool same = decoded ? spv_eq(spv_str(decoded), name) : name == NULL;

		if (!same) {
			out->code = CHATGPT_BRIDGE_HEADER_MISMATCH;
			out->message = "Header mismatch: Mcp-Name header does not match the body name";

			return out;
		}
	}

	return NULL;
}

/**
 * @brief Answers one request of either era.
 *
 * @param bridge     The bridge.
 * @param method     The request's method.
 * @param ident      Its id.
 * @param params     Its params.
 * @param modern     Whether it is of the modern era.
 * @param log        The exchange's log fields, added to.
 * @param principal  The authenticated caller; NULL for none.
 * @return The JSON-RPC answer; NULL with a pending error that is not one a
 *         tool may report.
 */

static sp_val *dispatch(struct bridge *bridge, const char *method, const sp_val *ident,
			const sp_val *params, bool modern, sp_val *log, const char *principal)
{
	if (sp_streq(method, "initialize")) {
		const char *asked = spv_get_str(params, "protocolVersion");
		const char *version = asked && sp_strv_contains(chatgpt_bridge_legacy_versions(),
								asked) ?
					      asked : chatgpt_bridge_legacy_versions()->items[0];

		spv_set_str(log, "version", version);

		return rpc_result(ident,
				  spv_dict_of("protocolVersion", spv_str(version),
					      "capabilities", chatgpt_bridge_capabilities(bridge),
					      "serverInfo", chatgpt_bridge_server_info(),
					      "instructions",
					      spv_str(chatgpt_bridge_instructions(bridge)), NULL),
				  false);
	}

	if (sp_streq(method, "server/discover"))
		return rpc_result(ident,
				  spv_dict_of("supportedVersions",
					      spv_from_strv(chatgpt_bridge_supported_versions()),
					      "capabilities", chatgpt_bridge_capabilities(bridge),
					      "instructions",
					      spv_str(chatgpt_bridge_instructions(bridge)),
					      "ttlMs", spv_int(CHATGPT_BRIDGE_LIST_TTL_MS),
					      "cacheScope", spv_str("public"), NULL),
				  true);

	/*
	 * Without the service, events/ is an unknown method, as the extension
	 * asks of a server that does not offer it.
	 */

	if (sp_strv_contains(bridge_subscriptions_methods(), method) && bridge->event_service) {
		sp_val *result, *payload, *data;

		spv_set_str(log, "event", printable(spv_get(params, "name"), 64));
		result = event_service_handle(bridge->event_service, method, params, principal);

		if (result)
			return rpc_result(ident, result, modern);

		if (!sp_err_is(&EventError))
			return NULL;

		payload = sp_err_payload();
		sp_err_clear();
		data = spv_get(payload, "data");

		/*
		 * The safe log learns which refusal this was, from a fixed
		 * allowlist of the known reasons only.
		 */

		if (spv_get_int(payload, "code", 0) == BRIDGE_SUBSCRIPTIONS_FORBIDDEN &&
		    sp_streq(method, "events/subscribe"))
			spv_set_str(log, "deny",
				    denial_category(spv_is_dict(data) ? spv_get_str(data, "reason") :
									NULL));

		return rpc_error(ident, spv_get_int(payload, "code", 0),
				 spv_get_str(payload, "message"), data);
	}

	if (sp_streq(method, "ping"))
		return rpc_result(ident, spv_dict(), modern);

	if (sp_streq(method, "tools/list")) {
		sp_val *listed = spv_dict_of("tools", spv_copy(chatgpt_bridge_tools()), NULL);

		spv_set_int(log, "tools", (int64_t)spv_len(chatgpt_bridge_tools()));

		if (modern) {
			spv_set_int(listed, "ttlMs", CHATGPT_BRIDGE_LIST_TTL_MS);
			spv_set_str(listed, "cacheScope", "public");
		}

		return rpc_result(ident, listed, modern);
	}

	if (sp_streq(method, "tools/call")) {
		sp_val *name = spv_get(params, "name"), *arguments = spv_get(params, "arguments");
		sp_val *value;

		spv_set_str(log, "tool", printable(name, 64));

		if (!spv_is_str(name) || !sp_set_has(chatgpt_bridge_tool_names(), spv_as_str(name)))
			return rpc_error(ident, CHATGPT_BRIDGE_INVALID_PARAMS,
					 sp_cat("Unknown tool: ", printable(name, 64), NULL), NULL);

		if (arguments && !spv_is_dict(arguments))
			return rpc_error(ident, CHATGPT_BRIDGE_INVALID_PARAMS,
					 "arguments must be an object", NULL);

		value = bridge_call(bridge, spv_as_str(name),
				    spv_truthy(arguments) ? arguments : spv_dict());

		if (!value && sp_err()) {
			char *text;

			if (sp_err_is(&chatgpt_bridge_ToolError))
				text = sp_strdup(sp_err_msg());
			else if (sp_err_is(&Exception))
				text = sp_fmt("bridge failure: %s: %s", sp_err_type()->name,
					      sp_err_msg());
			else
				return NULL;

			sp_err_clear();
			spv_set_bool(log, "tool_error", true);

			return rpc_result(ident, content(text, true), modern);
		}

		return rpc_result(ident, content(sp_json_dumps_ex(value, SP_JSON_UNICODE, 1), false),
				  modern);
	}

	return rpc_error(ident, CHATGPT_BRIDGE_METHOD_NOT_FOUND,
			 sp_cat("Method not found: ", printable(spv_str(method), 64), NULL), NULL);
}

/**
 * @brief Builds a log dict: the given fields first, then another dict's.
 *
 * @param first  The first fields, as a dict.
 * @param rest   The fields after them; NULL for none.
 * @return The merged dict.
 */

static sp_val *log_fields(sp_val *first, const sp_val *rest)
{
	if (rest)
		spv_update(first, rest);

	return first;
}

/**
 * @brief Answers one JSON-RPC message.
 *
 * A notification, or a client's response, is accepted with no body. A
 * modern request is checked against its headers first. A tool's refusal or
 * failure is a result marked isError, not a JSON-RPC error.
 *
 * @param bridge     The bridge.
 * @param message    The decoded message.
 * @param headers    Dict of the request's headers, names in lower case.
 * @param principal  The authenticated caller; NULL allows no event
 *                   subscription.
 * @return The reply.
 */

struct reply *chatgpt_bridge_respond(struct bridge *bridge, const sp_val *message,
				     const sp_val *headers, const char *principal)
{
	sp_val *method_value, *ident, *params, *meta, *meta_version, *version, *log, *answer;
	const char *method, *header_version, *era;
	sp_val *error;

	if (!spv_is_dict(message) || !sp_streq(spv_get_str(message, "jsonrpc"), "2.0"))
		return reply_new(400,
				 rpc_error(NULL, CHATGPT_BRIDGE_INVALID_REQUEST,
					   "not a JSON-RPC 2.0 message", NULL),
				 spv_dict_of("rpc", spv_str("invalid"), NULL));

	method_value = spv_get(message, "method");
	ident = spv_get(message, "id");

	/* A notification, or a response from a client: accepted with no body. */

	if (!spv_is_str(method_value) || !spv_has(message, "id"))
		return reply_new(202, NULL,
				 spv_dict_of("method", spv_str(printable(method_value, 64)),
					     "rpc", spv_str("notification"), NULL));

	method = spv_as_str(method_value);
	params = spv_get(message, "params");

	if (!params)
		params = spv_dict();

	if (!spv_is_dict(params))
		return reply_new(400,
				 rpc_error(ident, CHATGPT_BRIDGE_INVALID_PARAMS,
					   "params must be an object", NULL),
				 spv_dict_of("method", spv_str(printable(method_value, 64)),
					     "rpc", spv_int(CHATGPT_BRIDGE_INVALID_PARAMS), NULL));

	meta = spv_is_dict(spv_get(params, "_meta")) ? spv_get(params, "_meta") : spv_dict();
	meta_version = spv_get(meta, CHATGPT_BRIDGE_META_VERSION);
	header_version = spv_get_str(headers, "mcp-protocol-version");
	era = era_of(method, header_version, meta_version, &version);
	log = spv_dict_of("era", spv_str(era), "method", spv_str(printable(method_value, 64)),
			  "version", version, NULL);

	{
		sp_val *info = spv_get(meta, CHATGPT_BRIDGE_META_CLIENT);
		char *name = client_name(spv_truthy(info) ? info : spv_get(params, "clientInfo"));

		spv_set(log, "client", name ? spv_str(name) : NULL);
	}

	if (sp_streq(era, "modern")) {
		struct refusal *failure = modern_failure(method, params, headers, header_version,
							 meta_version);
		struct sp_strv *missing = sp_strv_new();

		if (failure)
			return reply_new(400,
					 rpc_error(ident, failure->code, failure->message,
						   failure->data),
					 log_fields(spv_dict_of("rpc", spv_int(failure->code), NULL),
						    log));

		/*
		 * What a strict server would refuse but a client in the field
		 * may leave out is served, and named in the log.
		 */

		if (!spv_len(meta))
			sp_strv_push(missing, "_meta");

		if (!spv_has(headers, "mcp-method"))
			sp_strv_push(missing, "Mcp-Method");

		spv_set(log, "lenient", missing->len ? spv_str(sp_join(",", missing)) : NULL);
	}

	answer = dispatch(bridge, method, ident, params, sp_streq(era, "modern"), log, principal);

	if (!answer)
		return NULL;

	error = spv_get(answer, "error");

	if (!error)
		return reply_new(200, answer, log);

	spv_set(log, "rpc", spv_get(error, "code"));

	/*
	 * A modern server answers an unknown method 404 with its JSON-RPC body,
	 * so a client tells it apart from a server that hosts no MCP endpoint.
	 */

	return reply_new(sp_streq(era, "modern") &&
					 spv_get_int(error, "code", 0) == CHATGPT_BRIDGE_METHOD_NOT_FOUND ?
				 404 : 200,
			 answer, log);
}

/**
 * @brief Writes one line about a POST to the standard error.
 *
 * Never a header, the token, arguments or a result.
 *
 * @param reply    What was answered.
 * @param started  Monotonic time the request arrived at, in seconds.
 */

void chatgpt_bridge_log_exchange(const struct reply *reply, double started)
{
	sp_val *fields = spv_dict_of("http", spv_int(reply->status), NULL), *value;
	struct sp_strv *parts = sp_strv_new();
	const char *key;

	spv_update(fields, reply->log);
	spv_setdefault(fields, "rpc", spv_str("ok"));
	spv_set_int(fields, "ms", (int64_t)((sp_time_monotonic() - started) * 1000));

	SPV_DICT_FOREACH(fields, key, value) {
		if (value)
			sp_strv_push(parts, sp_fmt("%s=%s", key, spv_to_str(value)));
	}

	fprintf(stderr, "[%s] mcp %s\n", CHATGPT_BRIDGE_SERVER_NAME, sp_join(" ", parts));
	fflush(stderr);
}

/**
 * @brief Tells whether a request accepts a JSON answer.
 *
 * @param headers  The request's headers, names in lower case.
 * @return True when there is no Accept header or it names a JSON type.
 */

static bool accepts_json(const sp_val *headers)
{
	const char *accept = spv_get_str(headers, "accept");
	struct sp_strv *parts;

	if (!accept)
		return true;

	parts = sp_split(accept, ",");

	for (size_t i = 0; i < parts->len; i++) {
		char *kind = NULL;

		sp_partition(parts->items[i], ";", &kind, NULL);
		kind = sp_lower(sp_strip(kind));

		if (sp_streq(kind, "application/json") || sp_streq(kind, "application/*") ||
		    sp_streq(kind, "*/*"))
			return true;
	}

	return false;
}

struct chatgpt_bridge_handler {
	struct bridge *bridge;
	const char *token;
	struct sp_set *allowed_origins;	/**< Without a trailing slash, in lower case. */
	const char *principal;		/**< The subscriber the token names. */
};

/**
 * @brief Binds a bridge to its token and its allowed origins.
 *
 * @param bridge   The bridge.
 * @param token    The secret a request must carry.
 * @param origins  Origins a request may name; NULL for
 *                 chatgpt_bridge_default_origins().
 * @return The handler to serve requests with.
 */

struct chatgpt_bridge_handler *chatgpt_bridge_make_handler(struct bridge *bridge,
							   const char *token,
							   const struct sp_strv *origins)
{
	struct chatgpt_bridge_handler *self = SP_NEW(struct chatgpt_bridge_handler);

	origins = origins ? origins : chatgpt_bridge_default_origins();
	self->bridge = bridge;
	self->token = token;
	self->allowed_origins = sp_set_new();

	for (size_t i = 0; i < origins->len; i++)
		sp_set_add(self->allowed_origins, sp_lower(sp_rstrip_chars(origins->items[i], "/")));

	self->principal = bridge_subscriptions_principal_for(token);
	chatgpt_bridge_tools();
	chatgpt_bridge_supported_versions();
	chatgpt_bridge_server_info();

	return self;
}

/**
 * @brief Gathers a request's headers, names in lower case, values trimmed.
 *
 * @param req  The request.
 * @return The dict; a name sent twice keeps its last value.
 */

static sp_val *headers_of(const struct sp_httpd_req *req)
{
	sp_val *headers = spv_dict();

	for (size_t i = 0; i < req->headers->len; i++) {
		char *name = NULL, *value = NULL;

		sp_partition(req->headers->items[i], ":", &name, &value);
		spv_set_str(headers, sp_lower(name), sp_strip(value));
	}

	return headers;
}

/**
 * @brief Checks the token a request carries, in its path or as a bearer.
 *
 * @param self  The handler.
 * @param req   The request.
 * @return 1 when it carries the token; 0 when it carries another; -1 when
 *         the path is not the endpoint's.
 */

static int authorised(const struct chatgpt_bridge_handler *self, const struct sp_httpd_req *req)
{
	char *path = sp_rstrip_chars(req->path, "/");
	const char *given = "";

	if (sp_startswith(path, "/mcp/")) {
		given = path + strlen("/mcp/");
	} else if (sp_streq(path, "/mcp")) {
		const char *header = sp_or(sp_httpd_req_header(req, "Authorization"), "");

		given = sp_startswith(header, "Bearer ") ? header + 7 : "";
	} else {
		return -1;
	}

	return sp_compare_digest_str(given, self->token) ? 1 : 0;
}

/**
 * @brief Sends a whole answer.
 *
 * @param resp    Where to answer.
 * @param status  HTTP status.
 * @param body    The body; NULL or "" for none.
 * @param allow   The Allow header's value; NULL for none.
 */

static void send_answer(struct sp_httpd_resp *resp, int64_t status, const char *body,
			const char *allow)
{
	size_t length = body ? strlen(body) : 0;

	sp_httpd_resp_status(resp, (int)status, NULL);

	if (length)
		sp_httpd_resp_header(resp, "Content-Type", "application/json");

	if (allow)
		sp_httpd_resp_header(resp, "Allow", allow);

	sp_httpd_resp_send(resp, body, length);
	sp_err_clear();
}

/**
 * @brief Sends a reply and logs the exchange.
 *
 * @param resp     Where to answer.
 * @param reply    The reply.
 * @param started  Monotonic time the request arrived at.
 */

static void answer(struct sp_httpd_resp *resp, const struct reply *reply, double started)
{
	send_answer(resp, reply->status,
		    reply->body ? sp_json_dumps_ex(reply->body, SP_JSON_UNICODE, -1) : NULL, NULL);
	chatgpt_bridge_log_exchange(reply, started);
}

/**
 * @brief Refuses a request whose Origin is not allowed.
 *
 * @param self  The handler.
 * @param req   The request.
 * @param resp  Where to answer.
 * @return True when the request was refused and answered.
 */

static bool origin_refused(const struct chatgpt_bridge_handler *self,
			   const struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	const char *origin = sp_httpd_req_header(req, "Origin");

	if (!origin || sp_set_has(self->allowed_origins, sp_lower(sp_rstrip_chars(origin, "/"))))
		return false;

	sp_httpd_resp_close(resp);
	answer(resp,
	       reply_new(403, rpc_error(NULL, CHATGPT_BRIDGE_INVALID_REQUEST, "Origin not allowed",
					NULL),
			 spv_dict_of("rpc", spv_str("origin"),
				     "origin", spv_str(printable(spv_str(origin), 64)), NULL)),
	       sp_time_monotonic());

	return true;
}

/**
 * @brief Answers a GET or a DELETE.
 *
 * No server-initiated stream and no session to end: every answer is the
 * response to a POST.
 *
 * @param self  The handler.
 * @param req   The request.
 * @param resp  Where to answer.
 */

static void do_get(const struct chatgpt_bridge_handler *self, struct sp_httpd_req *req,
		   struct sp_httpd_resp *resp)
{
	int allowed = authorised(self, req);

	if (allowed == 1 && origin_refused(self, req, resp))
		return;

	if (allowed == 1)
		send_answer(resp, 405, NULL, "POST");
	else
		send_answer(resp, allowed < 0 ? 404 : 401, NULL, NULL);
}

/**
 * @brief Answers a batch of JSON-RPC messages.
 *
 * Only 2025-03-26 allowed a batch; a later version is one message per POST.
 *
 * @param self       The handler.
 * @param messages   The batch.
 * @param headers    The request's headers, names in lower case.
 * @return The reply; NULL with a pending error.
 */

static struct reply *batch(const struct chatgpt_bridge_handler *self, const sp_val *messages,
			   const sp_val *headers)
{
	const char *version = spv_has(headers, "mcp-protocol-version") ?
				      spv_get_str(headers, "mcp-protocol-version") : "2025-03-26";
	sp_val *bodies = spv_list(), *message;

	if (!spv_len(messages) ||
	    !(sp_streq(version, "2025-03-26") || sp_streq(version, "2024-11-05")))
		return reply_new(400,
				 rpc_error(NULL, CHATGPT_BRIDGE_INVALID_REQUEST,
					   "a batch is not allowed at this version", NULL),
				 spv_dict_of("rpc", spv_int(CHATGPT_BRIDGE_INVALID_REQUEST),
					     "method", spv_str("batch"), NULL));

	SPV_LIST_FOREACH(messages, message) {
		struct reply *reply = chatgpt_bridge_respond(self->bridge, message, headers,
							     self->principal);

		if (!reply)
			return NULL;

		if (reply->status != 202 && spv_truthy(reply->body))
			spv_append(bodies, reply->body);
	}

	return reply_new(spv_len(bodies) ? 200 : 202, spv_len(bodies) ? bodies : NULL,
			 spv_dict_of("era", spv_str("legacy"), "method", spv_str("batch"),
				     "size", spv_int((int64_t)spv_len(messages)), NULL));
}

/**
 * @brief Answers a POST: one JSON-RPC message, or a batch.
 *
 * @param self  The handler.
 * @param req   The request.
 * @param resp  Where to answer.
 */

static void do_post(const struct chatgpt_bridge_handler *self, struct sp_httpd_req *req,
		    struct sp_httpd_resp *resp)
{
	double started = sp_time_monotonic();
	int allowed = authorised(self, req);
	struct sp_buf *raw = sp_buf_new();
	sp_val *headers, *message;
	const char *kind, *given;
	char *media = NULL;
	struct reply *reply;
	int64_t length = 0;

	/*
	 * A refusal leaves the body unread: on a kept connection it would be
	 * taken for the next request.
	 */

	if (allowed != 1) {
		sp_httpd_resp_close(resp);
		send_answer(resp, allowed < 0 ? 404 : 401, NULL, NULL);

		return;
	}

	if (origin_refused(self, req, resp))
		return;

	headers = headers_of(req);
	given = spv_get_str(headers, "content-length");

	if (!sp_empty(given) && !sp_parse_int(given, &length))
		length = -1;

	if (length < 0 || length > CHATGPT_BRIDGE_MAX_BODY) {
		answer(resp, reply_new(length > CHATGPT_BRIDGE_MAX_BODY ? 413 : 400, NULL,
				       spv_dict_of("rpc", spv_str("body"), NULL)),
		       started);

		return;
	}

	while ((int64_t)raw->len < length) {
		size_t got = 0;
		char *chunk = sp_httpd_req_read(req, (size_t)(length - (int64_t)raw->len), &got);

		if (!chunk)
			return;

		if (!got)
			break;

		sp_buf_addn(raw, chunk, got);
	}

	kind = spv_has(headers, "content-type") ? spv_get_str(headers, "content-type") :
						  "application/json";
	sp_partition(kind, ";", &media, NULL);

	if (!sp_contains(sp_lower(media), "json")) {
		answer(resp, reply_new(415, NULL, spv_dict_of("rpc", spv_str("content-type"), NULL)),
		       started);

		return;
	}

	if (!accepts_json(headers)) {
		answer(resp, reply_new(406, NULL, spv_dict_of("rpc", spv_str("accept"), NULL)),
		       started);

		return;
	}

	message = NULL;

	if (strlen(sp_buf_str(raw)) == raw->len && sp_utf8_valid(raw->data, raw->len))
		message = sp_json_loads(sp_buf_str(raw));

	if (!message && (sp_err() || strlen(sp_buf_str(raw)) != raw->len ||
			 !sp_utf8_valid(raw->data, raw->len))) {
		if (sp_err() && !sp_err_is(&ValueError))
			return;

		sp_err_clear();
		answer(resp,
		       reply_new(400, rpc_error(NULL, CHATGPT_BRIDGE_PARSE_ERROR, "Parse error", NULL),
				 spv_dict_of("rpc", spv_int(CHATGPT_BRIDGE_PARSE_ERROR), NULL)),
		       started);

		return;
	}

	if (spv_is_list(message))
		reply = batch(self, message, headers);
	else
		reply = chatgpt_bridge_respond(self->bridge, message, headers, self->principal);

	if (!reply)
		return;

	answer(resp, reply, started);
}

/**
 * @brief Answers one HTTP request of the bridge's server.
 *
 * GET and DELETE are refused with what they need to know; POST carries the
 * exchange; any other method is unsupported.
 *
 * @param ctx   The struct chatgpt_bridge_handler.
 * @param req   The request.
 * @param resp  Where to answer.
 */

static void serve(void *ctx, struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	const struct chatgpt_bridge_handler *self = static_cast<const struct chatgpt_bridge_handler*>(ctx);

	if (sp_streq(req->method, "GET") || sp_streq(req->method, "DELETE"))
		do_get(self, req, resp);
	else if (sp_streq(req->method, "POST"))
		do_post(self, req, resp);
	else
		sp_httpd_resp_error(resp, 501,
				    sp_fmt("Unsupported method (%s)", sp_repr(req->method)));
}

/**
 * @brief Logs an error page the server built, never the request line.
 *
 * The request line holds the path, which may hold the token.
 *
 * @param ctx      Unused.
 * @param method   The request's method; NULL when it could not be parsed.
 * @param status   The status sent.
 * @param message  Its explanation.
 */

static void log_server_error(void *ctx, const char *method, int status, const char *message)
{
	fprintf(stderr, "[%s] %s %s\n", CHATGPT_BRIDGE_SERVER_NAME, method ? method : "None",
		message);
}

/**
 * @brief Reads the bridge's secret, creating it on first use.
 *
 * Kept in a file only its user can read, so a connector URL survives a
 * restart.
 *
 * @param path  The token file.
 * @return The token; NULL with a pending error.
 * @exception OSError when the file can be neither read nor created.
 */

char *chatgpt_bridge_load_token(const char *path)
{
	char *token = sp_fs_read_text(path);
	int fd;

	if (token) {
		token = sp_strip(token);
	} else {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();
		token = (char*)"";
	}

	if (*token)
		return token;

	if (sp_fs_mkdir(sp_path_dirname(path), 0700, true, true) < 0)
		return NULL;

	token = sp_token_urlsafe(32);
	fd = sp_fd_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	if (fd < 0)
		return NULL;

	if (sp_fd_write_all(fd, sp_cat(token, "\n", NULL), strlen(token) + 1) < 0) {
		struct sp_err_state *error = sp_err_fetch();

		sp_fd_close(fd);
		sp_err_restore(error);

		return NULL;
	}

	if (sp_fd_close(fd) < 0)
		return NULL;

	return token;
}

/**
 * @brief Gathers the supervision groups the operator authorized.
 *
 * Those given on the command line, and one per line of the file that keeps
 * them across restarts (blank lines and # comments skipped). None of them:
 * events are off.
 *
 * @param given  Groups from --event-group; NULL for none.
 * @param path   <state>/bridge/event-groups; it may be absent.
 * @return The groups; NULL with a pending error.
 * @exception ValueError naming what is not a group name.
 */

struct sp_set *chatgpt_bridge_event_groups(const struct sp_strv *given, const char *path)
{
	struct sp_set *groups = given ? sp_set_from_strv(given) : sp_set_new();
	struct sp_strv *wrong = sp_strv_new(), *lines, *all;
	char *text = sp_fs_read_text(path);

	if (!text) {
		if (!sp_err_is(&FileNotFoundError))
			return NULL;

		sp_err_clear();
		text = (char*)"";
	}

	lines = sp_splitlines(text, false);

	for (size_t i = 0; i < lines->len; i++) {
		char *line = sp_strip(lines->items[i]);

		if (*line && !sp_startswith(sp_lstrip(lines->items[i]), "#"))
			sp_set_add(groups, line);
	}

	all = sp_set_sorted(groups);

	for (size_t i = 0; i < all->len; i++) {
		if (!sp_re_match(bridge_subscriptions_group(), all->items[i]))
			sp_strv_push(wrong, all->items[i]);
	}

	if (wrong->len)
		return static_cast<struct sp_set*>(sp_raise(&ValueError, "not a group name: %s", sp_join(", ", wrong)));

	return groups;
}

/**
 * @brief Creates the MCP event service of a bridge.
 *
 * @param groups     The authorized supervision groups.
 * @param state_dir  SPEAR's state directory; the subscriptions are kept
 *                   under its bridge/events.
 * @param token      The bridge's token, which names the one subscriber.
 * @param options    The event options of the command line.
 * @return The service; NULL, with no error, when no group is authorized;
 *         NULL with a pending error as event_service_new().
 */

struct event_service *chatgpt_bridge_event_service(const struct sp_set *groups,
						   const char *state_dir, const char *token,
						   const struct chatgpt_bridge_options *options)
{
	struct bridge_webhooks_transport *transport;

	if (!groups || !sp_set_len(groups))
		return NULL;

	transport = bridge_webhooks_transport_new(SP_TEMP(struct bridge_webhooks_transport_opts, {
		.allow_private = options->event_allow_private,
		.ca_file = options->event_ca_file,
		.hosts = options->event_callback_host,
	}));

	return event_service_new(groups,
				 sp_path_join(state_dir, "bridge", "events", "subscriptions.json",
					      NULL),
				 bridge_subscriptions_principal_for(token),
				 SP_TEMP(struct event_service_opts, {
					 .transport = transport,
					 .callback_hosts = options->event_callback_host,
				 }));
}

/**
 * @brief Decides the thinking profile the bridge gives its sessions.
 *
 * The flags, else the environment, else unrestricted.
 *
 * @param profile  --thinking; NULL or "" when not given.
 * @param budget   --thinking-budget as an int; NULL when not given.
 * @param env      Environment read when neither is given, a dict of name
 *                 to text; NULL for the process's.
 * @return The policy; NULL with a pending error.
 * @exception ThinkingConfigurationError when the profile does not hold.
 */

struct thinking_policy *chatgpt_bridge_operator_thinking(const char *profile,
							 const sp_val *budget,
							 const sp_val *env)
{
	if (!sp_empty(profile) || budget)
		return thinking_policy_new(sp_empty(profile) ? "unrestricted" : profile, budget);

	return thinking_policy_from_env(env);
}

/**
 * @brief Reads a list option of the command line.
 *
 * @param args  The parsed namespace.
 * @param dest  The option's key.
 * @return Its values; NULL when the option has no value at all.
 */

static struct sp_strv *list_option(const sp_val *args, const char *dest)
{
	sp_val *value = sp_args_get(args, dest);

	return value ? spv_to_strv(value) : NULL;
}

/**
 * @brief Reports the error that ends the bridge before it serves.
 *
 * @return The exit status, 1.
 */

static int failed(void)
{
	fprintf(stderr, "%s\n", sp_err_format());
	sp_err_clear();

	return 1;
}

/**
 * @brief Runs spear-bridge until it is interrupted or terminated.
 *
 * @param argc  Number of arguments, the program name included.
 * @param argv  [--host H] [--port N] [--root DIR]... [--spear-arg ARG]...
 *              [--allow-arg FLAG]... [--state-dir DIR] [--allow-origin O]...
 *              [--launcher PATH] [--thinking PROFILE] [--thinking-budget N]
 *              [--new-token] [--event-group NAME]...
 *              [--event-callback-host HOST]... [--event-allow-private]
 *              [--event-ca-file FILE].
 * @return 0 once stopped; 2 on a usage or configuration error.
 */

int chatgpt_bridge_main(int argc, char **argv)
{
	struct sp_args_parser_opt popts = {
		.prog = "spear-bridge",
		.description = "A SPEAR session driven over MCP, for an assistant that is not SPEAR.",
	};
	struct sp_args *parser = sp_args_new(&popts);
	struct chatgpt_bridge_options options = { 0 };
	struct thinking_policy *thinking;
	struct event_service *events;
	struct chatgpt_bridge_handler *handler;
	struct sp_strv *origins, *roots;
	struct sp_set *groups;
	struct bridge *bridge;
	struct sp_httpd *server;
	const char *state_dir_default = sp_env_get("SPEAR_STATE_DIR", "");
	const char *state_dir, *token, *token_origin;
	char *token_file;
	sp_val *args;

	sp_args_add(parser, "--host", SP_TEMP(struct sp_args_opt, { .dflt = spv_str("127.0.0.1") }));
	sp_args_add(parser, "--port", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_int(CHATGPT_BRIDGE_DEFAULT_PORT), .type = &sp_args_type_int }));
	sp_args_add(parser, "--root", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "a directory sessions may run in (repeatable; default: the current "
			"directory)" }));
	sp_args_add(parser, "--spear-arg", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "a spear-chat argument given to every session" }));
	sp_args_add(parser, "--allow-arg", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .help = "a spear-chat flag a client may add (repeatable)" }));
	sp_args_add(parser, "--state-dir", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(*state_dir_default ? state_dir_default :
						     chatgpt_bridge_app_dir()) }));
	sp_args_add(parser, "--allow-origin", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "an Origin a request may carry besides ChatGPT's (repeatable)" }));
	sp_args_add(parser, "--launcher", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_path_join(chatgpt_bridge_app_dir(), "spear-chat.sh", NULL)) }));
	sp_args_add(parser, "--thinking", SP_TEMP(struct sp_args_opt, {
		.choices = spv_from_strv(thinking_profiles()),
		.help = "the thinking profile of every session (default: SPEAR_THINKING, else "
			"unrestricted)" }));
	sp_args_add(parser, "--thinking-budget", SP_TEMP(struct sp_args_opt, {
		.type = &sp_args_type_int,
		.help = "reasoning tokens per model call, with --thinking bounded" }));
	sp_args_add(parser, "--new-token", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "replace the stored token (invalidates the old URL)" }));
	sp_args_add(parser, "--event-group", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "a supervision group whose turn ends are offered as MCP events "
			"(repeatable; also read from <state>/bridge/event-groups)" }));
	sp_args_add(parser, "--event-callback-host", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_APPEND, .dflt = spv_list(),
		.help = "a host webhook callbacks may go to (repeatable; '.example.com' for its "
			"subdomains; default: any public host)" }));
	sp_args_add(parser, "--event-allow-private", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "test receivers only: allow callbacks to private and loopback addresses" }));
	sp_args_add(parser, "--event-ca-file", SP_TEMP(struct sp_args_opt, {
		.help = "test receivers only: the CA their certificate is checked against" }));
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	options.host = sp_args_get_str(args, "host");
	options.port = sp_args_get_int(args, "port", CHATGPT_BRIDGE_DEFAULT_PORT);
	options.root = list_option(args, "root");
	options.spear_arg = list_option(args, "spear_arg");
	options.allow_arg = list_option(args, "allow_arg");
	options.state_dir = sp_args_get_str(args, "state_dir");
	options.allow_origin = list_option(args, "allow_origin");
	options.launcher = sp_args_get_str(args, "launcher");
	options.thinking = sp_args_get_str(args, "thinking");
	options.thinking_budget = sp_args_get(args, "thinking_budget");
	options.new_token = spv_truthy(sp_args_get(args, "new_token"));
	options.event_group = list_option(args, "event_group");
	options.event_callback_host = list_option(args, "event_callback_host");
	options.event_allow_private = spv_truthy(sp_args_get(args, "event_allow_private"));
	options.event_ca_file = sp_args_get_str(args, "event_ca_file");

	thinking = chatgpt_bridge_operator_thinking(options.thinking, options.thinking_budget,
						    NULL);

	if (!thinking) {
		char *reason;

		if (!sp_err_is(&ThinkingConfigurationError))
			return failed();

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		sp_args_error(parser, "%s", reason);

		return sp_args_exit_code();
	}

	state_dir = sp_path_pure(options.state_dir);
	token_file = sp_path_join(state_dir, "bridge", "token", NULL);

	if (options.new_token && sp_fs_exists(token_file) && sp_fs_unlink(token_file, false) < 0)
		return failed();

	token = sp_env_get("SPEAR_BRIDGE_TOKEN", "");
	token_origin = *token ? "SPEAR_BRIDGE_TOKEN" : token_file;

	if (!*token)
		token = chatgpt_bridge_load_token(token_file);

	if (!token)
		return failed();

	groups = chatgpt_bridge_event_groups(options.event_group,
					     sp_path_join(state_dir, "bridge", "event-groups", NULL));

	if (!groups) {
		char *reason;

		if (!sp_err_is(&ValueError))
			return failed();

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		sp_args_error(parser, "%s", reason);

		return sp_args_exit_code();
	}

	events = chatgpt_bridge_event_service(groups, state_dir, token, &options);

	if (!events && sp_err())
		return failed();

	roots = options.root && options.root->len ? options.root :
						    sp_strv_of(sp_fs_getcwd(), NULL);
	bridge = bridge_new(options.launcher, roots, state_dir,
			    sp_path_join(state_dir, "bridge", "sessions", NULL),
			    SP_TEMP(struct bridge_opts, {
				    .spear_args = options.spear_arg,
				    .allowed = options.allow_arg,
				    .thinking = thinking,
				    .event_service = events,
			    }));
	origins = sp_strv_copy(chatgpt_bridge_default_origins());
	sp_strv_extend(origins, options.allow_origin);
	handler = chatgpt_bridge_make_handler(bridge, token, origins);
	server = sp_httpd_new(SP_TEMP(struct sp_httpd_opts, {
				      .host = options.host,
				      .port = (int)options.port,
				      .close_grace = 0.1,
				      .on_error = log_server_error,
			      }),
			      serve, handler);

	if (!server)
		return failed();

	printf("%s: MCP on http://%s:%lld/mcp/<token>\n", CHATGPT_BRIDGE_SERVER_NAME, options.host,
	       (long long)options.port);
	printf("  protocol   : %s\n", sp_join(", ", chatgpt_bridge_supported_versions()));
	printf("  token      : %s\n", token_origin);
	printf("  roots      : %s\n", sp_join(", ", bridge->roots));
	printf("  state      : %s\n", state_dir);
	printf("  thinking   : %s\n", thinking_policy_describe(thinking));
	printf("  events     : %s%s\n",
	       sp_set_len(groups) ? sp_join(", ", sp_set_sorted(groups)) : "off",
	       events && options.event_allow_private ? " (private callbacks allowed: test only)" :
						       "");
	printf("  For ChatGPT, expose this port through an HTTPS tunnel and add "
	       "https://<tunnel>/mcp/<token> as a connector (no authentication).\n");
	fflush(stdout);

	/*
	 * The sessions run in process groups of their own, so a signal to the
	 * bridge does not reach them: it ends them itself rather than orphan
	 * them.
	 */

	sp_sigint_install();
	sp_signal_interrupt(SIGTERM);
	sp_err_clear();

	if (sp_httpd_serve_forever(server) < 0 && sp_err_is(&KeyboardInterrupt))
		sp_err_clear();

	sp_httpd_close(server);
	bridge_close(bridge);

	return sp_err() ? 1 : 0;
}
