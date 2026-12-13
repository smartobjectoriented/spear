/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The operator's terminal: status line, spinners, interrupts and printing.
 *
 * Everything written to the standard output takes the status line back first;
 * the module arranges that itself, so no caller has to remember.
 */

#ifndef CLI_TERMINAL_UI_H
#define CLI_TERMINAL_UI_H

#include <pthread.h>
#include <signal.h>

#include <client/agent/integration/agent_context.h>
#include <common/sp.h>
#include <common/sp_thread.h>

class CancellationSource;
class CliRuntimeObserver;
class Liveness;
class Spinner;
class SpinnerProgress;
class StatusLine;
class TaskResult;
class TerminalUiInterruptible;
class TerminalUiOperatorPrompt;

struct runtime_observer;
struct runtime_observer_activity;

/**
 * @brief Escape sequences of the palette.
 */

#define TERMINAL_UI_C_TOOL "\033[36m"
#define TERMINAL_UI_C_WARN "\033[33m"
#define TERMINAL_UI_C_OK "\033[32m"
#define TERMINAL_UI_C_ERR "\033[31m"
#define TERMINAL_UI_C_RST "\033[0m"
#define TERMINAL_UI_C_DIM "\033[2m"
#define TERMINAL_UI_C_BOLD "\033[1m"
#define TERMINAL_UI_C_ACCENT "\033[38;5;77m"
#define TERMINAL_UI_C_CODE "\033[38;5;114m"

/**
 * @brief Pattern of one colour escape sequence.
 */

#define TERMINAL_UI_ANSI_RE "\\033\\[[0-9;]*m"

/**
 * @brief Pattern of a unified diff hunk header; matched in multiline mode.
 */

#define TERMINAL_UI_DIFF_HUNK_RE "^@@ -\\d+(?:,\\d+)? \\+\\d+(?:,\\d+)? @@"

/**
 * @brief The values the printing functions use when a caller has no reason to choose.
 */

#define TERMINAL_UI_TOOL_RESULT_MAX_LINES 8
#define TERMINAL_UI_WEB_SOURCES_MAX 5
#define TERMINAL_UI_SHOW_DIFF_MAX_LINES 14
#define TERMINAL_UI_RENDER_DIFF_MAX_LINES 60

/**
 * @brief Runs what the module does once, before its first use.
 *
 * Routes the standard output through the status line and reads
 * SPEAR_TURN_LIVENESS and SPEAR_HARNESS_STEP_ALLOWANCE. Every function of the
 * module calls it on first use; a program calls it at start to learn of a bad
 * setting before anything else runs.
 *
 * @return 0, or -1 with a pending error.
 * @exception ValueError when SPEAR_TURN_LIVENESS is not an integer.
 */

int terminal_ui_init(void);

/**
 * @brief A turn made interruptible, between its enter and its exit.
 */

/**
 * @brief Makes Ctrl+C cancel the running turn, and starts its watchdog.
 *
 * The first interrupt asks the turn to stop through its cancellation source,
 * so the harness can keep what the turn did and answer. A second one puts the
 * previous handling of the signal back and raises KeyboardInterrupt, so a turn
 * wedged where nothing polls can still be killed. The watchdog cancels a turn
 * that has gone quiet, since such a turn cannot cancel itself.
 *
 * @param source  Cancellation source of the turn.
 * @return The guard to hand to TerminalUiInterruptible::exit().
 */

TerminalUiInterruptible *
terminal_ui_interruptible_enter(CancellationSource *source);

/** A turn made interruptible: its source, its watchdog and the SIGINT handling it replaced. */

class TerminalUiInterruptible {
public:
	CancellationSource *source;
	Thread *watcher;
	struct sigaction previous;
	bool installed;
	volatile bool restored;
	int pipe[2];
	int outer_fd; /**< Descriptor of an enclosing guard, put back on exit. */

	/**
	 * @brief Stops the watchdog and restores the previous handling of Ctrl+C.
	 *
	 * @param guard  What terminal_ui_interruptible_enter() returned.
	 */

	static void exit(TerminalUiInterruptible *guard);
};

/**
 * @brief What a watchdog decision is about.
 */

enum liveness_watchdog_kind {
	LIVENESS_WATCHDOG_OVERRUN, /**< A harness step ran past its own allowance. */
	LIVENESS_WATCHDOG_SILENT,  /**< Nothing observable happened for too long. */
};

/**
 * @brief A watchdog decision that cancelled the turn.
 */

struct liveness_watchdog_result {
	enum liveness_watchdog_kind kind;
	const char *name;    /**< Overrun: the step. */
	double elapsed;      /**< Overrun: seconds since the step started. */
	const char *task_id; /**< Overrun: the turn that opened the step, or NULL. */
	int64_t threshold;   /**< Silent: the threshold the decision was taken under. */
};

/**
 * @brief Says the watchdog's decision on the console, and in the trace for an overrun.
 *
 * Called outside the lock the decision was taken under: the notice must never
 * be why another thread waits on the liveness state.
 *
 * @param decision  The decision; NULL when the turn keeps going.
 * @return Whether the turn was cancelled.
 */

bool terminal_ui_watchdog_notice(const struct liveness_watchdog_result *decision);

/**
 * @brief Tells the interactive conversation from the pipe protocol.
 *
 * @return True on a terminal at both ends, outside a bridge session.
 */

bool terminal_ui_interactive_chat(void);

/**
 * @brief An input prompt being shown, between its enter and its exit.
 */

class TerminalUiOperatorPrompt {
public:
	const char *prompt; /**< What the line editor must show. */
	bool styled;        /**< The body style is active and must be reset on exit. */

	/**
	 * @brief Prints the operator's heading and styles the input line itself.
	 *
	 * Escape sequences are marked so the line editor does not count them as
	 * visible. The body style stays active through a multiline paste.
	 *
	 * @param legacy_prompt  Prompt of the pipe protocol, used as is outside an
	 *                       interactive conversation.
	 * @return The prompt state; its `prompt` is what to read the line with.
	 */

	static TerminalUiOperatorPrompt *enter(const char *legacy_prompt);

	/**
	 * @brief Restores the terminal's style after the line was read, or was not.
	 *
	 * @param state  What TerminalUiOperatorPrompt::enter() returned.
	 */

	static void exit(TerminalUiOperatorPrompt *state);
};

/**
 * @brief Prints the assistant's heading, once per accepted interactive entry.
 */

void terminal_ui_print_spear_heading(void);

/**
 * @brief Reads one message from the operator, a multiline paste included.
 *
 * @param legacy_prompt  Prompt of the pipe protocol.
 * @return The message, stripped; NULL with a pending error.
 * @exception EOFError when the input ended.
 * @exception KeyboardInterrupt when the operator interrupted the read.
 */

char *terminal_ui_read_user_input(const char *legacy_prompt);

/**
 * @brief Visible length of a text, colour sequences left out.
 *
 * @param s  Text.
 * @return Number of code points.
 */

int64_t terminal_ui_vlen(const char *s);

/**
 * @brief Takes the terminal for a write that must survive the spinner.
 *
 * The spinner repaints its line from another thread and would erase a line
 * being printed. The lock is reentrant.
 */

void terminal_ui_terminal_output_enter(void);

/**
 * @brief Gives the terminal back.
 */

void terminal_ui_terminal_output_exit(void);

/**
 * @brief The one line the harness uses to say what it is doing right now.
 *
 * It is never blanked: the text stays until something replaces it. It is
 * never stacked: a new activity overwrites it, and real output erases it and
 * takes the line.
 */

class StatusLine {
public:
	bool pending;    /**< A status text is on the terminal. */
	bool writing;    /**< The status line itself is writing. */
	sp_val *turn_t0; /**< When the turn started, in seconds; NULL outside a turn. */

	/**
	 * @brief Creates a status line with nothing shown.
	 *
	 * @return The status line.
	 */

	static StatusLine *create();

	/**
	 * @brief Starts the clock every activity of the turn shows.
	 *
	 */

	void begin_turn();

	/**
	 * @brief Stops the turn's clock.
	 *
	 */

	void end_turn();

	/**
	 * @brief Seconds to show for an activity.
	 *
	 * @param fallback  When the activity started, used outside a turn.
	 * @return Seconds since the turn started, or since `fallback`.
	 */

	double elapsed(double fallback) const;

	/**
	 * @brief Replaces the status text.
	 *
	 * @param text  New text, without a newline.
	 */

	void show(const char *text);

	/**
	 * @brief Erases the status text, for output that needs to keep the line.
	 *
	 */

	void clear();
};

/**
 * @brief The status line of the process.
 *
 * @return The status line.
 */

StatusLine *terminal_ui_status(void);

/**
 * @brief Glyphs the spinner cycles through.
 */

#define SPINNER_FRAMES "·✢✳✶✻✶✳✢"

/**
 * @brief What a running spinner keeps to itself.
 */

struct spinner_state;

/**
 * @brief Animated status during a long call: glyph, label, elapsed time, tokens.
 */

class Spinner {
public:
	const char *label;           /**< Shown beside the glyph; may be replaced while it runs. */
	int64_t tokens;              /**< Live counter, updated by the streaming consumer. */
	struct spinner_state *state; /**< Private: the thread, its stop request, the start time. */

	/**
	 * @brief Creates a spinner; nothing is shown before Spinner::enter().
	 *
	 * @param label  Text to show; NULL for "Thinking…".
	 * @return The spinner.
	 */

	static Spinner *create(const char *label);

	/**
	 * @brief Starts the animation in its own thread.
	 *
	 * @return `self`.
	 */

	Spinner *enter();

	/**
	 * @brief Stops the animation and leaves the label standing, static.
	 *
	 * The line holds until the next activity overwrites it or real output takes
	 * it away.
	 *
	 */

	void exit();
};

/**
 * @brief The phases of a long operator command, shown on a spinner.
 *
 * The phase being worked on is the spinner's label; a phase that ends is left
 * behind as a line of its own with how long it took.
 */

class SpinnerProgress {
public:
	Spinner *spinner;
	const char *label; /**< Phase in progress; NULL before the first and after the last. */
	double t0;         /**< When that phase started. */
	int64_t phase;     /**< Its number, from 1. */

	/**
	 * @brief Creates the progress reporter of a spinner.
	 *
	 * @param spinner  Spinner whose label carries the phase.
	 * @return The reporter.
	 */

	static SpinnerProgress *create(Spinner *spinner);

	/**
	 * @brief Reports progress: a new label closes the previous phase and opens one.
	 *
	 * Has the shape of a progress callback, so it can be registered as it stands
	 * with the reporter as its context.
	 *
	 * @param self   A SpinnerProgress.
	 * @param label  Phase being worked on.
	 * @param done   Items done so far, an int; NULL when the phase walks no count.
	 * @param total  Items in all, an int; NULL or 0 when unknown.
	 */

	static void call(void *self, const char *label, sp_val *done, sp_val *total);

	/**
	 * @brief Closes the last phase.
	 *
	 */

	void finish();
};

/**
 * @brief A named step of the harness's own work, in flight.
 */

struct liveness_step {
	const char *name;
	double deadline;                /**< Monotonic time its allowance ends at. */
	const char *task_id;            /**< Turn that opened it; NULL when it gave none. */
	double started;                 /**< Monotonic time it started at. */
	struct liveness_step *previous; /**< Step it nests in, restored when it closes. */
};

/**
 * @brief When the turn last did something observable.
 *
 * The turn's time budget is cooperative and a turn suspended in a read that
 * never returns consults no clock, so the watchdog needs a heartbeat that
 * does not depend on the turn: tokens arriving, a result printed, a notice.
 * The spinner is not one: it animates whether or not the provider answers.
 */

class Liveness {
public:
	double at;                  /**< Monotonic time of the last sign of life. */
	double until;               /**< A command under its own timeout is alive until then. */
	double step_allowance;      /**< Seconds a harness step may take by default. */
	struct liveness_step *step; /**< Private: the step in flight, or NULL. */
	pthread_mutex_t step_lock;  /**< Private: guards `step` and the closing heartbeat. */

	/**
	 * @brief Creates a liveness clock that starts now, with a 120 s step allowance.
	 *
	 * @return The clock.
	 */

	static Liveness *create();

	/**
	 * @brief Records a sign of life.
	 *
	 */

	void touch();

	/**
	 * @brief Declares the turn alive for the duration of a command's own timeout.
	 *
	 * A long build is silent while it compiles, and the sandbox, not the
	 * watchdog, ends it if it overruns.
	 *
	 * @param seconds  The command's timeout.
	 */

	void bounded_enter(double seconds);

	/**
	 * @brief Ends the bound and records a sign of life, as one act.
	 *
	 * @param self  Clock.
	 */

	static void bounded_exit(Liveness *self);

	/**
	 * @brief Opens a named harness step, judged by its own allowance.
	 *
	 * Unlike a command, which the sandbox ends, an overrunning step is the
	 * watchdog's to end, and its name is what the watchdog says. Steps nest.
	 *
	 * @param self     Clock.
	 * @param name     Name of the step.
	 * @param seconds  Its allowance, a number; NULL for the clock's default.
	 * @param task_id  Turn the step belongs to, or NULL.
	 * @return The step, to hand to Liveness::harness_step_exit(); NULL with a pending error.
	 * @exception ValueError when the allowance is not finite and positive.
	 */

	static struct liveness_step *harness_step_enter(Liveness *self, const char *name,
							sp_val *seconds, const char *task_id);

	/**
	 * @brief Closes a step: restores the one it nested in and records a sign of life.
	 *
	 * @param self  Clock.
	 * @param step  What Liveness::harness_step_enter() returned.
	 */

	static void harness_step_exit(Liveness *self, struct liveness_step *step);

	/**
	 * @brief Reports the harness step that is past its own deadline.
	 *
	 * @param self  Clock.
	 * @param now   Monotonic time to judge at, a float; NULL for the current time.
	 * @return The overrun, or NULL when there is none.
	 */

	static struct liveness_overrun_result *overrun(Liveness *self, sp_val *now);

	/**
	 * @brief Takes one watchdog decision and requests the cancellation it calls for.
	 *
	 * Decision and request are one critical section, so a step closing between
	 * the two cannot leave the turn cancelled by an allowance that no longer
	 * exists.
	 *
	 * @param self       Clock.
	 * @param source     Cancellation source of the turn.
	 * @param threshold  Seconds of silence the turn is allowed.
	 * @param now        Monotonic time to judge at, a float; NULL for the current time.
	 * @return The decision that cancelled the turn; NULL when the turn keeps going
	 *         or was already cancelled.
	 */

	static struct liveness_watchdog_result *watchdog(Liveness *self,
							 CancellationSource *source,
							 int64_t threshold, sp_val *now);

	/**
	 * @brief How long the turn has shown no sign of life.
	 *
	 * A harness step within its deadline, like a command within its timeout,
	 * counts as life.
	 *
	 * @param self  Clock.
	 * @param now   Monotonic time to judge at, a float; NULL for the current time.
	 * @return Seconds of silence, 0 when the turn is alive.
	 */

	static double silent_for(Liveness *self, sp_val *now);
};

/**
 * @brief A harness step past its own deadline.
 */

struct liveness_overrun_result {
	const char *name;    /**< The step. */
	double seconds;      /**< How long it has run. */
	const char *task_id; /**< Turn that opened it, or NULL. */
};

/**
 * @brief The liveness clock of the process.
 *
 * @return The clock, its step allowance set from SPEAR_HARNESS_STEP_ALLOWANCE.
 */

Liveness *terminal_ui_liveness(void);

/**
 * @brief How long a turn may show no sign of life before it is cancelled.
 *
 * @return Seconds, from SPEAR_TURN_LIVENESS; 900 when unset.
 */

int64_t terminal_ui_turn_liveness_seconds(void);

/**
 * @brief Writes the trace notice of a harness step that overran its allowance.
 *
 * @param name     Name of the step.
 * @param elapsed  Seconds it ran.
 * @param task_id  Turn it interrupted; NULL for "unknown".
 */

void terminal_ui_trace_harness_overrun(const char *name, double elapsed, const char *task_id);

/**
 * @brief Renders the runtime's activity on the terminal.
 *
 * Keeps terminal rendering outside the provider-neutral runtime.
 */

/** The observer, its runtime interface bound to itself. */

class CliRuntimeObserver {
public:
	struct runtime_observer iface;

	/**
	 * @brief Creates the observer.
	 *
	 * @return The observer.
	 */

	static CliRuntimeObserver *create();

	/**
	 * @brief Ends the activity's spinner.
	 *
	 * @param activity  What cli_runtime_observer_model_activity() returned.
	 */

	void model_activity_end(struct runtime_observer_activity *activity);

	/**
	 * @brief Prints text the model produced between two tool rounds.
	 *
	 * @param text  The text.
	 */

	void intermediate_text(const char *text);

	/**
	 * @brief Prints the line of one runtime notice; unknown kinds print nothing.
	 *
	 * @param kind      Kind of the notice.
	 * @param metadata  Its details, a dict.
	 */

	void notice(const char *kind, const sp_val *metadata);
};

/**
 * @brief Shows a spinner for a model call.
 *
 * The activity's tick counts one token on the spinner and records a sign of
 * life.
 *
 * @param self   Observer.
 * @param label  What the model is doing.
 * @return The activity, to close with CliRuntimeObserver::model_activity_end().
 */

struct runtime_observer_activity *
cli_runtime_observer_model_activity(CliRuntimeObserver *self, const char *label);

/**
 * @brief The observer in the form the runtime takes one.
 *
 * @param self  Observer.
 * @return The runtime's observer interface, bound to `self`.
 */

struct runtime_observer *
cli_runtime_observer_as_runtime_observer(CliRuntimeObserver *self);

/**
 * @brief Light markdown rendering for the terminal.
 *
 * Bold, coloured inline code, bold headers, code blocks with a side bar.
 *
 * @param text  Markdown.
 * @return The text with escape sequences.
 */

char *terminal_ui_render_md(const char *text);

/**
 * @brief The tool calls a turn made, whatever state its result is in.
 *
 * @param task_result  Result of the turn; may be NULL or hold no agent result.
 * @return The log; empty when there is none.
 */

const Strv *terminal_ui_runtime_tool_log(const TaskResult *task_result);

/**
 * @brief Prints the assistant's prose.
 *
 * Under the interactive heading as is; with the bullet of the pipe protocol
 * otherwise.
 *
 * @param text  The reply.
 */

void terminal_ui_print_assistant(const char *text);

/**
 * @brief Prints the header of one call of a run of tool calls.
 *
 * A run reads as one block: a line per call, nothing between them.
 *
 * @param name   Tool label.
 * @param arg    What it was called with.
 * @param color  Colour of the bullet; NULL for TERMINAL_UI_C_OK.
 */

void terminal_ui_tool_step(const char *name, const char *arg, const char *color);

/**
 * @brief Prints what a call of a run came to, when that is worth a line.
 *
 * @param text  The result; NULL or "" for a success, which prints nothing.
 */

void terminal_ui_tool_step_result(const char *text);

/**
 * @brief Ends the run of tool calls with a blank line, if one is open.
 */

void terminal_ui_close_tool_block(void);

/**
 * @brief Prints a tool-use header.
 *
 * @param name   Tool label.
 * @param arg    What it was called with; cut to 90 visible characters.
 * @param color  Colour of the bullet; NULL for TERMINAL_UI_C_OK.
 */

void terminal_ui_tool_use(const char *name, const char *arg, const char *color);

/**
 * @brief Prints a tool result indented under its header, truncated.
 *
 * @param text       The result; NULL or blank prints "(empty)".
 * @param max_lines  Lines to show; TERMINAL_UI_TOOL_RESULT_MAX_LINES usually.
 */

void terminal_ui_tool_result(const char *text, int64_t max_lines);

/**
 * @brief Lists web sources: a title and a URL per result.
 *
 * @param result       Text of the web search, in its numbered layout.
 * @param max_sources  Sources to show; TERMINAL_UI_WEB_SOURCES_MAX usually.
 */

void terminal_ui_show_web_sources(const char *result, int64_t max_sources);

/**
 * @brief Prints the lines that changed between two texts.
 *
 * Two identical texts are reported as such rather than drawn as a change.
 *
 * @param old_text   Text before.
 * @param new_text   Text after.
 * @param max_lines  Changed lines to show; TERMINAL_UI_SHOW_DIFF_MAX_LINES usually.
 */

void terminal_ui_show_diff(const char *old_text, const char *new_text, int64_t max_lines);

/**
 * @brief Tells whether a text is a unified diff.
 *
 * @param text  Text; may be NULL.
 * @return True with a hunk header, or with both file headers.
 */

bool terminal_ui_looks_like_diff(const char *text);

/**
 * @brief Prints a unified diff in colours.
 *
 * @param diff_text  The diff.
 * @param max_lines  Lines to show; TERMINAL_UI_RENDER_DIFF_MAX_LINES usually.
 */

void terminal_ui_render_diff(const char *diff_text, int64_t max_lines);

#endif
