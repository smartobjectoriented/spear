/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * read_file, search_files, patch, write_file and terminal: Hermes' behaviour.
 *
 * A function-by-function port of Hermes Agent's file and terminal tools
 * (tools/file_tools, tools/file_operations, tools/terminal_tool at 0cbc6e37,
 * MIT, Copyright (c) 2025 Nous Research; see THIRD_PARTY_NOTICES.md): the
 * same constants, the same result fields, the same messages, in the same
 * order of checks. The pure helpers live under agent/hermes.
 *
 * Deviations, each because SPEAR's architecture differs:
 *
 * - File I/O is done in-process. Hermes routes it through its terminal
 *   backend; SPEAR's command boundary must not see harness reads as model
 *   commands.
 * - Paths arrive already resolved and authorised by SPEAR's workspace policy,
 *   which replaces Hermes' sensitive-path and approval checks.
 * - Structured-document extraction, images, LSP diagnostics, shell linters,
 *   V4A multi-file patches and secret redaction of read output are not
 *   carried.
 * - The terminal keeps its session state in the turn's state instead of a
 *   snapshot file, because every SPEAR command runs in a fresh sandbox.
 *
 * Each tool returns the JSON string the model reads. What Hermes keeps per
 * task lives in a dict the caller owns, one per turn: see tools_new_state().
 */

#ifndef AGENT_TOOLS_H
#define AGENT_TOOLS_H

#include <common/sp.h>

#include <client/agent/hermes/file_helpers.h>

class CommandOutcome;

/** @brief Most lines one read returns. */

#define TOOLS_MAX_LINES 2000

/** @brief Characters of a line kept before it is cut. */

#define TOOLS_MAX_LINE_LENGTH 2000

/** @brief Characters of terminal output kept, head and tail together. */

#define TOOLS_MAX_OUTPUT_CHARS 50000

/** @brief Lines read when the call gives no limit. */

#define TOOLS_DEFAULT_READ_LIMIT 500

/** @brief Character budget of one read. */

#define TOOLS_MAX_READ_CHARS 100000

/** @brief File size above which a wide read is told to narrow down. */

#define TOOLS_LARGE_FILE_HINT_BYTES 512000

/** @brief Results returned when a search gives no limit. */

#define TOOLS_SEARCH_DEFAULT_LIMIT 50

/** @brief Seconds one ripgrep run may take. */

#define TOOLS_SEARCH_TIMEOUT 60

/** @brief The status a read answers when the file did not change. */

#define TOOLS_UNCHANGED_MESSAGE FILE_HELPERS_READ_DEDUP_STATUS_MESSAGE

/** @brief Key under which a turn's file state lives in the tool cache. */

#define TOOLS_FILE_STATE "agent.tools.FILE_STATE"

/**
 * @brief Cap on an error body that reaches the model, in code points.
 *
 * Static messages are far shorter; this trims runaway interpolated text.
 */

#define TOOLS_MAX_TOOL_ERROR_CHARS 2048

/** @brief What follows an error body cut at the cap. */

#define TOOLS_TOOL_ERROR_TRUNCATION_MARKER "… [truncated]"

/** @brief Seconds a terminal call gets when it names no timeout. */

#define TOOLS_TERMINAL_DEFAULT_TIMEOUT 180

/** @brief Longest timeout a foreground terminal call may ask for. */

#define TOOLS_TERMINAL_MAX_TIMEOUT 600

/**
 * @brief Separator the session script prints around its state header.
 *
 * It opens and closes the header (exit code, output size, cwd, exports), and
 * stands between the head and the tail of an output cut in its middle.
 */

#define TOOLS_MARK "\x1e" "SPEAR_SESSION" "\x1e"

/**
 * @brief Performs an authorised write of a file's whole content.
 *
 * @param ctx      Context given with the callback.
 * @param content  Content to write.
 * @return NULL on success, else the reason. NULL is also returned with an
 *         error pending.
 */

typedef const char *(*tools_write_fn)(void *ctx, const char *content);

/**
 * @brief Optional arguments of tools_search().
 *
 * limit, offset and context take any value: an int is used as is, a value
 * that converts to an int is converted, anything else gives the default.
 */

struct tools_search_opts {
	const char *target;      /**< "content"/"grep" or "files"/"find"; NULL = "content". */
	const char *file_glob;   /**< Glob the files must match; NULL = none. */
	const sp_val *limit;     /**< NULL = TOOLS_SEARCH_DEFAULT_LIMIT. */
	const sp_val *offset;    /**< Results skipped; NULL = 0. */
	const char *output_mode; /**< "content", "files_only" or "count"; NULL = "content". */
	const sp_val *context;   /**< Lines around each match; NULL = 0. */
};

/**
 * @brief What a session script's output carries, once parsed.
 */

struct tools_parse_session_result {
	int64_t code;        /**< Exit code of the command. */
	int64_t size;        /**< Size of its whole output, in bytes. */
	const char *cwd;     /**< Directory it finished in; "" when it left none. */
	const char *exports; /**< `declare -x` lines to carry over, joined by "\n". */
	const char *output;  /**< Its output, with the truncation notice when cut. */
};

/**
 * @brief Cuts an error text at the cap and marks the cut.
 *
 * @param text  Error text.
 * @return text itself when it fits, else its first
 *         TOOLS_MAX_TOOL_ERROR_CHARS code points and the marker.
 */

const char *tools_bound_error_text(const char *text);

/**
 * @brief Trims an oversized "error" field of a JSON tool result.
 *
 * Anything else passes through unchanged: a short result, one that is not a
 * JSON object, one whose error is not an oversized string.
 *
 * @param result  What a tool returned.
 * @return result itself, or the object serialised again with its error cut.
 */

const char *tools_bound_json_error_result(const char *result);

/**
 * @brief The JSON a failed tool call answers: {"error": message, ...}.
 *
 * @param message  Error text, cut at the cap.
 * @param extra    Dict of further fields added after "error"; NULL for none.
 * @return The JSON text.
 */

char *tools_tool_error(const char *message, const sp_val *extra);

/**
 * @brief A fresh tool state for one turn.
 *
 * A dict with: "last_key" (the last read or search, None at first),
 * "consecutive" (how many times in a row), "read_history", "dedup" and
 * "dedup_hits" (keyed by path, offset and limit), "read_timestamps" and
 * "file_state" (keyed by resolved path), "patch_failures" (failure count
 * per resolved path). dispatch_terminal() adds "terminal", the shell
 * session: {"cwd", "env", "last"}.
 *
 * @return The state.
 */

sp_val *tools_new_state(void);

/**
 * @brief Forgets which reads were already served: after a compaction they
 *        are new again.
 *
 * @param state  The turn's tool state.
 */

void tools_reset_dedup(sp_val *state);

/**
 * @brief Forgets the served reads of one file: a write makes them stale.
 *
 * @param state     The turn's tool state.
 * @param resolved  Absolute path of the file.
 */

void tools_invalidate_path(sp_val *state, const char *resolved);

/**
 * @brief The read_file tool: a numbered window of a text file.
 *
 * offset and limit take any value: an int is used as is, a value that
 * converts to an int is converted, anything else gives the default. offset
 * is at least 1, limit between 1 and TOOLS_MAX_LINES.
 *
 * @param state      The turn's tool state.
 * @param display    Path as the model gave it, used in messages.
 * @param resolved   Absolute path the host resolved it to.
 * @param offset     First line, from 1; NULL = 1.
 * @param limit      Number of lines; NULL = TOOLS_DEFAULT_READ_LIMIT.
 * @param collation  Locale the coding environment's commands run under,
 *                   which orders the suggestions for a missing file; NULL
 *                   keeps this process's environment.
 * @return The JSON the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

char *tools_read_file(sp_val *state, const char *display, const char *resolved,
		      const sp_val *offset, const sp_val *limit, const char *collation);

/**
 * @brief The search_files tool: ripgrep for content or for file names.
 *
 * ripgrep runs from cwd with path_arg as the model gave it, so results name
 * files the way Hermes' do ("./build/...").
 *
 * @param state     The turn's tool state.
 * @param cwd       Directory ripgrep runs from (the workspace root).
 * @param path_arg  Path to search, as the model gave it.
 * @param resolved  Absolute path the host resolved it to.
 * @param pattern   Regular expression, or file name glob when the target
 *                  is "files".
 * @param opts      Optional arguments; NULL = defaults.
 * @return The JSON the model reads, followed by a hint when results were
 *         truncated; NULL with a pending error.
 * @exception OSError when the directory of a missing path cannot be listed.
 */

char *tools_search(sp_val *state, const char *cwd, const char *path_arg, const char *resolved,
		   const char *pattern, const struct tools_search_opts *opts);

/**
 * @brief Syntax-checks a file after an edit, with the in-process linters.
 *
 * When the file was already broken, only the errors the edit introduced are
 * reported.
 *
 * @param path  Path of the file; its extension picks the linter.
 * @param pre   Content before the edit; NULL for a new file.
 * @param post  Content after the edit.
 * @return A dict: "status" ("ok", "error" or "skipped") with "output"
 *         and/or "message".
 */

sp_val *tools_lint_delta(const char *path, const char *pre, const char *post);

/**
 * @brief A unified diff between two versions of a file.
 *
 * @param before  Content before.
 * @param after   Content after.
 * @param label   Path named in the headers, as "a/<label>" and "b/<label>".
 * @return The diff; "" when the versions are equal.
 */

char *tools_unified_diff(const char *before, const char *after, const char *label);

/**
 * @brief The patch tool in replace mode: swaps old_string for new_string.
 *
 * The diff labels and the messages name the resolved file, whatever form the
 * model wrote; only the repeated-failure hint quotes the path as given.
 *
 * @param state        The turn's tool state.
 * @param display      Path as the model gave it.
 * @param resolved     Absolute path the host resolved it to.
 * @param old_string   Text to find; NULL when the call gave none.
 * @param new_string   Replacement; NULL when the call gave none.
 * @param replace_all  Replace every occurrence instead of requiring one.
 * @param write        Performs the authorised write of the new content.
 * @param ctx          Context of write.
 * @param changed      Receives whether the file changed.
 * @return The JSON the model reads; NULL with a pending error.
 * @exception OSError when the file exists but cannot be read.
 */

char *tools_patch(sp_val *state, const char *display, const char *resolved,
		  const char *old_string, const char *new_string, bool replace_all,
		  tools_write_fn write, void *ctx, bool *changed);

/**
 * @brief The write_file tool: replaces a file's whole content.
 *
 * Refuses read_file display text, content that cannot be encoded and
 * structured data that does not parse, before anything is written.
 *
 * @param state     The turn's tool state.
 * @param display   Path as the model gave it.
 * @param resolved  Absolute path the host resolved it to.
 * @param content   New content; NULL when the call gave no string.
 * @param write     Creates the parent directories and writes.
 * @param ctx       Context of write.
 * @param written   Receives whether the file was written.
 * @return The JSON the model reads; NULL with a pending error.
 */

char *tools_write_file(sp_val *state, const char *display, const char *resolved,
		       const char *content, tools_write_fn write, void *ctx, bool *written);

/**
 * @brief The JSON a terminal call returns, from its output-shaping steps.
 *
 * The head/tail cut is made inside the session script; this applies the
 * rest in Hermes' order: ANSI strip, strip, exit-code interpretation, then a
 * failure or masked-success hint.
 *
 * @param command      Command as the model wrote it.
 * @param output       What it printed; NULL reads as "".
 * @param exit_code    An int value, or NULL when there is none.
 * @param error        Error reported instead of an interpretation, or NULL.
 * @param cwd_changed  Directory the session moved to, or NULL.
 * @return The JSON text.
 */

char *tools_terminal_result(const char *command, const char *output, const sp_val *exit_code,
			    const char *error, const char *cwd_changed);

/**
 * @brief The timeout of a terminal call, in seconds.
 *
 * @param value  The call's "timeout" argument, of any kind; None, "" and a
 *               value that is not a number give the default.
 * @return An int of at least 1; NULL when it exceeds
 *         TOOLS_TERMINAL_MAX_TIMEOUT.
 */

sp_val *tools_terminal_timeout(const sp_val *value);

/**
 * @brief Refuses a workdir that does not look like a path.
 *
 * An allowlist of characters, so no shell metacharacter reaches the `cd`
 * even before it is quoted.
 *
 * @param workdir  Directory the call asked to run in.
 * @return NULL when acceptable, else the refusal naming the character.
 */

char *tools_workdir_refusal(const char *workdir);

/**
 * @brief The terminal's answer to a call refused before it runs.
 *
 * @param error  The refusal.
 * @return The JSON text, with exit code -1 and status "blocked".
 */

char *tools_terminal_blocked(const char *error);

/**
 * @brief Quotes a directory for `cd`, with `~` and `~/...` still expanded.
 *
 * @param cwd  Directory as recorded or as given.
 * @return The shell word.
 */

const char *tools_quote_cwd_for_cd(const char *cwd);

/**
 * @brief A directory, or its nearest ancestor that can be entered.
 *
 * Where the shell starts: the directory the last command finished in, or
 * above it once that directory has been deleted. A relative workdir is
 * resolved from here.
 *
 * @param path  Absolute directory.
 * @return path, an ancestor of it, or the temporary directory when none
 *         can be entered.
 */

const char *tools_usable_dir(const char *path);

/**
 * @brief The sandboxed script that runs a command in the carried-over session.
 *
 * The command runs in an inner shell under `timeout`, so a timeout keeps the
 * partial output. The script prints the state header between two
 * TOOLS_MARK lines before the output, so the sandbox's own output cap can
 * never cut the state off.
 *
 * @param command  Command as the model wrote it.
 * @param cwd      What the command's `cd` enters, as given; NULL = ".".
 * @param exports  `declare -x` lines of the previous command; "" for none.
 * @param timeout  Seconds the command may run.
 * @param start    Where the shell starts, which a relative cwd is resolved
 *                 from; NULL to stay where the sandbox starts.
 * @return The script.
 */

char *tools_session_script(const char *command, const char *cwd, const char *exports,
			   int64_t timeout, const char *start);

/**
 * @brief Reads back what a session script printed.
 *
 * @param text  Output of the script; NULL reads as "".
 * @return The parsed session; NULL when the output does not carry a
 *         complete state header.
 */

struct tools_parse_session_result *tools_parse_session(const char *text);

/**
 * @brief Turns a command's outcome into the terminal tool's answer.
 *
 * The session keeps two directories: "cwd", the one later commands enter,
 * and "last", the one the last command finished in. A command given a
 * workdir moves only "last": the override is for that command alone.
 *
 * @param command    Command as the model wrote it.
 * @param outcome    What the host's sandbox reported.
 * @param session    The shell session dict of the tool state, updated.
 * @param root       Workspace root.
 * @param timeout    Seconds the command was given.
 * @param workdir    The call's workdir, or NULL.
 * @param exit_code  Receives the exit code reported to the model.
 * @param timed_out  Receives whether the command timed out.
 * @return The JSON the model reads.
 */

char *tools_terminal_from_outcome(const char *command, const CommandOutcome *outcome,
				  sp_val *session, const char *root, int64_t timeout,
				  const char *workdir, int64_t *exit_code, bool *timed_out);

/**
 * @brief The workspace lines of the system prompt, from git.
 *
 * Root, branch and upstream, linked worktree, status counts and the last
 * three commits, as a snapshot taken when the session starts.
 *
 * @param cwd  Directory of the session.
 * @return The block; "" outside a git work tree.
 */

char *tools_workspace_block(const char *cwd);

#endif
