/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The operator's terminal: status line, spinners, interrupts and printing.
 *
 * The standard output is replaced by a stream that takes the status line back
 * before anything else reaches the terminal, so no caller has to remember to.
 */

#include <client/cli/terminal_ui.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

#include <common/sp_difflib.h>
#include <common/sp_re.h>
#include <common/sp_term.h>
#include <common/sp_thread.h>
#include <common/sp_time.h>

#include <client/agent/integration/agent_context.h>
#include <client/cli/chat_settings.h>
#include <client/runtime/cancellation.h>
#include <client/state/tracing.h>
#include <client/task/task_controller.h>

#define C_TOOL TERMINAL_UI_C_TOOL
#define C_WARN TERMINAL_UI_C_WARN
#define C_OK TERMINAL_UI_C_OK
#define C_ERR TERMINAL_UI_C_ERR
#define C_RST TERMINAL_UI_C_RST
#define C_DIM TERMINAL_UI_C_DIM
#define C_BOLD TERMINAL_UI_C_BOLD
#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_CODE TERMINAL_UI_C_CODE

/* Every terminal write that must survive the spinner's repaint takes it. */

static pthread_mutex_t terminal_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

static struct status_line status_global;
static struct liveness *liveness_global;
static int64_t turn_liveness_seconds = 900;
static char *turn_liveness_error;
static pthread_once_t init_once = PTHREAD_ONCE_INIT;
static int real_stdout_fd = 1;

/**
 * @brief Writes bytes on the terminal's descriptor, all of them.
 *
 * @param buf   Bytes.
 * @param size  How many.
 */

static void raw_write(const char *buf, size_t size)
{
	while (size) {
		ssize_t n = write(real_stdout_fd, buf, size);

		if (n < 0) {
			if (errno == EINTR)
				continue;

			return;
		}

		buf += n;
		size -= (size_t)n;
	}
}

/**
 * @brief Write function of the standard output: takes the status line back first.
 *
 * Runs with the stream's own lock held, which is the lock the status line's
 * flags are changed under; taking the terminal lock here could deadlock
 * against a spinner repainting.
 *
 * @param cookie  Unused.
 * @param buf     Bytes to write.
 * @param size    How many.
 * @return size.
 */

static ssize_t status_aware_write(void *cookie, const char *buf, size_t size)
{
	if (size && !status_global.writing && status_global.pending) {
		raw_write("\r\033[K", 4);
		status_global.pending = false;
	}

	raw_write(buf, size);

	return (ssize_t)size;
}

/**
 * @brief Parses a step allowance: a finite, positive number.
 *
 * An infinite allowance would never overrun, the very hang the step exists
 * to end.
 *
 * @param seconds  A number, or a string to read one from; may be NULL.
 * @param value    Receives the number when it is acceptable; may be NULL.
 * @return Whether it is acceptable.
 */

static bool finite_positive(const sp_val *seconds, double *value)
{
	double v;

	if (spv_is_number(seconds) && !spv_is_bool(seconds)) {
		v = spv_as_float(seconds, 0);
	} else if (spv_is_bool(seconds)) {
		v = spv_truthy(seconds) ? 1.0 : 0.0;
	} else if (spv_is_str(seconds)) {
		if (!sp_parse_float(spv_as_str(seconds), &v))
			return false;
	} else {
		return false;
	}

	if (!isfinite(v) || v <= 0)
		return false;

	if (value)
		*value = v;

	return true;
}

/**
 * @brief Does the module's one-time set-up.
 *
 * Replaces the standard output by the stream that knows of the status line,
 * creates the liveness clock and reads the two settings.
 */

static void init_once_fn(void)
{
	cookie_io_functions_t io = { .write = status_aware_write };
	const char *liveness = getenv("SPEAR_TURN_LIVENESS");
	const char *allowance = getenv("SPEAR_HARNESS_STEP_ALLOWANCE");
	FILE *stream;
	double value;
	int64_t n;

	fflush(stdout);
	stream = fopencookie(NULL, "w", io);

	if (stream) {
		setvbuf(stream, NULL, isatty(real_stdout_fd) ? _IOLBF : _IOFBF, BUFSIZ);
		stdout = stream;
	}

	liveness_global = liveness_new();

	if (!liveness)
		liveness = "900";

	if (sp_parse_int(liveness, &n))
		turn_liveness_seconds = n;
	else
		turn_liveness_error = strdup(liveness);

	if (!allowance)
		allowance = "300";

	liveness_global->step_allowance = finite_positive(spv_str(allowance), &value) ? value : 300.0;
}

/**
 * @brief Runs the one-time set-up if it has not run yet.
 */

static void ensure_init(void)
{
	pthread_once(&init_once, init_once_fn);
}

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

int terminal_ui_init(void)
{
	ensure_init();

	if (turn_liveness_error) {
		sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
			 sp_repr(turn_liveness_error));

		return -1;
	}

	return 0;
}

static void say_flush(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Prints a line through the status-aware output and flushes it.
 *
 * @param fmt  printf format of the line, without its newline.
 */

static void say_flush(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fputc('\n', stdout);
	fflush(stdout);
}

static void say(const char *fmt, ...) SP_PRINTF(1, 2);

/**
 * @brief Prints a line through the status-aware output.
 *
 * @param fmt  printf format of the line, without its newline.
 */

static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fputc('\n', stdout);
}

/** A turn made interruptible: its source, its watchdog and the SIGINT handling it replaced. */

struct terminal_ui_interruptible {
	struct cancellation_source *source;
	struct sp_thread *watcher;
	struct sigaction previous;
	bool installed;
	volatile bool restored;
	int pipe[2];
	int outer_fd; /**< Descriptor of an enclosing guard, put back on exit. */
};

/* Write end of the pipe the SIGINT handler signals through; -1 when none. */

static volatile sig_atomic_t interrupt_fd = -1;

/**
 * @brief SIGINT handler of a turn: hands the interrupt to the watchdog thread.
 *
 * @param signum  SIGINT.
 */

static void on_interrupt_signal(int signum)
{
	int saved = errno;
	char byte = 'i';

	if (interrupt_fd >= 0 && write(interrupt_fd, &byte, 1) < 0) {
		/* Nothing can be done inside a signal handler. */
	}

	errno = saved;
}

/**
 * @brief Acts on one interrupt of the operator.
 *
 * The first asks the turn to stop. Once the turn is already stopping, the
 * previous handling of SIGINT is put back and the signal delivered to it, so
 * a turn that never polls can still be killed.
 *
 * @param guard  The turn's guard.
 */

static void handle_interrupt(struct terminal_ui_interruptible *guard)
{
	bool first = cancellation_source_cancel(guard->source, "interrupted by the operator",
						CANCELLATION_SCOPE_TASK);

	if (sp_err())
		sp_err_clear();

	if (first) {
		say_flush("\n" C_DIM "⏺ stopping this turn — ctrl+c again to force" C_RST);

		return;
	}

	if (guard->installed && !guard->restored) {
		guard->restored = true;
		sigaction(SIGINT, &guard->previous, NULL);
	}

	kill(getpid(), SIGINT);
}

/**
 * @brief Body of the watchdog thread: cancels a turn that has gone quiet.
 *
 * One poll is one liveness_watchdog() decision, every five seconds. The same
 * thread serves the operator's interrupts, which it keeps doing after the
 * watchdog has cancelled the turn.
 *
 * @param ctx  The turn's guard.
 */

static void watchdog_thread(void *ctx)
{
	struct terminal_ui_interruptible *guard = static_cast<struct terminal_ui_interruptible*>(ctx);
	bool watching = true;
	double next = sp_time_monotonic() + 5;

	for (;;) {
		struct pollfd pfd = { .fd = guard->pipe[0], .events = POLLIN };
		double left = next - sp_time_monotonic();
		int ms = left > 0 ? (int)(left * 1000) + 1 : 0;
		int rc = poll(&pfd, 1, watching ? ms : -1);
		char byte;

		if (rc < 0 && errno != EINTR)
			return;

		if (rc > 0) {
			if (read(guard->pipe[0], &byte, 1) != 1 || byte == 's')
				return;

			handle_interrupt(guard);
			continue;
		}

		if (!watching || sp_time_monotonic() < next)
			continue;

		next = sp_time_monotonic() + 5;

		if (terminal_ui_watchdog_notice(liveness_watchdog(terminal_ui_liveness(),
								  guard->source,
								  terminal_ui_turn_liveness_seconds(),
								  NULL)))
			watching = false;
	}
}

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
 * @return The guard to hand to terminal_ui_interruptible_exit().
 */

struct terminal_ui_interruptible *
terminal_ui_interruptible_enter(struct cancellation_source *source)
{
	struct terminal_ui_interruptible *guard = SP_NEW(struct terminal_ui_interruptible);
	struct sigaction action;

	ensure_init();
	guard->source = source;
	guard->outer_fd = interrupt_fd;

	if (pipe2(guard->pipe, O_CLOEXEC) < 0) {
		guard->pipe[0] = -1;
		guard->pipe[1] = -1;
	}

	liveness_touch(terminal_ui_liveness());

	if (guard->pipe[0] >= 0) {
		guard->watcher = sp_thread_spawn(watchdog_thread, guard, NULL, true);

		if (!guard->watcher)
			sp_err_clear();
	}

	/* Signal handling belongs to the main thread; elsewhere it is left alone. */

	if (syscall(SYS_gettid) != getpid() || guard->pipe[1] < 0)
		return guard;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_interrupt_signal;
	sigemptyset(&action.sa_mask);
	interrupt_fd = guard->pipe[1];

	if (sigaction(SIGINT, &action, &guard->previous) == 0)
		guard->installed = true;
	else
		interrupt_fd = guard->outer_fd;

	return guard;
}

/**
 * @brief Stops the watchdog and restores the previous handling of Ctrl+C.
 *
 * @param guard  What terminal_ui_interruptible_enter() returned.
 */

void terminal_ui_interruptible_exit(struct terminal_ui_interruptible *guard)
{
	char byte = 's';

	if (!guard)
		return;

	if (guard->installed && !guard->restored) {
		guard->restored = true;
		sigaction(SIGINT, &guard->previous, NULL);
	}

	if (guard->installed)
		interrupt_fd = guard->outer_fd;

	if (guard->pipe[1] < 0)
		return;

	if (write(guard->pipe[1], &byte, 1) < 0) {
		/* The watcher then stops with the process. */
	}

	if (guard->watcher && !sp_thread_join_timeout(guard->watcher, 1.0))
		return;

	close(guard->pipe[0]);
	close(guard->pipe[1]);
}

/**
 * @brief Says the watchdog's decision on the console, and in the trace for an overrun.
 *
 * Called outside the lock the decision was taken under: the notice must never
 * be why another thread waits on the liveness state.
 *
 * @param decision  The decision; NULL when the turn keeps going.
 * @return Whether the turn was cancelled.
 */

bool terminal_ui_watchdog_notice(const struct liveness_watchdog_result *decision)
{
	if (!decision)
		return false;

	if (decision->kind == LIVENESS_WATCHDOG_OVERRUN) {
		say_flush("\n" C_DIM "⏺ the harness's %s has run for %lld"
			  "s — stopping this turn" C_RST,
			  decision->name, (long long)decision->elapsed);
		terminal_ui_trace_harness_overrun(decision->name, decision->elapsed,
						  sp_empty(decision->task_id) ? "unknown"
									      : decision->task_id);

		return true;
	}

	/* The threshold the decision was taken under, not the current setting. */

	say_flush("\n" C_DIM "⏺ nothing has happened for %lld"
		  "s — stopping this turn" C_RST,
		  (long long)decision->threshold);

	return true;
}

/**
 * @brief Tells the interactive conversation from the pipe protocol.
 *
 * @return True on a terminal at both ends, outside a bridge session.
 */

bool terminal_ui_interactive_chat(void)
{
	return !getenv("SPEAR_BRIDGE_SESSION") && isatty(0) && isatty(1);
}

/**
 * @brief Styles of the chat: background, user label, user text, assistant label.
 *
 * @param colors  Receives the four escape sequences.
 * @return False when colours are off.
 */

static bool chat_colors(const char *colors[4])
{
	const char *term = sp_or(getenv("TERM"), "");
	char *colorterm = sp_lower(sp_or(getenv("COLORTERM"), ""));

	if (getenv("NO_COLOR") || sp_streq(term, "") || sp_streq(term, "dumb"))
		return false;

	if (sp_streq(colorterm, "truecolor") || sp_streq(colorterm, "24bit") ||
	    sp_contains(term, "direct") || sp_contains(term, "truecolor")) {
		colors[0] = "\033[48;2;37;59;80m";
		colors[1] = "\033[1;38;2;141;215;255m";
		colors[2] = "\033[1;38;2;255;255;255m";
		colors[3] = "\033[1;38;2;117;214;176m";

		return true;
	}

	if (sp_contains(term, "256color")) {
		colors[0] = "\033[48;5;24m";
		colors[1] = "\033[1;38;5;117m";
		colors[2] = "\033[1;38;5;255m";
		colors[3] = "\033[1;38;5;79m";

		return true;
	}

	colors[0] = "\033[44m";
	colors[1] = "\033[1;96m";
	colors[2] = "\033[1;97m";
	colors[3] = "\033[1;92m";

	return true;
}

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

struct terminal_ui_operator_prompt *terminal_ui_operator_prompt_enter(const char *legacy_prompt)
{
	struct terminal_ui_operator_prompt *state = SP_NEW(struct terminal_ui_operator_prompt);
	const char *colors[4];

	ensure_init();

	if (!terminal_ui_interactive_chat()) {
		state->prompt = legacy_prompt;

		return state;
	}

	if (!chat_colors(colors)) {
		say_flush("\n> YOU");
		state->prompt = "  ";

		return state;
	}

	say_flush("\n%s%s  ❯ YOU\033[K" C_RST, colors[0], colors[1]);
	state->prompt = sp_fmt("\001%s%s\033[K\002  ", colors[0], colors[2]);
	state->styled = true;

	return state;
}

/**
 * @brief Restores the terminal's style after the line was read, or was not.
 *
 * @param state  What terminal_ui_operator_prompt_enter() returned.
 */

void terminal_ui_operator_prompt_exit(struct terminal_ui_operator_prompt *state)
{
	/* The accepted line ended with a newline: clear the new line's background too. */

	if (!state || !state->styled)
		return;

	fputs(C_RST "\033[K", stdout);
	fflush(stdout);
}

/**
 * @brief Prints the assistant's heading, once per accepted interactive entry.
 */

void terminal_ui_print_spear_heading(void)
{
	const char *colors[4];

	ensure_init();

	if (!terminal_ui_interactive_chat())
		return;

	if (!chat_colors(colors))
		say_flush("\n* SPEAR");
	else
		say_flush("\n%s◆ SPEAR" C_RST, colors[3]);
}

/**
 * @brief Reads one message from the operator, a multiline paste included.
 *
 * @param legacy_prompt  Prompt of the pipe protocol.
 * @return The message, stripped; NULL with a pending error.
 * @exception EOFError when the input ended.
 * @exception KeyboardInterrupt when the operator interrupted the read.
 */

char *terminal_ui_read_user_input(const char *legacy_prompt)
{
	struct terminal_ui_operator_prompt *state = terminal_ui_operator_prompt_enter(legacy_prompt);
	struct sp_err_state *failure;
	const char *colors[4];
	char *text, *notice;
	size_t n;

	text = sp_term_input(state->prompt);
	failure = sp_err_fetch();
	terminal_ui_operator_prompt_exit(state);
	sp_err_restore(failure);

	if (!text)
		return NULL;

	text = sp_strip(text);

	n = sp_count(text, "\n") + 1;

	if (n > 1) {
		notice = sp_fmt("  (%zu lines pasted)", n);

		if (terminal_ui_interactive_chat() && !chat_colors(colors))
			say("%s", notice);
		else
			say(C_DIM "%s" C_RST, notice);
	}

	return text;
}

/**
 * @brief The compiled pattern of a colour escape sequence.
 *
 * @return The pattern.
 */

static struct sp_re *ansi_re(void)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile(TERMINAL_UI_ANSI_RE, 0);

	return re;
}

/**
 * @brief Visible length of a text, colour sequences left out.
 *
 * @param s  Text.
 * @return Number of code points.
 */

int64_t terminal_ui_vlen(const char *s)
{
	return (int64_t)sp_cplen(sp_re_sub(ansi_re(), "", s, 0));
}

/**
 * @brief Takes the terminal for a write that must survive the spinner.
 *
 * The spinner repaints its line from another thread and would erase a line
 * being printed. The lock is reentrant.
 */

void terminal_ui_terminal_output_enter(void)
{
	ensure_init();
	pthread_mutex_lock(&terminal_lock);
}

/**
 * @brief Gives the terminal back.
 */

void terminal_ui_terminal_output_exit(void)
{
	pthread_mutex_unlock(&terminal_lock);
}

/**
 * @brief Creates a status line with nothing shown.
 *
 * @return The status line.
 */

struct status_line *status_line_new(void)
{
	return SP_NEW(struct status_line);
}

/**
 * @brief Starts the clock every activity of the turn shows.
 *
 * @param self  Status line.
 */

void status_line_begin_turn(struct status_line *self)
{
	self->turn_t0 = spv_float(sp_time_now());
}

/**
 * @brief Stops the turn's clock.
 *
 * @param self  Status line.
 */

void status_line_end_turn(struct status_line *self)
{
	self->turn_t0 = NULL;
}

/**
 * @brief Seconds to show for an activity.
 *
 * @param self      Status line.
 * @param fallback  When the activity started, used outside a turn.
 * @return Seconds since the turn started, or since `fallback`.
 */

double status_line_elapsed(const struct status_line *self, double fallback)
{
	return sp_time_now() - (self->turn_t0 ? spv_as_float(self->turn_t0, 0) : fallback);
}

/**
 * @brief Replaces the status text.
 *
 * @param self  Status line.
 * @param text  New text, without a newline.
 */

void status_line_show(struct status_line *self, const char *text)
{
	terminal_ui_terminal_output_enter();
	flockfile(stdout);

	/* What was printed before must take the line back before the status does. */

	fflush(stdout);
	self->writing = true;
	fputs("\r\033[K", stdout);
	fputs(text, stdout);
	fflush(stdout);
	self->pending = true;
	self->writing = false;
	funlockfile(stdout);
	terminal_ui_terminal_output_exit();
}

/**
 * @brief Erases the status text, for output that needs to keep the line.
 *
 * @param self  Status line.
 */

void status_line_clear(struct status_line *self)
{
	terminal_ui_terminal_output_enter();
	flockfile(stdout);

	if (self->pending) {
		fflush(stdout);
		self->writing = true;
		fputs("\r\033[K", stdout);
		fflush(stdout);
		self->pending = false;
		self->writing = false;
	}

	funlockfile(stdout);
	terminal_ui_terminal_output_exit();
}

/**
 * @brief The status line of the process.
 *
 * @return The status line.
 */

struct status_line *terminal_ui_status(void)
{
	ensure_init();

	return &status_global;
}

/** What a running spinner keeps to itself. */

struct spinner_state {
	struct sp_event *stop;
	struct sp_thread *thread;
	double t0;
};

/**
 * @brief Creates a spinner; nothing is shown before spinner_enter().
 *
 * @param label  Text to show; NULL for "Thinking…".
 * @return The spinner.
 */

struct spinner *spinner_new(const char *label)
{
	struct spinner *self = SP_NEW(struct spinner);

	self->label = label ? label : "Thinking…";
	self->state = SP_NEW(struct spinner_state);
	self->state->stop = sp_event_new();

	return self;
}

/**
 * @brief Writes a token count the short way: 999, 1.2k, 12k.
 *
 * @param n  Tokens.
 * @return The count.
 */

static char *fmt_tokens(int64_t n)
{
	char *text;

	if (n < 1000)
		return sp_fmt("%lld", (long long)n);

	if (n < 10000) {
		text = sp_fmt("%.1f", (double)n / 1000);

		return sp_cat(sp_rstrip_chars(sp_rstrip_chars(text, "0"), "."), "k", NULL);
	}

	return sp_fmt("%lldk", (long long)nearbyint((double)n / 1000));
}

/**
 * @brief Writes a duration: seconds while that stays readable, then minutes and seconds.
 *
 * @param seconds  Duration.
 * @return The duration.
 */

static char *fmt_elapsed(double seconds)
{
	int64_t s = (int64_t)seconds;

	if (s < 60)
		return sp_fmt("%llds", (long long)s);

	return sp_fmt("%lldm%02llds", (long long)(s / 60), (long long)(s % 60));
}

/**
 * @brief Body of the spinner's thread: repaints the status line every 0.12 s.
 *
 * @param ctx  The spinner.
 */

static void spinner_run(void *ctx)
{
	struct spinner *self = static_cast<struct spinner*>(ctx);
	size_t nframes = sp_cplen(SPINNER_FRAMES);
	int64_t i = 0;

	while (!sp_event_is_set(self->state->stop)) {
		char *frame = sp_cpslice(SPINNER_FRAMES, i % (int64_t)nframes,
					 i % (int64_t)nframes + 1);
		char *el = fmt_elapsed(status_line_elapsed(&status_global, self->state->t0));
		int64_t tokens = self->tokens;
		char *tok = const_cast<char*>(tokens ? sp_fmt(" · %s tokens", fmt_tokens(tokens)) : "");

		status_line_show(&status_global,
				 sp_fmt(C_ACCENT "%s" C_RST " %s " C_DIM "(%s%s · ctrl+c to interrupt)"
					C_RST, frame, self->label, el, tok));
		sp_event_wait(self->state->stop, 0.12);
		i++;
	}
}

/**
 * @brief Starts the animation in its own thread.
 *
 * @param self  Spinner.
 * @return `self`.
 */

struct spinner *spinner_enter(struct spinner *self)
{
	ensure_init();
	self->state->t0 = sp_time_now();
	sp_event_clear(self->state->stop);
	self->state->thread = sp_thread_spawn(spinner_run, self, NULL, true);

	if (!self->state->thread)
		sp_err_clear();

	return self;
}

/**
 * @brief Stops the animation and leaves the label standing, static.
 *
 * The line holds until the next activity overwrites it or real output takes
 * it away.
 *
 * @param self  Spinner.
 */

void spinner_exit(struct spinner *self)
{
	char *elapsed, *tokens;

	sp_event_set(self->state->stop);

	if (self->state->thread)
		sp_thread_join_timeout(self->state->thread, 1);

	elapsed = fmt_elapsed(status_line_elapsed(&status_global, self->state->t0));
	tokens = const_cast<char*>(self->tokens ? sp_fmt(" · %s tokens", fmt_tokens(self->tokens)) : "");

	/* Left standing, static: the last thing the harness did holds the line. */

	status_line_show(&status_global,
			 sp_fmt(C_DIM "  %s %s%s" C_RST, self->label, elapsed, tokens));
}

/**
 * @brief Creates the progress reporter of a spinner.
 *
 * @param spinner  Spinner whose label carries the phase.
 * @return The reporter.
 */

struct spinner_progress *spinner_progress_new(struct spinner *spinner)
{
	struct spinner_progress *self = SP_NEW(struct spinner_progress);

	self->spinner = spinner;

	return self;
}

/**
 * @brief Leaves the phase in progress behind as a line, with how long it took.
 *
 * @param self  Reporter.
 * @param now   Current time.
 */

static void spinner_progress_close(struct spinner_progress *self, double now)
{
	if (self->label) {
		terminal_ui_terminal_output_enter();
		say("  " C_DIM "⎿ [%lld] %s %s" C_RST, (long long)self->phase, self->label,
		    fmt_elapsed(now - self->t0));
		terminal_ui_terminal_output_exit();
	}

	self->label = NULL;
}

/**
 * @brief Reports progress: a new label closes the previous phase and opens one.
 *
 * Has the shape of a progress callback, so it can be registered as it stands
 * with the reporter as its context.
 *
 * @param self   A struct spinner_progress.
 * @param label  Phase being worked on.
 * @param done   Items done so far, an int; NULL when the phase walks no count.
 * @param total  Items in all, an int; NULL or 0 when unknown.
 */

void spinner_progress_call(void *ctx, const char *label, sp_val *done, sp_val *total)
{
	struct spinner_progress *self = static_cast<struct spinner_progress*>(ctx);
	double now = sp_time_now();
	double elapsed;
	char *text;

	if (!sp_streq(label, self->label)) {
		spinner_progress_close(self, now);
		self->label = label;
		self->t0 = now;
		self->phase++;
	}

	text = sp_fmt("[%lld] %s", (long long)self->phase, label);
	elapsed = now - self->t0;

	if (done && spv_truthy(total)) {
		int64_t d = spv_as_int(done, 0);
		int64_t t = spv_as_int(total, 0);
		int64_t pct = d * 100;

		/* Floor division, as the percentage is written for any sign. */

		pct = pct / t - ((pct % t != 0) && ((pct < 0) != (t < 0)));
		text = sp_fmt("%s %lld%% (%lld/%lld)", text, (long long)pct, (long long)d,
			      (long long)t);

		if (0 < d && d < t && elapsed >= 1)
			text = sp_fmt("%s ~%s left", text,
				      fmt_elapsed(elapsed * (double)(t - d) / (double)d));
	}

	self->spinner->label = text;
}

/**
 * @brief Closes the last phase.
 *
 * @param self  Reporter.
 */

void spinner_progress_finish(struct spinner_progress *self)
{
	spinner_progress_close(self, sp_time_now());
}

/**
 * @brief Creates a liveness clock that starts now, with a 120 s step allowance.
 *
 * @return The clock.
 */

struct liveness *liveness_new(void)
{
	struct liveness *self = SP_NEW(struct liveness);

	self->at = sp_time_monotonic();
	self->until = 0.0;
	self->step = NULL;
	self->step_allowance = 120.0;
	pthread_mutex_init(&self->step_lock, NULL);

	return self;
}

/**
 * @brief Records a sign of life.
 *
 * @param self  Clock.
 */

void liveness_touch(struct liveness *self)
{
	self->at = sp_time_monotonic();
}

/**
 * @brief Declares the turn alive for the duration of a command's own timeout.
 *
 * A long build is silent while it compiles, and the sandbox, not the
 * watchdog, ends it if it overruns.
 *
 * @param self     Clock.
 * @param seconds  The command's timeout.
 */

void liveness_bounded_enter(struct liveness *self, double seconds)
{
	self->until = sp_time_monotonic() + seconds;
}

/**
 * @brief Ends the bound and records a sign of life, as one act.
 *
 * @param self  Clock.
 */

void liveness_bounded_exit(struct liveness *self)
{
	/* Clearing the bound before the heartbeat would read the command's silence as the turn's. */

	pthread_mutex_lock(&self->step_lock);
	self->until = 0.0;
	self->at = sp_time_monotonic();
	pthread_mutex_unlock(&self->step_lock);
}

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
 * @return The step, to hand to liveness_harness_step_exit(); NULL with a pending error.
 * @exception ValueError when the allowance is not finite and positive.
 */

struct liveness_step *liveness_harness_step_enter(struct liveness *self, const char *name,
						  sp_val *seconds, const char *task_id)
{
	sp_val *allowance = seconds ? seconds : spv_float(self->step_allowance);
	struct liveness_step *step;
	double value, started;

	if (!finite_positive(allowance, &value))
		return static_cast<struct liveness_step*>(sp_raise(&ValueError,
				"harness step allowance must be finite and positive, got %s",
				spv_repr(allowance)));

	started = sp_time_monotonic();
	step = SP_NEW(struct liveness_step);
	step->name = name;
	step->deadline = started + value;
	step->task_id = task_id;
	step->started = started;

	pthread_mutex_lock(&self->step_lock);
	step->previous = self->step;
	self->step = step;
	pthread_mutex_unlock(&self->step_lock);

	return step;
}

/**
 * @brief Closes a step: restores the one it nested in and records a sign of life.
 *
 * @param self  Clock.
 * @param step  What liveness_harness_step_enter() returned.
 */

void liveness_harness_step_exit(struct liveness *self, struct liveness_step *step)
{
	/* Restoring the step and refreshing the clock are one act for the watchdog. */

	pthread_mutex_lock(&self->step_lock);
	self->at = sp_time_monotonic();
	self->step = step ? step->previous : NULL;
	pthread_mutex_unlock(&self->step_lock);
}

/**
 * @brief Reports the harness step that is past its own deadline.
 *
 * @param self  Clock.
 * @param now   Monotonic time to judge at, a float; NULL for the current time.
 * @return The overrun, or NULL when there is none.
 */

struct liveness_overrun_result *liveness_overrun(struct liveness *self, sp_val *now)
{
	struct liveness_overrun_result *result;
	struct liveness_step *step;
	double t;

	pthread_mutex_lock(&self->step_lock);
	step = self->step;
	pthread_mutex_unlock(&self->step_lock);

	if (!step)
		return NULL;

	t = now ? spv_as_float(now, 0) : sp_time_monotonic();

	if (!(t > step->deadline))
		return NULL;

	result = SP_NEW(struct liveness_overrun_result);
	result->name = step->name;
	result->seconds = t - step->started;
	result->task_id = step->task_id;

	return result;
}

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

struct liveness_watchdog_result *liveness_watchdog(struct liveness *self,
						   struct cancellation_source *source,
						   int64_t threshold, sp_val *now)
{
	struct liveness_watchdog_result *result = NULL;
	struct liveness_step *step;
	double t = now ? spv_as_float(now, 0) : sp_time_monotonic();
	double silent;
	bool cancelled;

	pthread_mutex_lock(&self->step_lock);
	step = self->step;

	if (step && t > step->deadline) {
		double elapsed = t - step->started;

		cancelled = cancellation_source_cancel(
			source,
			sp_fmt("harness step %s overrun: %llds", step->name, (long long)elapsed),
			CANCELLATION_SCOPE_TASK);

		if (cancelled) {
			result = SP_NEW(struct liveness_watchdog_result);
			result->kind = LIVENESS_WATCHDOG_OVERRUN;
			result->name = step->name;
			result->elapsed = elapsed;
			result->task_id = step->task_id;
		}

		goto out;
	}

	if (!step)
		silent = t < self->until ? 0.0 : t - fmax(self->at, self->until);
	else
		silent = 0.0;

	if (silent < (double)threshold)
		goto out;

	cancelled = cancellation_source_cancel(
		source, sp_fmt("no sign of life for %llds", (long long)silent),
		CANCELLATION_SCOPE_TASK);

	if (cancelled) {
		result = SP_NEW(struct liveness_watchdog_result);
		result->kind = LIVENESS_WATCHDOG_SILENT;
		result->threshold = threshold;
	}

out:
	pthread_mutex_unlock(&self->step_lock);

	if (sp_err() && !result)
		sp_err_clear();

	return result;
}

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

double liveness_silent_for(struct liveness *self, sp_val *now)
{
	double t = now ? spv_as_float(now, 0) : sp_time_monotonic();
	struct liveness_step *step;

	/* A step within its deadline is the harness working, not the provider silent. */

	pthread_mutex_lock(&self->step_lock);
	step = self->step;
	pthread_mutex_unlock(&self->step_lock);

	if (step)
		return t < step->deadline ? 0.0 : t - step->deadline;

	return t < self->until ? 0.0 : t - fmax(self->at, self->until);
}

/**
 * @brief The liveness clock of the process.
 *
 * @return The clock, its step allowance set from SPEAR_HARNESS_STEP_ALLOWANCE.
 */

struct liveness *terminal_ui_liveness(void)
{
	ensure_init();

	return liveness_global;
}

/**
 * @brief How long a turn may show no sign of life before it is cancelled.
 *
 * @return Seconds, from SPEAR_TURN_LIVENESS; 900 when unset.
 */

int64_t terminal_ui_turn_liveness_seconds(void)
{
	ensure_init();

	return turn_liveness_seconds;
}

/**
 * @brief Writes the trace notice of a harness step that overran its allowance.
 *
 * @param name     Name of the step.
 * @param elapsed  Seconds it ran.
 * @param task_id  Turn it interrupted; NULL for "unknown".
 */

void terminal_ui_trace_harness_overrun(const char *name, double elapsed, const char *task_id)
{
	struct trace_fields fields = { 0 };

	/* Rounded, not truncated: a step checked exactly at its allowance can come out a hair under. */

	fields.status = EVENT_STATUS_DETECTED;
	fields.tool_name = name;
	fields.duration_ms = spv_int((int64_t)nearbyint(elapsed * 1000));
	fields.metadata = spv_dict_of("harness_step", spv_str(name),
				      "elapsed_seconds", spv_int((int64_t)elapsed), NULL);
	trace_emitter_emit(chat_settings_trace(), EVENT_TYPE_STALLED_DETECTED,
			   task_id ? task_id : "unknown", &fields);
}

/** The observer, its runtime interface bound to itself. */

struct cli_runtime_observer {
	struct runtime_observer iface;
};

/**
 * @brief Tick of a model activity: one token on the spinner, one sign of life.
 *
 * @param ctx  The spinner.
 */

static void observer_tick(void *ctx)
{
	struct spinner *spinner = static_cast<struct spinner*>(ctx);

	spinner->tokens++;
	liveness_touch(terminal_ui_liveness());
}

/**
 * @brief Interface entry for cli_runtime_observer_model_activity().
 *
 * @param self   The observer.
 * @param label  What the model is doing.
 * @return The activity.
 */

static struct runtime_observer_activity *iface_model_activity(void *self, const char *label)
{
	return cli_runtime_observer_model_activity(static_cast<struct cli_runtime_observer*>(self), label);
}

/**
 * @brief Interface entry for cli_runtime_observer_model_activity_end().
 *
 * @param self      The observer.
 * @param activity  The activity.
 */

static void iface_model_activity_end(void *self, struct runtime_observer_activity *activity)
{
	cli_runtime_observer_model_activity_end(static_cast<struct cli_runtime_observer*>(self), activity);
}

/**
 * @brief Interface entry for cli_runtime_observer_intermediate_text().
 *
 * @param self  The observer.
 * @param text  The text.
 */

static void iface_intermediate_text(void *self, const char *text)
{
	cli_runtime_observer_intermediate_text(static_cast<struct cli_runtime_observer*>(self), text);
}

/**
 * @brief Interface entry for cli_runtime_observer_notice().
 *
 * @param self      The observer.
 * @param kind      Kind of the notice.
 * @param metadata  Its details.
 */

static void iface_notice(void *self, const char *kind, const sp_val *metadata)
{
	cli_runtime_observer_notice(static_cast<struct cli_runtime_observer*>(self), kind, metadata);
}

/**
 * @brief Creates the observer.
 *
 * @return The observer.
 */

struct cli_runtime_observer *cli_runtime_observer_new(void)
{
	struct cli_runtime_observer *self = SP_NEW(struct cli_runtime_observer);

	self->iface.self = self;
	self->iface.model_activity = iface_model_activity;
	self->iface.model_activity_end = iface_model_activity_end;
	self->iface.intermediate_text = iface_intermediate_text;
	self->iface.notice = iface_notice;

	return self;
}

/**
 * @brief Shows a spinner for a model call.
 *
 * The activity's tick counts one token on the spinner and records a sign of
 * life.
 *
 * @param self   Observer.
 * @param label  What the model is doing.
 * @return The activity, to close with cli_runtime_observer_model_activity_end().
 */

struct runtime_observer_activity *
cli_runtime_observer_model_activity(struct cli_runtime_observer *self, const char *label)
{
	struct runtime_observer_activity *activity = SP_NEW(struct runtime_observer_activity);
	struct spinner *spinner;

	liveness_touch(terminal_ui_liveness());
	spinner = spinner_enter(spinner_new(label));
	activity->tick = observer_tick;
	activity->tick_ctx = spinner;
	activity->state = spinner;

	return activity;
}

/**
 * @brief Ends the activity's spinner.
 *
 * @param self      Observer.
 * @param activity  What cli_runtime_observer_model_activity() returned.
 */

void cli_runtime_observer_model_activity_end(struct cli_runtime_observer *self,
					     struct runtime_observer_activity *activity)
{
	if (activity && activity->state)
		spinner_exit(static_cast<struct spinner*>(activity->state));
}

/**
 * @brief Prints text the model produced between two tool rounds.
 *
 * @param self  Observer.
 * @param text  The text.
 */

void cli_runtime_observer_intermediate_text(struct cli_runtime_observer *self, const char *text)
{
	liveness_touch(terminal_ui_liveness());
	terminal_ui_print_assistant(text);
	say("%s", "");
}

/**
 * @brief A metadata value as the notice lines write it.
 *
 * @param metadata  The notice's details.
 * @param key       Key to look up.
 * @param dflt      Text when the key is absent.
 * @return The value's text.
 */

static const char *meta(const sp_val *metadata, const char *key, const char *dflt)
{
	sp_val *value = spv_get(metadata, key);

	if (!spv_has(metadata, key))
		return dflt;

	return spv_to_str(value);
}

/**
 * @brief Prints the line of one runtime notice; unknown kinds print nothing.
 *
 * @param self      Observer.
 * @param kind      Kind of the notice.
 * @param metadata  Its details, a dict.
 */

void cli_runtime_observer_notice(struct cli_runtime_observer *self, const char *kind,
				 const sp_val *md)
{
	liveness_touch(terminal_ui_liveness());

	if (sp_streq(kind, "verification_nudge")) {
		say("  " C_DIM "↪ nothing ran after the change — asking for verification" C_RST);
	} else if (sp_streq(kind, "exploration_advisory")) {
		say("  " C_DIM "↪ strategy advisory: %s actions without observed change or "
		    "relevant successful verification" C_RST, meta(md, "actions", "None"));
	} else if (sp_streq(kind, "strategy_review")) {
		say("  " C_DIM "↪ H8 strategy review: %s actions" C_RST, meta(md, "actions", "None"));
	} else if (sp_streq(kind, "strategy_experiment")) {
		say("  " C_DIM "↪ H8 %s %s: advice=%s" C_RST, meta(md, "case", "None"),
		    meta(md, "mode", "None"), meta(md, "advice", "None"));
	} else if (sp_streq(kind, "trajectory_learning_recalled")) {
		say("  " C_DIM "↪ trajectory memory: relevant past observations" C_RST);
	} else if (sp_streq(kind, "trajectory_learning_recorded")) {
		say("  " C_DIM "↪ trajectory memory: recorded %s actions" C_RST,
		    meta(md, "actions", "None"));
	} else if (sp_streq(kind, "trajectory_learning_error")) {
		say("  " C_DIM "↪ trajectory memory unavailable (%s)" C_RST,
		    meta(md, "stage", "None"));
	} else if (sp_streq(kind, "causal_review")) {
		say("  " C_DIM "↪ causal review: %s; exit %s; evaluating hypotheses" C_RST,
		    meta(md, "comparison", "None"), meta(md, "exit_code", "None"));
	} else if (sp_streq(kind, "objective_review")) {
		say("  " C_DIM "↪ objective review: %s actions; reassessing evidence and "
		    "remaining uncertainty" C_RST, meta(md, "total_actions", "None"));
	} else if (sp_streq(kind, "task_scope_advisory")) {
		say("  " C_DIM "↪ task focus review: observed change outside initial focus; "
		    "checking relevance, not restricting access" C_RST);
	} else if (sp_streq(kind, "investigation_nudge")) {
		say("  " C_DIM "↪ enough investigation — asking the model to conclude" C_RST);
	} else if (sp_streq(kind, "intent_judged")) {
		if (spv_truthy(spv_get(md, "write")))
			say("  " C_DIM "↪ read as a request to change the code (the verb list "
			    "did not recognise it)" C_RST);
	} else if (sp_streq(kind, "identical_result")) {
		say("  " C_DIM "↪ %s returned a result already seen this turn — saying so" C_RST,
		    meta(md, "tool", "None"));
	} else if (sp_streq(kind, "retrieval_loop")) {
		say("  " C_DIM "↪ only searches so far — sending it to the files" C_RST);
	} else if (sp_streq(kind, "stalled_without_redirect")) {
		say("  " C_DIM "↪ looping and nothing sent it back (wrote=%s, write_request=%s, "
		    "redirects=%s)" C_RST, meta(md, "wrote", "None"),
		    meta(md, "write_request", "None"), meta(md, "redirects_spent", "{}"));
	} else if (sp_streq(kind, "reasoning_budget_reached")) {
		say("  " C_DIM "↪ reasoning budget reached (%s tokens): the model was made to "
		    "stop thinking and %s" C_RST, meta(md, "budget", "None"),
		    spv_truthy(spv_get(md, "tool_calls")) ? "call a tool" : "answer");
	} else if (sp_streq(kind, "reasoning_budget_not_enforced")) {
		say("  " C_WARN "⚠ the server did not enforce the reasoning budget: %s reasoning "
		    "tokens for a budget of %s" C_RST, meta(md, "reasoning_tokens", "None"),
		    meta(md, "budget", "None"));
	} else if (sp_streq(kind, "wall_time_wrap_up")) {
		say("  " C_DIM "↪ four fifths of the time budget spent — asking for a landing"
		    C_RST);
	} else if (sp_streq(kind, "compaction_failed")) {
		say("  " C_DIM "↪ the context could not be compacted (%s) — later rounds will "
		    "carry the full history" C_RST, sp_cpslice(meta(md, "reason", ""), 0, 90));
	} else if (sp_streq(kind, "empty_final_synthesis")) {
		say("  " C_DIM "↪ no conclusion from the model — reporting what was found" C_RST);
	} else if (sp_streq(kind, "clauses_unaddressed")) {
		sp_val *missing = spv_get(md, "missing");

		say("  " C_DIM "↪ %zu of %s established clauses not addressed — asking for them"
		    C_RST, spv_truthy(missing) ? spv_len(missing) : (size_t)0,
		    meta(md, "carried", "0"));
	} else if (sp_streq(kind, "next_work_item")) {
		say("  " C_DIM "↪ that change is finished — pointing at the next open requirement"
		    C_RST);
	} else if (sp_streq(kind, "validation_owed")) {
		say("  " C_DIM "↪ source changed and its test not written yet — asking for the "
		    "validation" C_RST);
	} else if (sp_streq(kind, "build_broken_work_item")) {
		say("  " C_DIM "↪ build down, nothing proved — sending it back to the work item "
		    "that broke it" C_RST);
	} else if (sp_streq(kind, "contract_closed")) {
		say("  " C_DIM "↪ every carried requirement closed and covered — asking it to land"
		    C_RST);
	} else if (sp_streq(kind, "plan_owed")) {
		say("  " C_DIM "↪ both sides read and nothing planned — asking for the plan" C_RST);
	} else if (sp_streq(kind, "exploration_without_evidence")) {
		say("  " C_DIM "↪ the last few calls established nothing new — asking for a "
		    "synthesis (%s)" C_RST, meta(md, "phase", ""));
	} else if (sp_streq(kind, "write_request_unanswered")) {
		say("  " C_DIM "↪ nothing was changed — asking for the edit" C_RST);
	} else if (sp_streq(kind, "project_build_failed")) {
		say("  " C_DIM "↪ the change does not survive `%s` — asking for a fix" C_RST,
		    sp_cpslice(meta(md, "command", ""), 0, 52));
	} else if (sp_streq(kind, "work_order_sections_skipped")) {
		sp_val *sections = spv_get(md, "sections");
		struct sp_strv *names = sp_strv_new();

		for (size_t i = 0; spv_truthy(sections) && i < spv_len(sections); i++)
			sp_strv_push(names, spv_to_str(spv_at(sections, (int64_t)i)));

		say("  " C_DIM "↪ work order sections not done (%s) — asking for them" C_RST,
		    sp_join(", ", names));
	} else if (sp_streq(kind, "standard_evidence_injected")) {
		/* The opening retrieval runs before the model said anything: nothing failed yet. */

		if (sp_streq(spv_as_str(spv_get(md, "origin")), "OPENING_RETRIEVAL"))
			say("  " C_DIM "↪ reading the bound standard before answering — %s" C_RST,
			    meta(md, "tool_name", "None"));
		else
			say("  " C_DIM "↪ the answer cited the standard without reading it — %s run "
			    "for it" C_RST, meta(md, "tool_name", "None"));
	} else if (sp_streq(kind, "replay_result_divergence")) {
		say("  " C_DIM "↪ replay diverged at call %s (%s) — %s [%s]; the recording's "
		    "result was not reproduced" C_RST, meta(md, "position", "None"),
		    meta(md, "category", "None"), meta(md, "tool", "None"),
		    meta(md, "call_id", "None"));
	} else if (sp_streq(kind, "replay_result_unavailable")) {
		say("  " C_WARN "⚠ replay comparison unavailable at call %s (%s) — %s [%s]: no "
		    "recorded result to check against" C_RST, meta(md, "position", "None"),
		    meta(md, "category", "None"), meta(md, "tool", "None"),
		    meta(md, "call_id", "None"));
	} else if (sp_streq(kind, "tool_exception")) {
		sp_val *summary = spv_get(md, "error_summary");

		terminal_ui_tool_result(spv_truthy(summary) ? spv_to_str(summary) : "tool failed",
					TERMINAL_UI_TOOL_RESULT_MAX_LINES);
		say("%s", "");
	}
}

/**
 * @brief The observer in the form the runtime takes one.
 *
 * @param self  Observer.
 * @return The runtime's observer interface, bound to `self`.
 */

struct runtime_observer *
cli_runtime_observer_as_runtime_observer(struct cli_runtime_observer *self)
{
	return &self->iface;
}

/**
 * @brief The compiled patterns of the markdown rendering.
 *
 * @param which  0 for a header, 1 for bold, 2 for inline code.
 * @return The pattern.
 */

static struct sp_re *md_re(int which)
{
	static struct sp_re *res[3];
	static const char *patterns[3] = { "^#{1,4}\\s+(.*)", "\\*\\*(.+?)\\*\\*", "`([^`]+)`" };

	if (!res[which])
		res[which] = sp_re_compile(patterns[which], 0);

	return res[which];
}

/**
 * @brief Light markdown rendering for the terminal.
 *
 * Bold, coloured inline code, bold headers, code blocks with a side bar.
 *
 * @param text  Markdown.
 * @return The text with escape sequences.
 */

char *terminal_ui_render_md(const char *text)
{
	struct sp_strv *lines = sp_split(text, "\n");
	struct sp_strv *out = sp_strv_new();
	bool in_code = false;

	for (size_t i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];
		char *stripped = sp_strip(line);
		char *l;

		if (sp_startswith(stripped, "```")) {
			in_code = !in_code;
			continue;
		}

		if (in_code) {
			sp_strv_push(out, sp_fmt("  " C_DIM "│" C_RST " " C_CODE "%s" C_RST, line));
			continue;
		}

		l = sp_re_sub(md_re(0), C_BOLD "\\1" C_RST, line, 0);
		l = sp_re_sub(md_re(1), C_BOLD "\\1" C_RST, l, 0);
		l = sp_re_sub(md_re(2), C_CODE "\\1" C_RST, l, 0);
		sp_strv_push(out, l);
	}

	return sp_join("\n", out);
}

/**
 * @brief The tool calls a turn made, whatever state its result is in.
 *
 * @param task_result  Result of the turn; may be NULL or hold no agent result.
 * @return The log; empty when there is none.
 */

const struct sp_strv *terminal_ui_runtime_tool_log(const struct task_result *task_result)
{
	static const struct sp_strv empty = {};

	if (!task_result || !task_result->agent_result || !task_result->agent_result->tool_log)
		return &empty;

	return task_result->agent_result->tool_log;
}

/**
 * @brief Prints the assistant's prose.
 *
 * Under the interactive heading as is; with the bullet of the pipe protocol
 * otherwise.
 *
 * @param text  The reply.
 */

void terminal_ui_print_assistant(const char *text)
{
	char *rendered = terminal_ui_render_md(sp_strip(text));
	struct sp_strv *lines;

	terminal_ui_close_tool_block();

	if (!*rendered) {
		say(C_DIM "⏺ (no response)" C_RST);

		return;
	}

	if (terminal_ui_interactive_chat()) {
		say("%s", rendered);

		return;
	}

	lines = sp_split(rendered, "\n");
	say(C_BOLD "⏺" C_RST " %s", lines->items[0]);

	for (size_t i = 1; i < lines->len; i++)
		say("  %s", lines->items[i]);
}

/* A run of tool calls reads as one block, closed by a blank line. */

static bool tool_block_open;

/**
 * @brief Prints the header of one call of a run of tool calls.
 *
 * A run reads as one block: a line per call, nothing between them.
 *
 * @param name   Tool label.
 * @param arg    What it was called with.
 * @param color  Colour of the bullet; NULL for TERMINAL_UI_C_OK.
 */

void terminal_ui_tool_step(const char *name, const char *arg, const char *color)
{
	ensure_init();

	if (!tool_block_open)
		say("%s", "");

	tool_block_open = true;
	terminal_ui_tool_use(name, arg, color);
}

/**
 * @brief Prints what a call of a run came to, when that is worth a line.
 *
 * @param text  The result; NULL or "" for a success, which prints nothing.
 */

void terminal_ui_tool_step_result(const char *text)
{
	if (!sp_empty(text))
		terminal_ui_tool_result(text, TERMINAL_UI_TOOL_RESULT_MAX_LINES);
}

/**
 * @brief Ends the run of tool calls with a blank line, if one is open.
 */

void terminal_ui_close_tool_block(void)
{
	ensure_init();

	if (tool_block_open) {
		tool_block_open = false;
		say("%s", "");
	}
}

/**
 * @brief Prints a tool-use header.
 *
 * @param name   Tool label.
 * @param arg    What it was called with; cut to 90 visible characters.
 * @param color  Colour of the bullet; NULL for TERMINAL_UI_C_OK.
 */

void terminal_ui_tool_use(const char *name, const char *arg, const char *color)
{
	const char *colors[4];
	char *line;

	ensure_init();

	if (!color)
		color = C_OK;

	if (terminal_ui_vlen(arg) > 90)
		arg = sp_cat(sp_cpslice(arg, 0, 87), "…", NULL);

	terminal_ui_terminal_output_enter();

	if (terminal_ui_interactive_chat() && !sp_streq(color, C_WARN) && !sp_streq(color, C_ERR)) {
		line = sp_fmt("  ⎿ %s: %s", name, arg);

		if (chat_colors(colors))
			line = sp_fmt(C_DIM "%s" C_RST, line);

		say_flush("%s", line);
	} else {
		say_flush("%s⏺" C_RST " " C_BOLD "%s" C_RST "(%s)", color, name, arg);
	}

	terminal_ui_terminal_output_exit();
}

/**
 * @brief Prints a tool result indented under its header, truncated.
 *
 * @param text       The result; NULL or blank prints "(empty)".
 * @param max_lines  Lines to show; TERMINAL_UI_TOOL_RESULT_MAX_LINES usually.
 */

void terminal_ui_tool_result(const char *text, int64_t max_lines)
{
	struct sp_strv *lines;
	int64_t n;

	ensure_init();

	/* An empty result is a result: "" split is [""], so test for that. */

	lines = sp_split(sp_rstrip(sp_or(text, "")), "\n");

	if (lines->len == 1 && !*lines->items[0])
		lines = sp_strv_of("(empty)", NULL);

	n = (int64_t)lines->len;
	terminal_ui_terminal_output_enter();

	for (int64_t i = 0; i < n && i < max_lines; i++) {
		const char *pfx = i == 0 ? "⎿  " : "   ";
		const char *l = lines->items[i];

		if (sp_cplen(l) > 160)
			l = sp_cat(sp_cpslice(l, 0, 157), "…", NULL);

		say("  " C_DIM "%s%s" C_RST, pfx, l);
	}

	if (n > max_lines)
		say("  " C_DIM "   … +%lld lines" C_RST, (long long)(n - max_lines));

	fflush(stdout);
	terminal_ui_terminal_output_exit();
}

/**
 * @brief Lists web sources: a title and a URL per result.
 *
 * @param result       Text of the web search, in its numbered layout.
 * @param max_sources  Sources to show; TERMINAL_UI_WEB_SOURCES_MAX usually.
 */

void terminal_ui_show_web_sources(const char *result, int64_t max_sources)
{
	struct sp_strv *lines = sp_split(result, "\n");
	int64_t shown = 0, total;
	bool first = true;

	ensure_init();

	for (size_t i = 0; i < lines->len; i++) {
		char *s = sp_strip(lines->items[i]);

		if (sp_startswith(s, "[") && shown < max_sources) {
			const char *pfx = first ? "⎿  " : "   ";
			ssize_t close = sp_find(s, "]");

			/* A line without its closing bracket is shown whole rather than failing. */

			first = false;
			say("  " C_DIM "%s%s" C_RST, pfx, sp_strip(s + close + 1));
		} else if (sp_startswith(s, "http") && shown < max_sources) {
			say("     " C_TOOL "%s" C_RST, s);
			shown++;
		}
	}

	if (shown == 0) {
		terminal_ui_tool_result(result, 4);

		return;
	}

	total = (int64_t)(sp_count(result, "\nhttp") + sp_count(result, "    http"));

	if (total > max_sources)
		say("  " C_DIM "   … +%lld sources" C_RST, (long long)(total - max_sources));
}

/**
 * @brief Prints the lines that changed between two texts.
 *
 * Two identical texts are reported as such rather than drawn as a change.
 *
 * @param old_text   Text before.
 * @param new_text   Text after.
 * @param max_lines  Changed lines to show; TERMINAL_UI_SHOW_DIFF_MAX_LINES usually.
 */

void terminal_ui_show_diff(const char *old_text, const char *new_text, int64_t max_lines)
{
	struct sp_strv *old = sp_split(old_text, "\n");
	struct sp_strv *new_ = sp_split(new_text, "\n");
	const struct sp_opcodes *ops;
	struct sp_strv *signs = sp_strv_new();
	struct sp_strv *rows = sp_strv_new();
	int64_t n;

	ensure_init();
	ops = sp_matcher_get_opcodes(sp_matcher_new_lines(old, new_, false));

	for (size_t k = 0; k < ops->len; k++) {
		const struct sp_opcode *op = &ops->items[k];

		if (op->tag == SP_DIFF_EQUAL)
			continue;

		for (int64_t i = op->i1; i < op->i2; i++) {
			sp_strv_push(signs, "-");
			sp_strv_push(rows, old->items[i]);
		}

		for (int64_t j = op->j1; j < op->j2; j++) {
			sp_strv_push(signs, "+");
			sp_strv_push(rows, new_->items[j]);
		}
	}

	if (!rows->len) {
		say("  " C_DIM "⎿  (no change: old and new text are identical)" C_RST);

		return;
	}

	n = (int64_t)rows->len;

	for (int64_t i = 0; i < n && i < max_lines; i++) {
		const char *sign = signs->items[i];

		say("  " C_DIM "%s" C_RST "%s%s %s" C_RST, i == 0 ? "⎿  " : "   ",
		    sp_streq(sign, "-") ? C_ERR : C_OK, sign, sp_cpslice(rows->items[i], 0, 150));
	}

	if (n > max_lines)
		say("  " C_DIM "   … +%lld more changed lines" C_RST, (long long)(n - max_lines));
}

/**
 * @brief The compiled pattern of a unified diff hunk header.
 *
 * @return The pattern.
 */

static struct sp_re *diff_hunk_re(void)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile(TERMINAL_UI_DIFF_HUNK_RE, SP_RE_M);

	return re;
}

/**
 * @brief Tells whether a text is a unified diff.
 *
 * @param text  Text; may be NULL.
 * @return True with a hunk header, or with both file headers.
 */

bool terminal_ui_looks_like_diff(const char *text)
{
	if (sp_empty(text))
		return false;

	if (sp_re_search(diff_hunk_re(), text))
		return true;

	return sp_startswith(sp_lstrip(text), "--- ") && sp_contains(text, "\n+++ ");
}

/**
 * @brief Prints a unified diff in colours.
 *
 * @param diff_text  The diff.
 * @param max_lines  Lines to show; TERMINAL_UI_RENDER_DIFF_MAX_LINES usually.
 */

void terminal_ui_render_diff(const char *diff_text, int64_t max_lines)
{
	struct sp_strv *lines = sp_split(diff_text, "\n");
	int64_t n = (int64_t)lines->len;

	ensure_init();

	for (int64_t i = 0; i < n; i++) {
		const char *ln = lines->items[i];
		const char *pfx = i == 0 ? "⎿  " : "   ";
		char *body;

		if (i >= max_lines) {
			say("  " C_DIM "   … (+%lld more diff lines)" C_RST, (long long)(n - i));
			break;
		}

		body = sp_cpslice(ln, 0, 200);

		if (sp_startswith(ln, "+++") || sp_startswith(ln, "---"))
			say("  " C_DIM "%s%s" C_RST, pfx, body);
		else if (sp_startswith(ln, "@@"))
			say("  " C_DIM "%s" C_RST C_TOOL "%s" C_RST, pfx, body);
		else if (sp_startswith(ln, "+"))
			say("  " C_DIM "%s" C_RST C_OK "%s" C_RST, pfx, body);
		else if (sp_startswith(ln, "-"))
			say("  " C_DIM "%s" C_RST C_ERR "%s" C_RST, pfx, body);
		else
			say("  " C_DIM "%s%s" C_RST, pfx, body);
	}
}
