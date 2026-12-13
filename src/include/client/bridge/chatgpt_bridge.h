/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A SPEAR session driven over MCP, for an assistant that is not SPEAR.
 *
 * ChatGPT (or any MCP client) starts spear-chat, sends it messages, answers
 * its questions and reads everything the turn did (the console, every tool
 * call with its complete result, the conversation the model saw, the runtime
 * trace) without anyone copying text between the two.
 *
 * The session is the real one. The bridge launches the launcher an operator
 * types, with its stdin and stdout on pipes: the backend selection, the
 * sandbox and the command policy all run exactly as they do at a terminal.
 * The bridge itself runs outside that sandbox, as the terminal does; it adds
 * no path around it. What it reads back is what SPEAR already records under
 * its state directory.
 *
 * Transport: MCP over HTTP, the JSON response form of the streamable
 * transport. Both protocol eras are served on the one endpoint: a 2026-07-28
 * client (server/discover, its version on every request) and an earlier one
 * (an initialize handshake). The bridge binds to the loopback by default and
 * answers only a request that carries its token, either in the path
 * (/mcp/<token>) or as a bearer credential.
 *
 * What a client may pass to spear-chat, how long the model may think, which
 * supervision groups have their turn ends offered as events, and which
 * reviewer the local supervisor is started with are all bounded by the
 * operator. No credential is ever accepted in a tool argument.
 */

#ifndef BRIDGE_CHATGPT_BRIDGE_H
#define BRIDGE_CHATGPT_BRIDGE_H

#include <common/sp.h>

#include <client/bridge/bridge_events.h>

struct sp_cond;
struct sp_lock;
struct sp_thread;
struct event_service;
struct thinking_policy;

/**
 * @brief How the server names itself.
 */

#define CHATGPT_BRIDGE_SERVER_NAME "spear-bridge"

/**
 * @brief The _meta keys a modern request and its answer carry.
 */

#define CHATGPT_BRIDGE_META_VERSION "io.modelcontextprotocol/protocolVersion"
#define CHATGPT_BRIDGE_META_CLIENT "io.modelcontextprotocol/clientInfo"
#define CHATGPT_BRIDGE_META_SERVER "io.modelcontextprotocol/serverInfo"

/**
 * @brief Milliseconds a client may cache tools/list and server/discover.
 */

#define CHATGPT_BRIDGE_LIST_TTL_MS 300000

/**
 * @brief JSON-RPC error codes the bridge answers with.
 */

#define CHATGPT_BRIDGE_PARSE_ERROR (-32700)
#define CHATGPT_BRIDGE_INVALID_REQUEST (-32600)
#define CHATGPT_BRIDGE_METHOD_NOT_FOUND (-32601)
#define CHATGPT_BRIDGE_INVALID_PARAMS (-32602)
#define CHATGPT_BRIDGE_HEADER_MISMATCH (-32020)
#define CHATGPT_BRIDGE_UNSUPPORTED_VERSION (-32022)

/**
 * @brief Where the bridge listens, and the largest request body it reads.
 */

#define CHATGPT_BRIDGE_DEFAULT_PORT 8765
#define CHATGPT_BRIDGE_MAX_BODY (4 * 1024 * 1024)

/**
 * @brief Bounds of one tool call: seconds waited, characters returned.
 *
 * A tool call that blocks longer than a client waits for is a lost answer,
 * so a wait is cut into calls the client repeats.
 */

#define CHATGPT_BRIDGE_DEFAULT_WAIT 45
#define CHATGPT_BRIDGE_MAX_WAIT 110
#define CHATGPT_BRIDGE_DEFAULT_CHARS 40000
#define CHATGPT_BRIDGE_MAX_CHARS 200000

/**
 * @brief What the chat prints when it waits for the next message, and the
 *        bracketed-paste marks a multi-line message is sent between.
 */

#define CHATGPT_BRIDGE_PROMPT_MARK "\x01\x1b[1m\x02> \x01\x1b[0m\x02"
#define CHATGPT_BRIDGE_PASTE_START "\x1b[200~"
#define CHATGPT_BRIDGE_PASTE_END "\x1b[201~"

/**
 * @brief Longest poll interval, in seconds, a supervisor may be started
 *        with.
 */

#define CHATGPT_BRIDGE_MAX_REVIEWER_WAIT 10

/**
 * @brief What initialize and server/discover tell a client to do, and what
 *        is added when events are offered.
 */

#define CHATGPT_BRIDGE_INSTRUCTIONS                                                    \
	"Drives real SPEAR sessions. start_session, then send; poll wait while "       \
	"state is 'running'. A question SPEAR asks mid-turn is answered with send. "   \
	"tool_results, model_turns and transcript give every intermediate step in "    \
	"full; follow 'cursor' while 'more'."
#define CHATGPT_BRIDGE_EVENTS_INSTRUCTIONS                                             \
	" Events: start_session with a supervision group, and subscribe to "           \
	"spear.turn.finished for that group: each turn's end is delivered without "    \
	"polling. The event carries no console; read it with read_output."

/**
 * @brief Gives the directory the client is installed in.
 *
 * The default state directory, and where the default launcher,
 * spear-chat.sh, is looked for.
 *
 * @return Its absolute path.
 */

const char *chatgpt_bridge_app_dir(void);

/**
 * @brief Gives the serverInfo the bridge announces.
 *
 * @return {"name": "spear-bridge", "version": "2"}; shared, never modified.
 */

sp_val *chatgpt_bridge_server_info(void);

/**
 * @brief Lists the revisions that carry their version on every request.
 *
 * @return The versions; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_modern_versions(void);

/**
 * @brief Lists the revisions that open a session with initialize.
 *
 * @return The versions, newest first; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_legacy_versions(void);

/**
 * @brief Lists every revision served: the modern ones, then the legacy ones.
 *
 * @return The versions; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_supported_versions(void);

/**
 * @brief Lists the origins a request may name when the operator adds none.
 *
 * A request that names another Origin is refused: no page in a browser
 * drives the bridge.
 *
 * @return ChatGPT's origins; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_default_origins(void);

/**
 * @brief Lists the flags a client may add when the operator names none.
 *
 * Which corpus, and whether the stored conversation is used. A backend or
 * permission flag is the operator's decision.
 *
 * @return The flags; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_default_allowed(void);

/**
 * @brief Gives the spear-chat flags that are followed by a value.
 *
 * @return The flags; shared, never modified.
 */

const struct sp_set *chatgpt_bridge_takes_value(void);

/**
 * @brief Gives the program a supervisor is started through.
 *
 * @return SPEAR_SUPERVISOR_LAUNCHER as it stood when first asked, else
 *         /usr/local/bin/spear-supervisor.
 */

const char *chatgpt_bridge_supervisor_launcher(void);

/**
 * @brief Lists the reviewers a supervisor may be started with.
 *
 * @return "predicate", "local", "openai"; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_reviewers(void);

/**
 * @brief Lists the repair architects a supervisor may be started with.
 *
 * @return "" (none), "local", "openai"; shared, never modified.
 */

const struct sp_strv *chatgpt_bridge_repairs(void);

/**
 * @brief Gives each tool's title and behaviour hints.
 *
 * What each tool does to the world, for a client deciding whether to ask
 * first.
 *
 * @return A dict of tool name to a [title, hints dict] list; shared, never
 *         modified.
 */

sp_val *chatgpt_bridge_annotations(void);

/**
 * @brief Gives the tool definitions tools/list answers with.
 *
 * @return A list of dicts: name, description, inputSchema, title,
 *         annotations; shared, never modified.
 */

sp_val *chatgpt_bridge_tools(void);

/**
 * @brief Gives the names of the tools.
 *
 * @return The names; shared, never modified.
 */

const struct sp_set *chatgpt_bridge_tool_names(void);

/**
 * @brief A tool call the bridge refuses; its message is the tool's answer.
 */

SP_EXC_DECLARE(chatgpt_bridge_ToolError);

/**
 * @brief Reduces console bytes to what a reader sees.
 *
 * No colour, no control sequence, and a line redrawn with a carriage return
 * once, in its last state.
 *
 * @param raw  The console as the session wrote it.
 * @return The cleaned text.
 */

char *chatgpt_bridge_clean(const char *raw);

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
			  int64_t *end, bool *more);

/**
 * @brief Where a turn recording ended when a turn was submitted.
 *
 * A position is only meaningful for the file that produced it, so it travels
 * with that file's identity.
 */

struct turn_recording_cursor {
	int64_t position;	/**< Offset a line appended next starts at. */
	uint64_t dev;		/**< Device of the file the position was read on. */
	uint64_t ino;		/**< Its inode. */
	bool missing;		/**< The recording did not exist yet: read from byte 0. */
};

/**
 * @brief The session's turns.jsonl, read for the reason a turn ended.
 *
 * The session appends one {"kind": "turn_end", ...} line per completed
 * submission. The bridge never writes the file.
 */

struct turn_recording {
	const char *path;
};

/**
 * @brief Gives the reasons a reader is allowed to state.
 *
 * The runtime's own vocabulary of terminal reasons, read from its source
 * rather than copied.
 *
 * @return The reason values; shared, never modified.
 */

const struct sp_set *turn_recording_known_reasons(void);

/**
 * @brief Names the recording of one session.
 *
 * @param path  Its turns.jsonl.
 * @return The reader.
 */

struct turn_recording *turn_recording_new(const char *path);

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

struct turn_recording_cursor *turn_recording_end(const struct turn_recording *self);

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
				  const struct turn_recording_cursor *cursor);

struct spear_process_child;

/**
 * @brief One spear-chat run on pipes, its console kept whole.
 *
 * The lock guards the console, the counters, the tracker and the turn
 * bookkeeping; its condition is signalled whenever the console grows or the
 * session ends.
 */

struct spear_process {
	const char *session_id;
	const char *group;			/**< Supervision group; NULL for none. */
	struct sp_strv *command;
	const char *cwd;
	double started;				/**< Epoch seconds. */
	const char *log_dir;
	const char *trace_file;
	const char *turns_file;
	const char *inputs_file;		/**< What was sent, as sent. */
	struct sp_buf *raw;			/**< The console as read, whole. */
	int64_t prompts;			/**< Prompt marks seen so far. */
	int64_t sent;				/**< Turns submitted so far. */
	struct turn_recording_cursor *pending;	/**< Recording's end at the open turn. */
	const char *last_reason;		/**< Why the last turn ended; NULL if unknown. */
	struct sp_cond *lock;
	struct turn_tracker *tracker;
	struct turn_recording *turns;
	FILE *console;				/**< console.log, appended as read. */
	struct spear_process_child *process;	/**< The child and its pipes. */
	struct sp_thread *reader;		/**< Thread reading the child's output. */
};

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
					void *sink_ctx, const char *group);

/**
 * @brief Tells whether the session's process still runs.
 *
 * @param self  The session.
 * @return True until it has exited.
 */

bool spear_process_alive(const struct spear_process *self);

/**
 * @brief Names the session's state.
 *
 * Every message is answered by a prompt once its turn is over; the first
 * prompt is the session being ready.
 *
 * @param self  The session.
 * @return "idle", "running" or "exited (<status>)".
 */

char *spear_process_state(struct spear_process *self);

/**
 * @brief Reads the state and emits the end of the open turn if it has ended.
 *
 * @param self  The session.
 * @return The state, as spear_process_state().
 */

char *spear_process_observe(struct spear_process *self);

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

bool spear_process_send(struct spear_process *self, const char *message);

/**
 * @brief Waits for the running turn to finish.
 *
 * @param self     The session.
 * @param seconds  Longest wait.
 * @return The state when the wait ended.
 */

char *spear_process_wait(struct spear_process *self, double seconds);

/**
 * @brief Gives the console so far, cleaned.
 *
 * @param self  The session.
 * @return The text, as chatgpt_bridge_clean() leaves it.
 */

char *spear_process_text(struct spear_process *self);

/**
 * @brief Interrupts the running turn, as Ctrl-C at the terminal.
 *
 * @param self  The session.
 */

void spear_process_interrupt(struct spear_process *self);

/**
 * @brief Ends the session: asks, then terminates, then kills.
 *
 * @param self   The session.
 * @param grace  Seconds given to each step (10 for a tool call).
 */

void spear_process_stop(struct spear_process *self, double grace);

/**
 * @brief Describes the session for list_sessions and start_session.
 *
 * @param self  The session.
 * @return A dict: session, state, cwd, command, started, messages_sent,
 *         console_chars, group and last_terminal_reason when there is one,
 *         and the tracker's observation of the turns.
 */

sp_val *spear_process_describe(struct spear_process *self);

/**
 * @brief Reads the pid a file records, while it still runs the supervisor.
 *
 * A pid reused by another program is not reported as one.
 *
 * @param pid_file  The file the supervisor's launcher writes.
 * @return The pid as an int; NULL, with no error, when none runs.
 */

sp_val *chatgpt_bridge_supervisor_alive(const char *pid_file);

/**
 * @brief Reads the persisted supervisor state, as ids, states and counts.
 *
 * @param state_dir  SPEAR's state directory.
 * @return A dict: controller, plan_fingerprint (16 characters), session,
 *         stop_reason, items (id, state, turn, expected_turn); NULL, with no
 *         error, when there is no readable state.
 */

sp_val *chatgpt_bridge_supervisor_state(const char *state_dir);

/**
 * @brief Gives the directory the launcher records its supervisor pid in.
 *
 * @param env  An environment, a dict of name to text; NULL for the process's.
 * @return SPEAR_SUPERVISOR_RUN, else /tmp/spear-supervisor.
 */

char *chatgpt_bridge_supervisor_run_dir(const sp_val *env);

/**
 * @brief What SPEAR recorded under its state directory, read and never
 *        written.
 */

struct audit_reader {
	const char *state_dir;
	const char *sessions;	/**< <state>/audit/sessions */
	const char *results;	/**< <state>/audit/tool-results */
};

/**
 * @brief Names the audit of one state directory.
 *
 * @param state_dir  SPEAR's state directory.
 * @return The reader.
 */

struct audit_reader *audit_reader_new(const char *state_dir);

/**
 * @brief Lists recorded sessions, most recently written first.
 *
 * @param self   The reader.
 * @param since  Epoch seconds: only sessions written from then on; NULL for
 *               all.
 * @param limit  Most sessions to list (20 for a tool call).
 * @return A list of {"audit_session", "written"} dicts.
 */

sp_val *audit_reader_list(const struct audit_reader *self, const sp_val *since, int64_t limit);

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

sp_val *audit_reader_snapshot(const struct audit_reader *self, const char *audit_id);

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

char *audit_reader_result(const struct audit_reader *self, const char *reference);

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

sp_val *audit_reader_tool_results(const struct audit_reader *self, const char *audit_id);

/**
 * @brief What a bridge is built with besides what it requires.
 */

struct bridge_opts {
	const struct sp_strv *spear_args;	/**< Given to every session; NULL: none. */
	const struct sp_strv *allowed;		/**< Flags a client may add; NULL: the default. */
	const sp_val *env;			/**< Dict of name to text; NULL: the process's. */
	struct thinking_policy *thinking;	/**< Profile of every session; NULL: unstated. */
	bridge_events_sink_fn event_sink;	/**< Takes every turn's end; NULL: none. */
	void *event_sink_ctx;
	struct event_service *event_service;	/**< NULL: events are off. */
};

/**
 * @brief The tools, over the sessions this bridge started.
 */

struct bridge {
	const char *launcher;
	struct thinking_policy *thinking;
	struct sp_strv *roots;			/**< Resolved directories sessions may run in. */
	const char *state_dir;
	struct audit_reader *audit;
	const char *log_root;
	struct sp_strv *spear_args;
	struct sp_set *allowed;
	sp_val *env;				/**< Dict of name to text. */
	struct event_service *event_service;
	struct sp_set *groups;			/**< The service's groups; empty without one. */
	bridge_events_sink_fn event_sink;	/**< Fans out to the service and opts' sink. */
	void *event_sink_ctx;
	struct sp_map *sessions;		/**< Session id -> struct spear_process *. */
	struct sp_lock *lock;			/**< Guards sessions. */
};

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
			  const struct bridge_opts *opts);

/**
 * @brief Tells the supervision group of a live session of this bridge.
 *
 * @param self        The bridge.
 * @param session_id  A bridge session id.
 * @return The group; NULL for an unknown or exited session, or one in no
 *         group.
 */

const char *bridge_session_group(struct bridge *self, const char *session_id);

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

sp_val *bridge_start_session(struct bridge *self, const sp_val *arguments);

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

sp_val *bridge_send(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool wait: waits for a running turn to finish.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, wait_seconds.
 * @return The console from the cursor; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_wait(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool read_output: the session console from a cursor, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {session, state, output, cursor, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_read_output(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool interrupt: interrupts the running turn.
 *
 * @param self       The bridge.
 * @param arguments  session.
 * @return {session, state}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_interrupt(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool stop_session: ends a session.
 *
 * @param self       The bridge.
 * @param arguments  session.
 * @return {session, state}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_stop_session(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool list_sessions: the bridge's sessions and the recorded ones.
 *
 * @param self       The bridge.
 * @param arguments  None is read.
 * @return {bridge_sessions, audit_sessions}.
 */

sp_val *bridge_list_sessions(struct bridge *self, const sp_val *arguments);

/**
 * @brief Gathers the completion events of the bridge's sessions.
 *
 * A recent window, per session, as the trackers keep them.
 *
 * @param self  The bridge.
 * @return A list of event dicts, session by session.
 */

sp_val *bridge_events(struct bridge *self);

/**
 * @brief Tool tool_results: every tool call made, with its complete result.
 *
 * @param self       The bridge.
 * @param arguments  session or audit_session, cursor, max_chars.
 * @return {json, cursor, total_chars, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError when neither is named, or the audit
 *            cannot be read.
 */

sp_val *bridge_tool_results(struct bridge *self, const sp_val *arguments);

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

sp_val *bridge_transcript(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool result: the stored text of one result reference, paged.
 *
 * @param self       The bridge.
 * @param arguments  reference, cursor, max_chars.
 * @return {result, cursor, more}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError as audit_reader_result().
 */

sp_val *bridge_result(struct bridge *self, const sp_val *arguments);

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

sp_val *bridge_supervisor_start(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool supervisor_status: whether a supervisor runs, and its state.
 *
 * @param self       The bridge.
 * @param arguments  None is read.
 * @return {running, pid, state}.
 */

sp_val *bridge_supervisor_status(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool trace: the runtime trace of a session, as JSONL, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {jsonl, cursor, more, file}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_trace(struct bridge *self, const sp_val *arguments);

/**
 * @brief Tool model_turns: every model response of a session, paged.
 *
 * @param self       The bridge.
 * @param arguments  session, cursor, max_chars.
 * @return {jsonl, cursor, more, file}; NULL with a pending error.
 * @exception chatgpt_bridge_ToolError for an unknown session.
 */

sp_val *bridge_model_turns(struct bridge *self, const sp_val *arguments);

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

sp_val *bridge_call(struct bridge *self, const char *name, const sp_val *arguments);

/**
 * @brief Stops every session, then the event service.
 *
 * The sessions run in process groups of their own, so a signal to the
 * bridge does not reach them: the bridge ends them rather than orphan them.
 *
 * @param self  The bridge.
 */

void bridge_close(struct bridge *self);

/**
 * @brief Gives the instructions a client is told, events included when on.
 *
 * @param bridge  The bridge.
 * @return The text.
 */

char *chatgpt_bridge_instructions(const struct bridge *bridge);

/**
 * @brief Gives the capabilities the server announces.
 *
 * @param bridge  The bridge.
 * @return {"tools": {}}, and the event service's own when there is one.
 */

sp_val *chatgpt_bridge_capabilities(const struct bridge *bridge);

/**
 * @brief What one POST is answered with, and what is logged about it.
 */

struct reply {
	int64_t status;	/**< HTTP status. */
	sp_val *body;	/**< JSON body; NULL for none. */
	sp_val *log;	/**< Fields of the exchange's log line, in order. */
};

/**
 * @brief Creates a reply.
 *
 * @param status  HTTP status.
 * @param body    JSON body; NULL for none.
 * @param log     Dict of log fields; NULL for none.
 * @return The reply.
 */

struct reply *reply_new(int64_t status, sp_val *body, sp_val *log);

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
				     const sp_val *headers, const char *principal);

/**
 * @brief Writes one line about a POST to the standard error.
 *
 * Never a header, the token, arguments or a result.
 *
 * @param reply    What was answered.
 * @param started  Monotonic time the request arrived at, in seconds.
 */

void chatgpt_bridge_log_exchange(const struct reply *reply, double started);

/**
 * @brief The HTTP face of a bridge: what the server runs for each request.
 *
 * It authenticates by the token in the path or the bearer credential,
 * refuses an Origin that is not allowed, answers a POST through
 * chatgpt_bridge_respond(), a GET or a DELETE with 405, and any other
 * method with 501.
 */

struct chatgpt_bridge_handler;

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
							   const struct sp_strv *origins);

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

char *chatgpt_bridge_load_token(const char *path);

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

struct sp_set *chatgpt_bridge_event_groups(const struct sp_strv *given, const char *path);

/**
 * @brief The command line of spear-bridge, parsed.
 */

struct chatgpt_bridge_options {
	const char *host;
	int64_t port;
	struct sp_strv *root;
	struct sp_strv *spear_arg;
	struct sp_strv *allow_arg;		/**< NULL when the flag was never given. */
	const char *state_dir;
	struct sp_strv *allow_origin;
	const char *launcher;
	const char *thinking;			/**< NULL when not given. */
	sp_val *thinking_budget;		/**< NULL when not given. */
	bool new_token;
	struct sp_strv *event_group;
	struct sp_strv *event_callback_host;
	bool event_allow_private;		/**< Test receivers only. */
	const char *event_ca_file;		/**< Test receivers only; NULL when not given. */
};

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
						   const struct chatgpt_bridge_options *options);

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
							 const sp_val *env);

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

int chatgpt_bridge_main(int argc, char **argv);

#endif
