/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Follow a SPEAR session the ChatGPT bridge drives, from a terminal.
 *
 * Without a session, it follows the newest one still running, waits for one
 * when there is none, and moves to the next once it ends. With one, it
 * follows that session until it ends.
 *
 * It reads, and never acts: list_sessions, read_output and transcript, the
 * bridge's read-only tools, over its loopback endpoint and with its token,
 * read from the file the bridge keeps (never printed, never passed on a
 * command line); and the messages the bridge recorded beside the console.
 * Nothing here writes to the session, its files or the bridge, and Ctrl-C
 * ends only this process.
 */

#ifndef BRIDGE_BRIDGE_WATCH_H
#define BRIDGE_BRIDGE_WATCH_H

#include <common/sp.h>

/**
 * @brief The MCP revision the client speaks.
 */

#define BRIDGE_WATCH_PROTOCOL "2026-07-28"

/**
 * @brief Characters asked for per page of a paged tool.
 */

#define BRIDGE_WATCH_PAGE 200000

/**
 * @brief Gives the bridge's loopback endpoint.
 *
 * @return "http://127.0.0.1:<port>/mcp", the port from SPEAR_BRIDGE_PORT as
 *         it stood when first asked, else 8765.
 */

const char *bridge_watch_default_url(void);

/**
 * @brief The bridge refused, or its answer cannot be used.
 */

SP_EXC_DECLARE(WatchError);

/**
 * @brief A failure that may pass: no answer, a timeout, a server error.
 *
 * A WatchError.
 */

SP_EXC_DECLARE(BridgeUnreachable);

/**
 * @brief Calls one bridge tool in place of the client's own HTTP exchange.
 *
 * @param ctx        The replacement's own state.
 * @param name       The tool.
 * @param arguments  Its arguments dict.
 * @return The tool's decoded answer; NULL with a pending error on failure.
 */

typedef sp_val *(*bridge_watch_call_fn)(void *ctx, const char *name, const sp_val *arguments);

/**
 * @brief The bridge's read-only tools over loopback MCP.
 */

struct client {
	const char *url;
	const char *token;		/**< Never printed, never in an error. */
	bridge_watch_call_fn call;	/**< Replaces the exchange; NULL normally. */
	void *call_ctx;
};

/**
 * @brief Creates a client of one bridge.
 *
 * @param url    The bridge's MCP endpoint.
 * @param token  The bridge's token.
 * @return The client.
 */

struct client *client_new(const char *url, const char *token);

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

sp_val *client_call(struct client *self, const char *name, const sp_val *arguments);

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

sp_val *client_call_base(struct client *self, const char *name, const sp_val *arguments);

/**
 * @brief Reads the bridge's token.
 *
 * SPEAR_BRIDGE_TOKEN when set, else the file <state_dir>/bridge/token.
 *
 * @param state_dir  SPEAR's state directory.
 * @return The token; NULL with a pending error.
 * @exception WatchError when neither holds one.
 */

char *bridge_watch_load_token(const char *state_dir);

/**
 * @brief Picks the most recently started session that has not exited.
 *
 * @param sessions  List of session dicts, as list_sessions gives them.
 * @return The session dict; NULL, with no error, when none is running.
 */

sp_val *bridge_watch_newest_running(const sp_val *sessions);

/**
 * @brief Off a terminal, seconds between two prints of a changed progress
 *        line, and seconds without a finished line before the watcher says
 *        it is alive.
 */

#define FOLLOWER_LIVE_EVERY 10.0
#define FOLLOWER_HEARTBEAT 30.0

/**
 * @brief Reads a monotonic clock, in seconds.
 *
 * @param ctx  The clock's own state.
 * @return The time.
 */

typedef double (*bridge_watch_clock_fn)(void *ctx);

/**
 * @brief Pauses the watcher between two polls.
 *
 * It may leave an error pending (an interrupt): the watch then ends with it.
 *
 * @param ctx      The sleeper's own state.
 * @param seconds  How long.
 */

typedef void (*bridge_watch_sleep_fn)(void *ctx, double seconds);

/**
 * @brief A message sent to the session, waiting to be shown in its place.
 */

struct follower_message {
	sp_val *at;		/**< Console position it was sent at; NULL if unknown. */
	const char *kind;	/**< "prompt", "answer" or "request". */
	const char *text;
};

/**
 * @brief What a follower is built with besides what it requires.
 */

struct follower_opts {
	const sp_val *live;		/**< NULL: whether out is a terminal. */
	bridge_watch_clock_fn clock;	/**< NULL: the monotonic clock. */
	void *clock_ctx;
};

/**
 * @brief One session's console, its messages and its state, printed in order.
 */

struct follower {
	struct client *client;
	bool live;			/**< Redraw the progress line in place. */
	bridge_watch_clock_fn clock;
	void *clock_ctx;
	const char *shown_live;		/**< The progress line on screen; "" if none. */
	const char *live_printed;	/**< The last progress line printed off a terminal. */
	double live_at;			/**< When it was printed. */
	double progress_at;		/**< When the watcher last had something to say. */
	const char *session;
	const char *inputs;		/**< The bridge's record of the messages sent. */
	FILE *out;
	sp_val *cursor;			/**< Console position read up to; NULL before a poll. */
	int64_t tail;
	const char *state;		/**< Last state shown; NULL before the first. */
	int64_t shown_inputs;		/**< Recorded messages already taken. */
	struct sp_set *shown_tasks;
	struct sp_vec *pending;		/**< struct follower_message *, not yet shown. */
	double checked_transcript;	/**< When the audit was last asked for requests. */
};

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
			      const struct follower_opts *opts);

/**
 * @brief Prints text and flushes.
 *
 * @param self  The follower.
 * @param text  What to print, as is.
 */

void follower_write(struct follower *self, const char *text);

/**
 * @brief Prints a line of the watcher's own, never mixed into the progress
 *        line.
 *
 * @param self  The follower.
 * @param text  The notice, without its frame.
 */

void follower_notice(struct follower *self, const char *text);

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

const char *follower_poll(struct follower *self);

/**
 * @brief How a watch runs. Every field is read as given: start from
 *        BRIDGE_WATCH_WATCH_OPTS_DEFAULT.
 */

struct bridge_watch_watch_opts {
	double interval;		/**< Seconds between polls. */
	int64_t tail;			/**< Console characters from before the start; -1: all. */
	bool once;			/**< Print what is there, then stop. */
	FILE *out;			/**< NULL: the standard output. */
	bridge_watch_sleep_fn sleep;	/**< NULL: a real, interruptible sleep. */
	void *sleep_ctx;
	const sp_val *live;		/**< NULL: whether out is a terminal. */
};

#define BRIDGE_WATCH_WATCH_OPTS_DEFAULT { .interval = 1.0, .tail = 4000 }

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
		       const struct bridge_watch_watch_opts *opts);

/**
 * @brief Runs "spear-connect watch".
 *
 * @param argc  Number of arguments, the program name included.
 * @param argv  [SESSION_ID] [--state-dir DIR] [--url URL] [--interval S]
 *              [--tail CHARS] [--once].
 * @return 0; 1 on a watch error; 2 on a usage error; 130 when interrupted.
 */

int bridge_watch_main(int argc, char **argv);

#endif
