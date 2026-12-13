/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Child processes, signals and exit hooks.
 *
 * A child is made with fork() and execve(). Everything the child needs is
 * prepared before the fork, so that between fork and exec it only makes
 * async-signal-safe calls: the parent is multi-threaded and collected, and
 * no lock or allocator state can be trusted on the other side. A failure of
 * the child before or during exec travels back through a close-on-exec pipe.
 */

#include <common/sp_proc.h>

#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The collector's header wraps pthread_sigmask() so its own signals stay unblocked. */

#ifndef SP_NO_GC
#define GC_THREADS
#include <gc.h>
#endif

#include <common/sp_coll.h>
#include <common/sp_val.h>

SP_EXC_DEFINE(SubprocessError, Exception);
SP_EXC_DEFINE(CalledProcessError, SubprocessError);
SP_EXC_DEFINE(TimeoutExpired, SubprocessError);

extern char **environ;

/* Longest the main thread sleeps before it looks at the interrupt flag. */

#define INTERRUPT_SLICE 0.1

/* After Ctrl-C the child got the signal too: time it is given to exit by itself. */

#define SIGINT_GRACE 0.25

#define READ_CHUNK 32768
#define SIGNAL_MAX 64

/**
 * @brief Step of the child's setup a spawn failed at.
 */

enum spawn_stage {
	STAGE_EXEC,    /**< execve(): the error names the program. */
	STAGE_CHDIR,   /**< chdir(): the error names the directory. */
	STAGE_PREEXEC, /**< The pre-exec callback refused. */
	STAGE_SETUP,   /**< Anything else: the error names nothing. */
};

/**
 * @brief What the child writes to the error pipe when it cannot exec.
 */

struct spawn_failure {
	int stage;
	int err;
};

/**
 * @brief Everything the child needs, computed before the fork.
 */

struct child_plan {
	char **argv;
	char **envp;
	char **candidates;  /**< Paths to try in turn, NULL-terminated. */
	const char *cwd;
	int in_fd;          /**< Descriptor to put on 0, -1 to leave it. */
	int out_fd;         /**< Descriptor to put on 1, -1 to leave it. */
	int err_fd;         /**< Descriptor to put on 2, -1 to leave it. */
	const int *pass;    /**< Descriptors to make inheritable. */
	size_t pass_len;
	const int *keep;    /**< Sorted descriptors that survive the closing sweep. */
	size_t keep_len;
	int max_fd;         /**< Bound of the sweep when close_range() is missing. */
	bool close_fds;
	bool restore_signals;
	bool new_session;
	bool set_pgid;
	pid_t pgid;
	sp_proc_preexec_fn preexec;
	void *preexec_ctx;
	int report_fd;      /**< Writing end of the error pipe. */
};

/**
 * @brief Reading end of one of the child's output pipes, with what was read.
 */

struct stream {
	int fd;      /**< -1 once closed. */
	bool piped;  /**< The stream was a pipe to begin with. */
	bool closed; /**< Closed by the caller, as opposed to read to its end. */
	bool eof;
	char *data;
	size_t len;
	size_t cap;
	size_t pos;  /**< First byte not yet handed out. */
};

/**
 * @brief A child process and the parent's ends of its pipes.
 */

struct sp_popen {
	const struct sp_strv *args;
	const char *cmd;
	pid_t pid;
	pthread_mutex_t wait_lock; /**< Serialises waitpid() on the child. */
	std::atomic<bool> exited;
	int returncode;
	int stdin_fd;
	struct stream out;
	struct stream err;
	bool text;
	enum sp_proc_errors errors;
	const char *input;         /**< Bytes communicate() still has to write. */
	size_t input_len;
	size_t input_off;
	bool communicating;
};

/**
 * @brief Point in time a wait gives up at.
 */

struct deadline {
	bool forever;
	double at; /**< Monotonic seconds. */
};

/**
 * @brief Disposition of a signal: the kernel's action and the deferred handler.
 */

struct sp_signal_state {
	struct sigaction action;
	sp_signal_handler_fn fn;
	void *ctx;
};

/**
 * @brief Handler the service thread calls for one signal.
 */

struct deferred_handler {
	sp_signal_handler_fn fn;
	void *ctx;
};

/**
 * @brief One registration of sp_atexit().
 */

struct exit_hook {
	sp_atexit_fn fn;
	void *ctx;
};

static thread_local int tls_is_main = -1;
static thread_local bool tls_is_dispatcher;

static pthread_mutex_t signal_lock = PTHREAD_MUTEX_INITIALIZER;
static struct deferred_handler deferred[SIGNAL_MAX + 1];
static int wake_pipe[2] = { -1, -1 };
static pid_t wake_owner;

static pthread_mutex_t exit_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sp_vec *exit_hooks; /* struct exit_hook */
static bool exit_registered;

static const char *const signal_names[SIGNAL_MAX + 1] = {
	NULL,
	"SIGHUP",
	"SIGINT",
	"SIGQUIT",
	"SIGILL",
	"SIGTRAP",
	"SIGABRT",
	"SIGBUS",
	"SIGFPE",
	"SIGKILL",
	"SIGUSR1",
	"SIGSEGV",
	"SIGUSR2",
	"SIGPIPE",
	"SIGALRM",
	"SIGTERM",
	"SIGSTKFLT",
	"SIGCHLD",
	"SIGCONT",
	"SIGSTOP",
	"SIGTSTP",
	"SIGTTIN",
	"SIGTTOU",
	"SIGURG",
	"SIGXCPU",
	"SIGXFSZ",
	"SIGVTALRM",
	"SIGPROF",
	"SIGWINCH",
	"SIGIO",
	"SIGPWR",
	"SIGSYS",
	NULL,
	NULL,
	"SIGRTMIN",
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	"SIGRTMAX",
};

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary origin.
 */

static double monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Tells whether the caller is the thread the process started with.
 *
 * @return true in the main thread.
 */

static bool on_main_thread(void)
{
	if (tls_is_main < 0)
		tls_is_main = syscall(SYS_gettid) == getpid();

	return tls_is_main == 1;
}

/**
 * @brief Raises KeyboardInterrupt when Ctrl-C was pressed.
 *
 * Only the main thread consumes the interrupt flag: another thread taking it
 * would hide the Ctrl-C from the code that handles it.
 *
 * @return 0, or -1 with KeyboardInterrupt pending.
 */

static int check_interrupt(void)
{
	return on_main_thread() ? sp_check_interrupt() : 0;
}

/**
 * @brief Tells whether a timeout argument means "no limit".
 *
 * @param timeout  Seconds, or SP_NO_TIMEOUT.
 * @return true for SP_NO_TIMEOUT.
 */

static bool no_limit(double timeout)
{
	return !(timeout < 1e18);
}

/**
 * @brief Turns a timeout into a deadline.
 *
 * @param timeout  Seconds, or SP_NO_TIMEOUT.
 * @return The deadline.
 */

static struct deadline deadline_in(double timeout)
{
	struct deadline dl;

	dl.forever = no_limit(timeout);
	dl.at = dl.forever ? 0 : monotonic() + (timeout > 0 ? timeout : 0);

	return dl;
}

/**
 * @brief Length of the next poll() of a wait.
 *
 * The main thread never sleeps longer than INTERRUPT_SLICE, so that a Ctrl-C
 * that landed on another thread is still noticed.
 *
 * @param dl  Deadline of the wait.
 * @return Milliseconds for poll(), -1 for no limit, -2 when the deadline has
 *         passed.
 */

static int slice_ms(const struct deadline *dl)
{
	bool is_main = on_main_thread();
	double left = INTERRUPT_SLICE;
	int ms;

	if (!dl->forever) {
		left = dl->at - monotonic();

		if (left <= 0)
			return -2;
	} else if (!is_main) {
		return -1;
	}

	if (is_main && left > INTERRUPT_SLICE)
		left = INTERRUPT_SLICE;

	if (left > 3600)
		left = 3600;

	ms = (int)(left * 1000.0);

	if ((double)ms < left * 1000.0)
		ms++;

	return ms;
}

/**
 * @brief Closes a descriptor and forgets it.
 *
 * @param fd  Descriptor, -1 when already closed.
 */

static void close_fd(int *fd)
{
	if (*fd >= 0)
		close(*fd);

	*fd = -1;
}

/**
 * @brief Sets or clears the close-on-exec flag; async-signal-safe.
 *
 * @param fd       Descriptor.
 * @param cloexec  Wanted state of the flag.
 * @return 0, or -1 with errno set.
 */

static int set_cloexec(int fd, bool cloexec)
{
	int flags = fcntl(fd, F_GETFD);

	if (flags < 0)
		return -1;

	flags = cloexec ? (flags | FD_CLOEXEC) : (flags & ~FD_CLOEXEC);

	return fcntl(fd, F_SETFD, flags);
}

/**
 * @brief repr() of a list of strings.
 *
 * @param items  Strings.
 * @return "['a', 'b']".
 */

static char *list_repr(const struct sp_strv *items)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_strv_push(parts, sp_repr(items->items[i]));

	return sp_cat("[", sp_join(", ", parts), "]", NULL);
}

/**
 * @brief Finds the first byte sequence that is not UTF-8.
 *
 * @param s       Bytes.
 * @param len     Number of bytes.
 * @param start   Receives the offset of the offending sequence.
 * @param end     Receives the offset just after it.
 * @param reason  Receives what is wrong with it.
 * @return true when the bytes are not valid UTF-8.
 */

static bool utf8_error(const unsigned char *s, size_t len, size_t *start, size_t *end,
		       const char **reason)
{
	size_t i = 0;

	while (i < len) {
		unsigned char ch = s[i];
		size_t left = len - i;
		size_t need;
		size_t k;

		if (ch < 0x80) {
			i++;
			continue;
		}

		*start = i;

		if (ch < 0xC2 || ch > 0xF4) {
			*end = i + 1;
			*reason = "invalid start byte";

			return true;
		}

		need = ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;

		for (k = 1; k < need; k++) {
			unsigned char next;
			bool bad;

			if (k >= left) {
				*end = len;
				*reason = "unexpected end of data";

				return true;
			}

			next = s[i + k];
			bad = (next & 0xC0) != 0x80;

			/* Overlong forms, surrogates and code points past U+10FFFF. */

			if (k == 1 && need == 3)
				bad = bad || (next < 0xA0 ? ch == 0xE0 : ch == 0xED);

			if (k == 1 && need == 4)
				bad = bad || (next < 0x90 ? ch == 0xF0 : ch == 0xF4);

			if (bad) {
				*end = i + k;
				*reason = "invalid continuation byte";

				return true;
			}
		}

		i += need;
	}

	return false;
}

/**
 * @brief Turns captured bytes into what the result holds.
 *
 * @param data    Bytes; may be NULL when len is 0.
 * @param len     Number of bytes.
 * @param text    Decode as UTF-8 and normalise the newlines.
 * @param errors  What to do with invalid bytes, in text mode.
 * @param out_len Receives the length of the returned buffer.
 * @return A NUL-terminated buffer; NULL with a pending error.
 * @exception UnicodeDecodeError in strict text mode.
 */

static char *decode_output(const char *data, size_t len, bool text, enum sp_proc_errors errors,
			   size_t *out_len)
{
	char *out;
	size_t start = 0;
	size_t end = 0;
	size_t i;
	size_t n = 0;
	const char *reason = "";

	if (!data)
		data = "";

	if (text && errors == SP_PROC_ERRORS_REPLACE) {
		data = sp_utf8_replace(data, len);
		len = strlen(data);
	} else if (text && utf8_error((const unsigned char *)data, len, &start, &end, &reason)) {
		if (end - start == 1)
			return static_cast<char*>(sp_raise(&UnicodeDecodeError,
					"'utf-8' codec can't decode byte 0x%02x in position %zu: %s",
					(unsigned char)data[start], start, reason));

		return static_cast<char*>(sp_raise(&UnicodeDecodeError,
				"'utf-8' codec can't decode bytes in position %zu-%zu: %s", start,
				end - 1, reason));
	}

	out = static_cast<char*>(sp_alloc_atomic(len + 1));

	if (!text) {
		memcpy(out, data, len);
		*out_len = len;

		return out;
	}

	for (i = 0; i < len; i++) {
		if (data[i] == '\r') {
			out[n++] = '\n';

			if (i + 1 < len && data[i + 1] == '\n')
				i++;
		} else {
			out[n++] = data[i];
		}
	}

	out[n] = '\0';
	*out_len = n;

	return out;
}

/**
 * @brief Appends bytes to what a stream has read.
 *
 * @param s     Stream.
 * @param data  Bytes.
 * @param n     Number of bytes.
 */

static void stream_append(struct stream *s, const char *data, size_t n)
{
	if (s->pos == s->len)
		s->pos = s->len = 0;

	if (s->len + n + 1 > s->cap) {
		size_t cap = s->cap ? s->cap : 4096;
		char *grown;

		while (cap < s->len + n + 1)
			cap *= 2;

		grown = static_cast<char*>(sp_alloc_atomic(cap));

		if (s->len)
			memcpy(grown, s->data, s->len);

		s->data = grown;
		s->cap = cap;
	}

	memcpy(s->data + s->len, data, n);
	s->len += n;
}

/**
 * @brief Waits for input on a descriptor, then reads once.
 *
 * @param fd   Descriptor.
 * @param buf  Receives the bytes.
 * @param max  Size of buf.
 * @return The number of bytes, 0 at the end of the stream, -1 with a pending
 *         error.
 * @exception OSError from read(2); KeyboardInterrupt in the main thread.
 */

static ssize_t read_some(int fd, char *buf, size_t max)
{
	struct pollfd pfd = { fd, POLLIN, 0 };
	ssize_t n;

	for (;;) {
		if (on_main_thread()) {
			int ready = poll(&pfd, 1, (int)(INTERRUPT_SLICE * 1000));

			if (check_interrupt() < 0)
				return -1;

			if (ready <= 0)
				continue;
		}

		n = read(fd, buf, max);

		if (n >= 0)
			return n;

		if (errno != EINTR && errno != EAGAIN) {
			sp_raise_errno(errno, NULL);

			return -1;
		}

		if (check_interrupt() < 0)
			return -1;
	}
}

/**
 * @brief Reads one more chunk of a stream into its buffer.
 *
 * @param s  Stream, open and not at its end.
 * @return 1 when bytes were added, 0 at the end of the stream, -1 with a
 *         pending error.
 * @exception OSError, KeyboardInterrupt as read_some().
 */

static int stream_fill(struct stream *s)
{
	char chunk[READ_CHUNK];
	ssize_t n = read_some(s->fd, chunk, sizeof(chunk));

	if (n < 0)
		return -1;

	if (n == 0) {
		s->eof = true;
		close_fd(&s->fd);

		return 0;
	}

	stream_append(s, chunk, (size_t)n);

	return 1;
}

/**
 * @brief Records how the child ended.
 *
 * @param proc    Handle.
 * @param status  Status from waitpid().
 */

static void set_returncode(struct sp_popen *proc, int status)
{
	proc->returncode = WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
	proc->exited.store(true);
}

/**
 * @brief Calls waitpid() on the child, with the wait lock held.
 *
 * @param proc   Handle.
 * @param flags  0 to block until the child exits, WNOHANG to only look.
 */

static void reap(struct sp_popen *proc, int flags)
{
	int status = 0;
	pid_t rc;

	if (proc->exited.load())
		return;

	do {
		rc = waitpid(proc->pid, &status, flags);
	} while (rc < 0 && errno == EINTR);

	if (rc == proc->pid) {
		set_returncode(proc, status);
	} else if (rc < 0 && errno == ECHILD) {
		/* Someone else reaped it, or SIGCHLD is ignored: the status is lost. */

		proc->returncode = 0;
		proc->exited.store(true);
	}
}

/**
 * @brief Waits for the child to exit.
 *
 * @param proc           Handle.
 * @param dl             When to give up.
 * @param interruptible  Let Ctrl-C end the wait.
 * @return 1 when the child has exited, 0 when the deadline passed first, -1
 *         with KeyboardInterrupt pending.
 */

static int wait_child(struct sp_popen *proc, const struct deadline *dl, bool interruptible)
{
	struct pollfd pfd = { -1, POLLIN, 0 };
	int backoff = 1;
	int rc;
	int ms;

	if (proc->exited.load())
		return 1;

	if (dl->forever && !(interruptible && on_main_thread())) {
		pthread_mutex_lock(&proc->wait_lock);
		reap(proc, 0);
		pthread_mutex_unlock(&proc->wait_lock);

		return 1;
	}

	/* A pidfd wakes the wait the moment the child exits; without one, look often. */

	pfd.fd = (int)syscall(SYS_pidfd_open, proc->pid, 0);

	for (;;) {
		if (pthread_mutex_trylock(&proc->wait_lock) == 0) {
			reap(proc, WNOHANG);
			pthread_mutex_unlock(&proc->wait_lock);
		}

		if (proc->exited.load()) {
			rc = 1;
			break;
		}

		ms = slice_ms(dl);

		if (ms == -2) {
			rc = 0;
			break;
		}

		if (pfd.fd >= 0) {
			poll(&pfd, 1, ms);
		} else {
			backoff = backoff < 50 ? backoff * 2 : 50;
			poll(NULL, 0, ms >= 0 && ms < backoff ? ms : backoff);
		}

		if (interruptible && check_interrupt() < 0) {
			rc = -1;
			break;
		}
	}

	close_fd(&pfd.fd);

	return rc;
}

/**
 * @brief After a Ctrl-C, gives the child a moment to exit on the same signal.
 *
 * @param proc  Handle.
 */

static void interrupt_grace(struct sp_popen *proc)
{
	struct sp_err_state *saved;
	struct deadline dl;

	if (!sp_err_is(&KeyboardInterrupt))
		return;

	saved = sp_err_fetch();
	dl = deadline_in(SIGINT_GRACE);
	wait_child(proc, &dl, false);
	sp_err_restore(saved);
}

/**
 * @brief Reports a failure to the parent and ends the child; async-signal-safe.
 *
 * @param plan   Plan of the child.
 * @param stage  Step that failed.
 * @param err    errno of the failure.
 */

[[noreturn]] static void child_fail(const struct child_plan *plan, int stage, int err)
{
	struct spawn_failure failure = { stage, err };
	ssize_t written = write(plan->report_fd, &failure, sizeof(failure));

	(void)written;
	_exit(255);
}

/**
 * @brief Closes a range of descriptors; async-signal-safe.
 *
 * @param first   First descriptor of the range.
 * @param last    Last descriptor of the range.
 * @param max_fd  Bound of the loop used when close_range() is missing.
 */

static void close_span(int first, int last, int max_fd)
{
	int fd;

	if (first > last)
		return;

#ifdef SYS_close_range
	if (syscall(SYS_close_range, (unsigned int)first, (unsigned int)last, 0U) == 0)
		return;
#endif

	for (fd = first; fd <= last && fd < max_fd; fd++)
		close(fd);
}

/**
 * @brief Body of the child between fork and exec; async-signal-safe only.
 *
 * @param plan  What to set up and execute.
 */

[[noreturn]] static void child_main(const struct child_plan *plan)
{
	int in_fd = plan->in_fd;
	int out_fd = plan->out_fd;
	int err_fd = plan->err_fd;
	struct sigaction sa;
	int saved = 0;
	int start = 3;
	size_t i;

	for (i = 0; i < plan->pass_len; i++)
		set_cloexec(plan->pass[i], false);

	/* A source that sits on 0, 1 or 2 would be overwritten before it is used. */

	if (out_fd == 0) {
		out_fd = fcntl(out_fd, F_DUPFD_CLOEXEC, 3);

		if (out_fd < 0)
			child_fail(plan, STAGE_SETUP, errno);
	}

	while (err_fd == 0 || err_fd == 1) {
		err_fd = fcntl(err_fd, F_DUPFD_CLOEXEC, 3);

		if (err_fd < 0)
			child_fail(plan, STAGE_SETUP, errno);
	}

	/* dup2() onto itself does nothing, the close-on-exec flag included. */

	if ((in_fd == 0 && set_cloexec(0, false) < 0) || (in_fd > 0 && dup2(in_fd, 0) < 0))
		child_fail(plan, STAGE_SETUP, errno);

	if ((out_fd == 1 && set_cloexec(1, false) < 0) || (out_fd > 1 && dup2(out_fd, 1) < 0))
		child_fail(plan, STAGE_SETUP, errno);

	if ((err_fd == 2 && set_cloexec(2, false) < 0) || (err_fd > 2 && dup2(err_fd, 2) < 0))
		child_fail(plan, STAGE_SETUP, errno);

	if (plan->cwd && chdir(plan->cwd) < 0)
		child_fail(plan, STAGE_CHDIR, errno);

	/* The parent ignores these; a program expects their default action. */

	if (plan->restore_signals) {
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = SIG_DFL;
		sigaction(SIGPIPE, &sa, NULL);
		sigaction(SIGXFSZ, &sa, NULL);
	}

	/* The spawning thread may block signals; the program starts with none blocked. */

	sigemptyset(&sa.sa_mask);
	sigprocmask(SIG_SETMASK, &sa.sa_mask, NULL);

	if (plan->new_session && setsid() < 0)
		child_fail(plan, STAGE_SETUP, errno);

	if (plan->set_pgid && setpgid(0, plan->pgid) < 0)
		child_fail(plan, STAGE_SETUP, errno);

	if (plan->preexec && plan->preexec(plan->preexec_ctx) != 0)
		child_fail(plan, STAGE_PREEXEC, 0);

	if (plan->close_fds) {
		for (i = 0; i < plan->keep_len; i++) {
			if (plan->keep[i] < start)
				continue;

			close_span(start, plan->keep[i] - 1, plan->max_fd);
			start = plan->keep[i] + 1;
		}

		close_span(start, INT_MAX, plan->max_fd);
	}

	/* The first error that is not "no such file" is the one worth reporting. */

	for (i = 0; plan->candidates[i]; i++) {
		execve(plan->candidates[i], plan->argv, plan->envp);

		if (errno != ENOENT && errno != ENOTDIR && saved == 0)
			saved = errno;
	}

	child_fail(plan, STAGE_EXEC, saved ? saved : errno);
}

/**
 * @brief Lists the paths execve() is tried on for a program name.
 *
 * @param program  Program name as given.
 * @param env      Environment of the child, NULL when inherited.
 * @return A NULL-terminated array: the name itself when it has a slash, else
 *         the name under each directory of PATH.
 */

static char **exec_candidates(const char *program, const struct sp_strv *env)
{
	struct sp_strv *found = sp_strv_new();
	struct sp_strv *dirs;
	const char *path = NULL;
	size_t i;

	if (strchr(program, '/')) {
		sp_strv_push(found, program);

		return sp_strv_to_argv(found);
	}

	if (env) {
		for (i = 0; i < env->len; i++) {
			if (sp_startswith(env->items[i], "PATH="))
				path = env->items[i] + 5;
		}
	} else {
		path = getenv("PATH");
	}

	if (!path)
		path = "/bin:/usr/bin";

	dirs = sp_split(path, ":");

	for (i = 0; i < dirs->len; i++) {
		const char *dir = dirs->items[i];

		if (!*dir)
			sp_strv_push(found, program);
		else if (sp_endswith(dir, "/"))
			sp_strv_push(found, sp_cat(dir, program, NULL));
		else
			sp_strv_push(found, sp_cat(dir, "/", program, NULL));
	}

	return sp_strv_to_argv(found);
}

/**
 * @brief Closes the pipes of a handle when it is collected.
 *
 * @param obj  The struct sp_popen.
 * @param ctx  Unused.
 */

static void popen_finalize(void *obj, void *ctx)
{
	(void)ctx;
	sp_popen_close(static_cast<sp_popen*>(obj));
}

/**
 * @brief Prepares one standard stream of the child.
 *
 * @param mode     Where the stream goes.
 * @param user_fd  Descriptor for SP_PROC_FD.
 * @param output   true for stdout and stderr, false for stdin.
 * @param pipe_fds Receives both ends of the pipe made for SP_PROC_PIPE.
 * @param devnull  Descriptor on /dev/null, opened on first use.
 * @param child_fd Receives the descriptor the child puts on the stream.
 * @return 0, or -1 with errno set.
 */

static int plan_stream(enum sp_proc_stdio mode, int user_fd, bool output, int pipe_fds[2],
		       int *devnull, int *child_fd)
{
	switch (mode) {
	case SP_PROC_PIPE:
		if (pipe2(pipe_fds, O_CLOEXEC) < 0)
			return -1;

		*child_fd = pipe_fds[output ? 1 : 0];
		break;
	case SP_PROC_DEVNULL:
		if (*devnull < 0)
			*devnull = open("/dev/null", O_RDWR | O_CLOEXEC);

		if (*devnull < 0)
			return -1;

		*child_fd = *devnull;
		break;
	case SP_PROC_FD:
		*child_fd = user_fd;
		break;
	default:
		*child_fd = -1;
		break;
	}

	return 0;
}

/**
 * @brief Starts a child process.
 *
 * @param argv  Program and arguments.
 * @param opts  Options, never NULL.
 * @return The handle; NULL with a pending error.
 * @exception OSError, SubprocessError, ValueError as sp_popen_new().
 */

static struct sp_popen *spawn(const struct sp_strv *argv, const struct sp_proc_opts *opts)
{
	enum sp_proc_stdio out_mode = opts->stdout_mode;
	enum sp_proc_stdio err_mode = opts->stderr_mode;
	struct child_plan plan;
	struct spawn_failure failure = { 0, 0 };
	struct sp_strv *args;
	struct sp_popen *proc;
	int to_child[2] = { -1, -1 };
	int from_out[2] = { -1, -1 };
	int from_err[2] = { -1, -1 };
	int report[2] = { -1, -1 };
	int devnull = -1;
	int *keep;
	size_t got = 0;
	size_t i;
	size_t j;
	ssize_t n;
	pid_t pid;
	int err;

	if (!argv || !argv->len)
		return static_cast<sp_popen*>(sp_raise(&IndexError, "list index out of range"));

	if (opts->capture_output) {
		if (out_mode != SP_PROC_INHERIT || err_mode != SP_PROC_INHERIT)
			return static_cast<sp_popen*>(sp_raise(&ValueError, "stdout and stderr arguments may not be "
						     "used with capture_output."));

		out_mode = err_mode = SP_PROC_PIPE;
	}

	if (opts->stdin_mode == SP_PROC_STDOUT || out_mode == SP_PROC_STDOUT)
		return static_cast<sp_popen*>(sp_raise(&ValueError, "STDOUT is only valid for stderr"));

	args = sp_strv_new();

	if (opts->shell) {
		sp_strv_push(args, "/bin/sh");
		sp_strv_push(args, "-c");
	}

	sp_strv_extend(args, argv);

	memset(&plan, 0, sizeof(plan));
	plan.argv = sp_strv_to_argv(args);
	plan.envp = opts->env ? sp_strv_to_argv(opts->env) : environ;
	plan.candidates = exec_candidates(args->items[0], opts->env);
	plan.cwd = opts->cwd;
	plan.pass = opts->pass_fds;
	plan.pass_len = opts->pass_fds_len;
	plan.max_fd = (int)sysconf(_SC_OPEN_MAX);
	plan.close_fds = !opts->keep_fds;
	plan.restore_signals = !opts->keep_signals;
	plan.new_session = opts->start_new_session;
	plan.set_pgid = opts->set_process_group;
	plan.pgid = opts->process_group;
	plan.preexec = opts->preexec;
	plan.preexec_ctx = opts->preexec_ctx;

	if (plan_stream(opts->stdin_mode, opts->stdin_fd, false, to_child, &devnull, &plan.in_fd) < 0 ||
	    plan_stream(out_mode, opts->stdout_fd, true, from_out, &devnull, &plan.out_fd) < 0 ||
	    plan_stream(err_mode, opts->stderr_fd, true, from_err, &devnull, &plan.err_fd) < 0 ||
	    pipe2(report, O_CLOEXEC) < 0) {
		err = errno;
		goto fail;
	}

	if (err_mode == SP_PROC_STDOUT)
		plan.err_fd = plan.out_fd >= 0 ? plan.out_fd : 1;

	/* The report pipe must not sit where the child's standard streams go. */

	if (report[1] < 3) {
		int moved = fcntl(report[1], F_DUPFD_CLOEXEC, 3);

		if (moved < 0) {
			err = errno;
			goto fail;
		}

		close(report[1]);
		report[1] = moved;
	}

	plan.report_fd = report[1];

	/* Sorted, so the child closes the gaps between them in order. */

	keep = SP_NEW_N(int, opts->pass_fds_len + 1);
	keep[0] = report[1];

	for (i = 0; i < opts->pass_fds_len; i++) {
		for (j = i + 1; j > 0 && keep[j - 1] > opts->pass_fds[i]; j--)
			keep[j] = keep[j - 1];

		keep[j] = opts->pass_fds[i];
	}

	plan.keep = keep;
	plan.keep_len = opts->pass_fds_len + 1;

	pid = fork();

	if (pid == 0)
		child_main(&plan);

	err = errno;
	close_fd(&to_child[0]);
	close_fd(&from_out[1]);
	close_fd(&from_err[1]);
	close_fd(&devnull);
	close_fd(&report[1]);

	if (pid < 0)
		goto fail;

	/* The pipe closes without a byte when the exec succeeds. */

	while (got < sizeof(failure)) {
		n = read(report[0], (char *)&failure + got, sizeof(failure) - got);

		if (n < 0 && errno == EINTR)
			continue;

		if (n <= 0)
			break;

		got += (size_t)n;
	}

	close_fd(&report[0]);

	if (got == sizeof(failure)) {
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;

		close_fd(&to_child[1]);
		close_fd(&from_out[0]);
		close_fd(&from_err[0]);

		switch (failure.stage) {
		case STAGE_EXEC:
			return static_cast<sp_popen*>(sp_raise_errno(failure.err, args->items[0]));
		case STAGE_CHDIR:
			return static_cast<sp_popen*>(sp_raise_errno(failure.err, opts->cwd));
		case STAGE_PREEXEC:
			return static_cast<sp_popen*>(sp_raise(&SubprocessError, "Exception occurred in preexec_fn."));
		default:
			return static_cast<sp_popen*>(sp_raise_errno(failure.err, NULL));
		}
	}

	proc = SP_NEW(struct sp_popen);
	proc->args = args;
	proc->cmd = opts->shell && argv->len == 1 ? argv->items[0] : list_repr(argv);
	proc->pid = pid;
	pthread_mutex_init(&proc->wait_lock, NULL);
	proc->stdin_fd = to_child[1];
	proc->out.fd = from_out[0];
	proc->out.piped = from_out[0] >= 0;
	proc->err.fd = from_err[0];
	proc->err.piped = from_err[0] >= 0;
	proc->text = opts->text;
	proc->errors = opts->errors;
	sp_set_finalizer(proc, popen_finalize, NULL);

	return proc;

fail:
	close_fd(&to_child[0]);
	close_fd(&to_child[1]);
	close_fd(&from_out[0]);
	close_fd(&from_out[1]);
	close_fd(&from_err[0]);
	close_fd(&from_err[1]);
	close_fd(&report[0]);
	close_fd(&report[1]);
	close_fd(&devnull);

	return static_cast<sp_popen*>(sp_raise_errno(err, NULL));
}

/**
 * @brief Builds the result of a communicate().
 *
 * @param proc       Handle.
 * @param timed_out  The deadline passed before the child was done.
 * @param timeout    Timeout that applied, or SP_NO_TIMEOUT.
 * @return The result; NULL with a pending error.
 * @exception UnicodeDecodeError in strict text mode.
 */

static struct sp_proc_result *make_result(struct sp_popen *proc, bool timed_out, double timeout)
{
	struct sp_proc_result *result = SP_NEW(struct sp_proc_result);
	bool text = proc->text && !timed_out;

	result->args = proc->args;
	result->cmd = proc->cmd;
	result->returncode = proc->returncode;
	result->timed_out = timed_out;
	result->timeout = no_limit(timeout) ? 0 : timeout;

	if (proc->out.piped) {
		result->out = decode_output(proc->out.len ? proc->out.data + proc->out.pos : NULL,
					    proc->out.len - proc->out.pos, text, proc->errors,
					    &result->out_len);

		if (!result->out)
			return NULL;
	}

	if (proc->err.piped) {
		result->err = decode_output(proc->err.len ? proc->err.data + proc->err.pos : NULL,
					    proc->err.len - proc->err.pos, text, proc->errors,
					    &result->err_len);

		if (!result->err)
			return NULL;
	}

	return result;
}

/**
 * @brief Attributes of CalledProcessError and TimeoutExpired.
 *
 * @param result  Result the error is about.
 * @return The payload dict.
 */

static sp_val *error_payload(const struct sp_proc_result *result)
{
	const char *out = result->out;
	const char *err = result->err;

	/* A timeout reports a stream that gave nothing as None, not as "". */

	if (result->timed_out && !result->out_len)
		out = NULL;

	if (result->timed_out && !result->err_len)
		err = NULL;

	return spv_dict_of("cmd", spv_from_strv(result->args),
			   "returncode", spv_int(result->returncode),
			   "output", spv_str(out),
			   "stdout", spv_str(out),
			   "stderr", spv_str(err),
			   "timeout", spv_float(result->timeout),
			   "result", spv_ptr((void *)result, "sp_proc_result"), NULL);
}

/**
 * @brief Writes the next piece of the input to the child's stdin.
 *
 * A child that stopped reading is not an error: the rest is dropped.
 *
 * @param proc  Handle whose stdin is ready for writing.
 */

static void write_input(struct sp_popen *proc)
{
	size_t left = proc->input_len - proc->input_off;
	ssize_t n = write(proc->stdin_fd, proc->input + proc->input_off,
			  left < PIPE_BUF ? left : PIPE_BUF);

	if (n < 0) {
		if (errno == EINTR || errno == EAGAIN)
			return;

		proc->input_off = proc->input_len;
	} else {
		proc->input_off += (size_t)n;
	}

	if (proc->input_off >= proc->input_len)
		close_fd(&proc->stdin_fd);
}

/**
 * @brief Moves data through the pipes until they are all done.
 *
 * @param proc  Handle.
 * @param dl    When to give up.
 * @return 1 when the input is written and both outputs are at their end, 0
 *         when the deadline passed first, -1 with a pending error.
 * @exception OSError from poll(2) or read(2); KeyboardInterrupt in the main thread.
 */

static int pump(struct sp_popen *proc, const struct deadline *dl)
{
	char chunk[READ_CHUNK];

	for (;;) {
		struct pollfd pfds[3];
		struct stream *streams[3];
		int count = 0;
		int ready;
		int ms;
		int i;

		if (proc->stdin_fd >= 0 && proc->input_off < proc->input_len) {
			pfds[count].fd = proc->stdin_fd;
			pfds[count].events = POLLOUT;
			streams[count++] = NULL;
		}

		if (proc->out.fd >= 0 && !proc->out.eof) {
			pfds[count].fd = proc->out.fd;
			pfds[count].events = POLLIN;
			streams[count++] = &proc->out;
		}

		if (proc->err.fd >= 0 && !proc->err.eof) {
			pfds[count].fd = proc->err.fd;
			pfds[count].events = POLLIN;
			streams[count++] = &proc->err;
		}

		if (!count)
			return 1;

		ms = slice_ms(dl);

		if (ms == -2)
			return 0;

		ready = poll(pfds, (nfds_t)count, ms);

		if (check_interrupt() < 0)
			return -1;

		if (ready < 0) {
			if (errno == EINTR)
				continue;

			sp_raise_errno(errno, NULL);

			return -1;
		}

		for (i = 0; i < count; i++) {
			struct stream *s = streams[i];
			ssize_t n;

			if (!pfds[i].revents)
				continue;

			if (!s) {
				write_input(proc);
				continue;
			}

			n = read(s->fd, chunk, sizeof(chunk));

			if (n > 0) {
				stream_append(s, chunk, (size_t)n);
			} else if (n == 0) {
				s->eof = true;
				close_fd(&s->fd);
			} else if (errno != EINTR && errno != EAGAIN) {
				sp_raise_errno(errno, NULL);

				return -1;
			}
		}
	}
}

/**
 * @brief Kills and reaps a child nobody will wait for, keeping the pending error.
 *
 * @param proc  Handle.
 */

static void abandon(struct sp_popen *proc)
{
	struct sp_err_state *saved = sp_err_fetch();
	struct deadline forever = { true, 0 };

	sp_popen_kill(proc);
	wait_child(proc, &forever, false);
	sp_popen_close(proc);
	sp_err_clear();
	sp_err_restore(saved);
}

/**
 * @brief Runs a command and waits for it: subprocess.run(argv, ...).
 *
 * On timeout the child is killed and reaped, and the result comes back with
 * timed_out set, the partial output and the return code of the killed child;
 * nothing is raised unless opts->raise_timeout is set. On Ctrl-C the child
 * is killed and reaped too.
 *
 * A program name without a slash is searched in the PATH of opts->env when
 * one is given, else of the current environment, else in /bin:/usr/bin.
 *
 * @param argv  Program and arguments.
 * @param opts  Options; NULL for the defaults.
 * @return The result; NULL with a pending error.
 * @exception FileNotFoundError, PermissionError, OSError when the program
 *            cannot be executed or opts->cwd cannot be entered; the message
 *            names the program, or the directory.
 * @exception CalledProcessError with opts->check, on a non-zero return code.
 * @exception TimeoutExpired with opts->raise_timeout.
 * @exception UnicodeDecodeError in strict text mode.
 * @exception ValueError when the options contradict each other.
 * @exception KeyboardInterrupt in the main thread.
 */

struct sp_proc_result *sp_proc_run(const struct sp_strv *argv, const struct sp_proc_opts *opts)
{
	struct sp_proc_opts o;
	struct sp_proc_result *result;
	struct sp_popen *proc;
	double timeout;

	if (opts)
		o = *opts;
	else
		memset(&o, 0, sizeof(o));

	timeout = o.timeout > 0 ? o.timeout : SP_NO_TIMEOUT;

	if (o.input) {
		if (o.stdin_mode != SP_PROC_INHERIT)
			return static_cast<sp_proc_result*>(sp_raise(&ValueError,
					"stdin and input arguments may not both be used."));

		o.stdin_mode = SP_PROC_PIPE;
	}

	proc = spawn(argv, &o);

	if (!proc)
		return NULL;

	result = sp_popen_communicate(proc, o.input, o.input_len, timeout);

	if (!result) {
		abandon(proc);

		return NULL;
	}

	if (result->timed_out) {
		abandon(proc);
		result->returncode = proc->returncode;

		if (o.raise_timeout)
			return static_cast<sp_proc_result*>(sp_proc_raise_timeout(result));

		return result;
	}

	sp_popen_close(proc);

	if (o.check && sp_proc_check_returncode(result) < 0)
		return NULL;

	return result;
}

/**
 * @brief Runs a command and returns its stdout: subprocess.check_output(argv, ...).
 *
 * stdout is captured whatever the options say; a non-zero return code and a
 * timeout are both raised.
 *
 * @param argv  Program and arguments.
 * @param opts  Options; NULL for the defaults.
 * @return The captured stdout; NULL with a pending error.
 * @exception CalledProcessError on a non-zero return code.
 * @exception TimeoutExpired when opts->timeout passes.
 * @exception OSError and the others of sp_proc_run().
 */

char *sp_proc_check_output(const struct sp_strv *argv, const struct sp_proc_opts *opts)
{
	struct sp_proc_opts o;
	struct sp_proc_result *result;

	if (opts)
		o = *opts;
	else
		memset(&o, 0, sizeof(o));

	if (!o.capture_output)
		o.stdout_mode = SP_PROC_PIPE;

	o.check = true;
	o.raise_timeout = true;
	result = sp_proc_run(argv, &o);

	return result ? result->out : NULL;
}

/**
 * @brief Raises CalledProcessError when a result has a non-zero return code:
 *        CompletedProcess.check_returncode().
 *
 * @param result  Result of a finished command.
 * @return 0, or -1 with a pending error.
 * @exception CalledProcessError "Command '...' returned non-zero exit status N."
 *            or "Command '...' died with <Signals.SIGKILL: 9>.".
 */

int sp_proc_check_returncode(const struct sp_proc_result *result)
{
	sp_val *payload;
	const char *name;

	if (!result->returncode)
		return 0;

	payload = error_payload(result);

	if (result->returncode > 0) {
		sp_raise_with(&CalledProcessError, payload,
			      "Command '%s' returned non-zero exit status %d.", result->cmd,
			      result->returncode);

		return -1;
	}

	name = sp_signal_name(-result->returncode);

	if (name)
		sp_raise_with(&CalledProcessError, payload, "Command '%s' died with <Signals.%s: %d>.",
			      result->cmd, name, -result->returncode);
	else
		sp_raise_with(&CalledProcessError, payload,
			      "Command '%s' died with unknown signal %d.", result->cmd,
			      -result->returncode);

	return -1;
}

/**
 * @brief Raises TimeoutExpired for a result that timed out.
 *
 * The message is "Command '...' timed out after N seconds"; a whole number
 * of seconds is written without a fraction.
 *
 * @param result  Result with timed_out set.
 * @return Always NULL, with the error pending.
 * @exception TimeoutExpired always.
 */

void *sp_proc_raise_timeout(const struct sp_proc_result *result)
{
	double timeout = result->timeout;
	const char *seconds;

	if (timeout > -1e15 && timeout < 1e15 && (double)(long long)timeout == timeout)
		seconds = sp_fmt("%lld", (long long)timeout);
	else
		seconds = sp_float_repr(timeout);

	return sp_raise_with(&TimeoutExpired, error_payload(result),
			     "Command '%s' timed out after %s seconds", result->cmd, seconds);
}

/**
 * @brief Result carried by a pending CalledProcessError or TimeoutExpired.
 *
 * @return The result (exc.stdout is its out, exc.stderr its err); NULL when
 *         no such error is pending.
 */

struct sp_proc_result *sp_proc_err_result(void)
{
	if (!sp_err_is(&CalledProcessError) && !sp_err_is(&TimeoutExpired))
		return NULL;

	return static_cast<sp_proc_result*>(spv_as_ptr(spv_get(sp_err_payload(), "result")));
}

/**
 * @brief Starts a child without waiting for it: subprocess.Popen(argv, ...).
 *
 * The input, timeout, check and raise_timeout options are ignored here. The
 * pipes are closed when the handle is collected, but a child must be reaped
 * with sp_popen_wait(), sp_popen_poll() or sp_popen_communicate().
 *
 * @param argv  Program and arguments.
 * @param opts  Options; NULL for the defaults.
 * @return The handle; NULL with a pending error.
 * @exception FileNotFoundError, PermissionError, OSError as sp_proc_run().
 * @exception SubprocessError when the pre-exec callback refuses.
 * @exception ValueError when the options contradict each other.
 */

struct sp_popen *sp_popen_new(const struct sp_strv *argv, const struct sp_proc_opts *opts)
{
	struct sp_proc_opts o;

	if (opts)
		o = *opts;
	else
		memset(&o, 0, sizeof(o));

	return spawn(argv, &o);
}

/**
 * @brief Process id of the child.
 *
 * @param proc  Handle.
 * @return The pid.
 */

pid_t sp_popen_pid(const struct sp_popen *proc)
{
	return proc->pid;
}

/**
 * @brief The command the child was started with.
 *
 * @param proc  Handle.
 * @return Program and arguments, the shell included when one was asked for.
 */

const struct sp_strv *sp_popen_args(const struct sp_popen *proc)
{
	return proc->args;
}

/**
 * @brief Checks whether the child has exited, without waiting: proc.poll().
 *
 * @param proc  Handle.
 * @return true once the child has exited (`poll() is not None`); its code is
 *         then sp_popen_returncode().
 */

bool sp_popen_poll(struct sp_popen *proc)
{
	if (!proc->exited.load() && pthread_mutex_trylock(&proc->wait_lock) == 0) {
		reap(proc, WNOHANG);
		pthread_mutex_unlock(&proc->wait_lock);
	}

	return proc->exited.load();
}

/**
 * @brief Return code of the child: proc.returncode.
 *
 * @param proc  Handle.
 * @return The code once a poll, wait or communicate has seen the child exit;
 *         0 before that, so test sp_popen_poll() first.
 */

int sp_popen_returncode(const struct sp_popen *proc)
{
	return proc->exited.load() ? proc->returncode : 0;
}

/**
 * @brief Waits for the child to exit: proc.wait(timeout).
 *
 * @param proc     Handle.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when the child has exited; false when the timeout passed
 *         first (where TimeoutExpired would be raised) or with a pending error.
 * @exception KeyboardInterrupt in the main thread.
 */

bool sp_popen_wait(struct sp_popen *proc, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	int rc = wait_child(proc, &dl, true);

	if (rc < 0)
		interrupt_grace(proc);

	return rc == 1;
}

/**
 * @brief Feeds stdin, reads the pipes to their end and waits:
 *        proc.communicate(input, timeout).
 *
 * Both pipes are read together, so a child that fills one cannot block. When
 * the timeout passes, the result has timed_out set and holds what was read so
 * far; nothing is lost, and calling again goes on from there. stdin is closed
 * once the input is written, or at once when there is none.
 *
 * @param proc       Handle.
 * @param input      Bytes for stdin; NULL for none. Only the first call may
 *                   give some.
 * @param input_len  Length of input; 0 means strlen(input).
 * @param timeout    Seconds to wait, or SP_NO_TIMEOUT.
 * @return The result; NULL with a pending error.
 * @exception ValueError "Cannot send input after starting communication".
 * @exception UnicodeDecodeError in strict text mode.
 * @exception KeyboardInterrupt in the main thread; the child is left running.
 */

struct sp_proc_result *sp_popen_communicate(struct sp_popen *proc, const char *input,
					    size_t input_len, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	struct sp_proc_result *result;
	int rc;

	if (proc->communicating && input)
		return static_cast<sp_proc_result*>(sp_raise(&ValueError, "Cannot send input after starting communication"));

	if (!proc->communicating) {
		proc->communicating = true;

		if (proc->stdin_fd >= 0 && input) {
			char *kept;

			if (!input_len)
				input_len = strlen(input);

			kept = static_cast<char*>(sp_alloc_atomic(input_len + 1));
			memcpy(kept, input, input_len);
			proc->input = kept;
			proc->input_len = input_len;
		}

		if (!proc->input_len)
			close_fd(&proc->stdin_fd);
	}

	rc = pump(proc, &dl);

	if (rc > 0)
		rc = wait_child(proc, &dl, true);

	if (rc < 0) {
		interrupt_grace(proc);

		return NULL;
	}

	if (rc == 0)
		return make_result(proc, true, timeout);

	result = make_result(proc, false, timeout);

	if (!result)
		return NULL;

	/* Handed out: a later call must not return the same bytes again. */

	proc->out.pos = proc->out.len;
	proc->err.pos = proc->err.len;
	sp_popen_close(proc);

	return result;
}

/**
 * @brief Sends a signal to the child: proc.send_signal(sig).
 *
 * Does nothing when the child has already exited.
 *
 * @param proc  Handle.
 * @param sig   Signal number.
 * @return 0, or -1 with a pending error.
 * @exception PermissionError, OSError from kill(2).
 */

int sp_popen_send_signal(struct sp_popen *proc, int sig)
{
	if (sp_popen_poll(proc))
		return 0;

	if (kill(proc->pid, sig) < 0 && errno != ESRCH) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Sends SIGTERM to the child: proc.terminate().
 *
 * @param proc  Handle.
 * @return 0, or -1 with a pending error.
 * @exception OSError from kill(2).
 */

int sp_popen_terminate(struct sp_popen *proc)
{
	return sp_popen_send_signal(proc, SIGTERM);
}

/**
 * @brief Sends SIGKILL to the child: proc.kill().
 *
 * @param proc  Handle.
 * @return 0, or -1 with a pending error.
 * @exception OSError from kill(2).
 */

int sp_popen_kill(struct sp_popen *proc)
{
	return sp_popen_send_signal(proc, SIGKILL);
}

/**
 * @brief Signals the process group the child leads: os.killpg(proc.pid, sig).
 *
 * For a child started with start_new_session or a process group of its own.
 *
 * @param proc  Handle.
 * @param sig   Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError when the group is gone; PermissionError, OSError.
 */

int sp_popen_killpg(struct sp_popen *proc, int sig)
{
	return sp_killpg(proc->pid, sig);
}

/**
 * @brief Descriptor of the pipe to the child's stdin: proc.stdin.fileno().
 *
 * @param proc  Handle.
 * @return The descriptor; -1 when stdin is not a pipe or was closed.
 */

int sp_popen_stdin_fd(const struct sp_popen *proc)
{
	return proc->stdin_fd;
}

/**
 * @brief Descriptor of the pipe from the child's stdout: proc.stdout.fileno().
 *
 * @param proc  Handle.
 * @return The descriptor; -1 when stdout is not a pipe or was closed.
 */

int sp_popen_stdout_fd(const struct sp_popen *proc)
{
	return proc->out.fd;
}

/**
 * @brief Descriptor of the pipe from the child's stderr: proc.stderr.fileno().
 *
 * @param proc  Handle.
 * @return The descriptor; -1 when stderr is not a pipe or was closed.
 */

int sp_popen_stderr_fd(const struct sp_popen *proc)
{
	return proc->err.fd;
}

/**
 * @brief Writes all the bytes to the child's stdin: proc.stdin.write() and flush().
 *
 * @param proc  Handle.
 * @param data  Bytes.
 * @param len   Number of bytes; 0 means strlen(data).
 * @return 0, or -1 with a pending error.
 * @exception BrokenPipeError when the child no longer reads.
 * @exception ValueError "write to closed file" when stdin is not an open pipe.
 * @exception KeyboardInterrupt in the main thread.
 */

int sp_popen_stdin_write(struct sp_popen *proc, const char *data, size_t len)
{
	if (proc->stdin_fd < 0)
		return SP_RAISE_INT(&ValueError, "write to closed file");

	if (!len)
		len = strlen(data);

	return sp_proc_fd_write(proc->stdin_fd, data, len);
}

/**
 * @brief Closes the pipe to the child's stdin: proc.stdin.close().
 *
 * @param proc  Handle.
 */

void sp_popen_stdin_close(struct sp_popen *proc)
{
	close_fd(&proc->stdin_fd);
}

/**
 * @brief Checks that a stream can be read from.
 *
 * @param s  Stream.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when the stream is not a pipe or was closed.
 */

static int stream_check(const struct stream *s)
{
	if (!s->piped)
		return SP_RAISE_INT(&ValueError, "the stream is not a pipe");

	if (s->closed)
		return SP_RAISE_INT(&ValueError, "I/O operation on closed file.");

	return 0;
}

/**
 * @brief Reads one line of a stream.
 *
 * @param proc  Handle the stream belongs to.
 * @param s     Stream.
 * @return The line; NULL at the end of the stream, or with a pending error.
 * @exception ValueError, UnicodeDecodeError, OSError, KeyboardInterrupt.
 */

static char *stream_readline(struct sp_popen *proc, struct stream *s)
{
	size_t scan = s->pos;
	size_t end = 0;
	size_t len;
	char *line;
	int rc;

	if (stream_check(s) < 0)
		return NULL;

	for (;;) {
		bool found = false;

		for (; scan < s->len && !found; scan++) {
			char c = s->data[scan];

			if (c == '\n') {
				end = scan + 1;
				found = true;
			} else if (c == '\r' && proc->text) {
				/* Whether "\n" follows is only known once the next byte is here. */

				if (scan + 1 < s->len)
					end = scan + 1 + (s->data[scan + 1] == '\n');
				else if (s->eof)
					end = scan + 1;
				else
					break;

				found = true;
			}
		}

		if (!found && s->eof) {
			if (s->pos == s->len)
				return NULL;

			end = s->len;
			found = true;
		}

		if (found) {
			line = decode_output(s->data + s->pos, end - s->pos, proc->text,
					     proc->errors, &len);
			s->pos = end;

			return line;
		}

		/* Filling may move the unread bytes to the start of the buffer. */

		scan -= s->pos;
		rc = stream_fill(s);

		if (rc < 0)
			return NULL;

		scan += s->pos;
	}
}

/**
 * @brief Returns what a stream has ready, reading once when it has nothing.
 *
 * @param s    Stream.
 * @param max  Most bytes to return.
 * @param len  Receives the number of bytes.
 * @return The bytes; NULL with a pending error.
 * @exception ValueError, OSError, KeyboardInterrupt.
 */

static char *stream_read(struct stream *s, size_t max, size_t *len)
{
	size_t n;
	char *out;

	if (stream_check(s) < 0)
		return NULL;

	if (s->pos == s->len && !s->eof && stream_fill(s) < 0)
		return NULL;

	n = s->len - s->pos;

	if (n > max)
		n = max;

	out = static_cast<char*>(sp_alloc_atomic(n + 1));

	if (n)
		memcpy(out, s->data + s->pos, n);

	s->pos += n;

	if (len)
		*len = n;

	return out;
}

/**
 * @brief Closes a stream on behalf of the caller.
 *
 * @param s  Stream.
 */

static void stream_close(struct stream *s)
{
	close_fd(&s->fd);
	s->closed = true;
}

/**
 * @brief Reads one line of the child's stdout: proc.stdout.readline().
 *
 * The line keeps its newline. In text mode it is decoded, and "\r\n" or a
 * lone "\r" ends a line and is returned as "\n".
 *
 * @param proc  Handle.
 * @return The line; NULL without a pending error at the end of the stream,
 *         NULL with one on failure.
 * @exception ValueError when stdout is not an open pipe.
 * @exception UnicodeDecodeError in strict text mode.
 * @exception OSError from read(2); KeyboardInterrupt in the main thread.
 */

char *sp_popen_stdout_readline(struct sp_popen *proc)
{
	return stream_readline(proc, &proc->out);
}

/**
 * @brief Reads one line of the child's stderr: proc.stderr.readline().
 *
 * @param proc  Handle.
 * @return As sp_popen_stdout_readline().
 * @exception ValueError, UnicodeDecodeError, OSError, KeyboardInterrupt.
 */

char *sp_popen_stderr_readline(struct sp_popen *proc)
{
	return stream_readline(proc, &proc->err);
}

/**
 * @brief Reads what the child's stdout has ready: os.read(proc.stdout.fileno(), max).
 *
 * Waits for the first byte, then returns without waiting for more. The bytes
 * are never decoded.
 *
 * @param proc  Handle.
 * @param max   Most bytes to return.
 * @param len   Receives the number of bytes; 0 at the end of the stream.
 * @return The bytes, NUL-terminated; NULL with a pending error.
 * @exception ValueError when stdout is not an open pipe.
 * @exception OSError from read(2); KeyboardInterrupt in the main thread.
 */

char *sp_popen_stdout_read(struct sp_popen *proc, size_t max, size_t *len)
{
	return stream_read(&proc->out, max, len);
}

/**
 * @brief Reads what the child's stderr has ready.
 *
 * @param proc  Handle.
 * @param max   Most bytes to return.
 * @param len   Receives the number of bytes; 0 at the end of the stream.
 * @return As sp_popen_stdout_read().
 * @exception ValueError, OSError, KeyboardInterrupt.
 */

char *sp_popen_stderr_read(struct sp_popen *proc, size_t max, size_t *len)
{
	return stream_read(&proc->err, max, len);
}

/**
 * @brief Closes the pipe from the child's stdout: proc.stdout.close().
 *
 * @param proc  Handle.
 */

void sp_popen_stdout_close(struct sp_popen *proc)
{
	stream_close(&proc->out);
}

/**
 * @brief Closes the pipe from the child's stderr: proc.stderr.close().
 *
 * @param proc  Handle.
 */

void sp_popen_stderr_close(struct sp_popen *proc)
{
	stream_close(&proc->err);
}

/**
 * @brief Closes every pipe of the handle; the child is neither signalled nor reaped.
 *
 * @param proc  Handle.
 */

void sp_popen_close(struct sp_popen *proc)
{
	close_fd(&proc->stdin_fd);
	close_fd(&proc->out.fd);
	close_fd(&proc->err.fd);
}

/**
 * @brief Sends a signal to a process: os.kill(pid, sig).
 *
 * Signal 0 only tests that the process exists.
 *
 * @param pid  Process id.
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError, PermissionError, OSError.
 */

int sp_kill(pid_t pid, int sig)
{
	if (kill(pid, sig) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Sends a signal to a process group: os.killpg(pgid, sig).
 *
 * @param pgid  Process group id.
 * @param sig   Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError, PermissionError, OSError.
 */

int sp_killpg(pid_t pgid, int sig)
{
	if (killpg(pgid, sig) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Opens a descriptor that designates a process: os.pidfd_open(pid).
 *
 * The descriptor becomes readable when the process exits and is closed with
 * close(2).
 *
 * @param pid  Process id.
 * @return The descriptor, or -1 with a pending error.
 * @exception ProcessLookupError, OSError.
 */

int sp_proc_pidfd_open(pid_t pid)
{
	int fd = (int)syscall(SYS_pidfd_open, pid, 0);

	if (fd < 0)
		sp_raise_errno(errno, NULL);

	return fd;
}

/**
 * @brief Signals the process behind a pidfd: signal.pidfd_send_signal(pidfd, sig).
 *
 * @param pidfd  Descriptor from sp_proc_pidfd_open().
 * @param sig    Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError when the process has exited; OSError.
 */

int sp_proc_pidfd_send_signal(int pidfd, int sig)
{
	if (syscall(SYS_pidfd_send_signal, pidfd, sig, NULL, 0) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Creates a pipe whose two ends are close-on-exec: os.pipe().
 *
 * An end meant for a child goes in the pass_fds option.
 *
 * @param read_fd   Receives the reading end.
 * @param write_fd  Receives the writing end.
 * @return 0, or -1 with a pending error.
 * @exception OSError from pipe2(2).
 */

int sp_proc_pipe(int *read_fd, int *write_fd)
{
	int fds[2];

	if (pipe2(fds, O_CLOEXEC) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	*read_fd = fds[0];
	*write_fd = fds[1];

	return 0;
}

/**
 * @brief Duplicates a descriptor, close-on-exec: os.dup(fd).
 *
 * @param fd  Descriptor.
 * @return The new descriptor, or -1 with a pending error.
 * @exception OSError from fcntl(2).
 */

int sp_proc_dup(int fd)
{
	int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);

	if (copy < 0)
		sp_raise_errno(errno, NULL);

	return copy;
}

/**
 * @brief Makes fd2 a duplicate of fd, inheritable: os.dup2(fd, fd2).
 *
 * Flush the stdio stream behind fd2 first when it has one.
 *
 * @param fd   Descriptor to duplicate.
 * @param fd2  Descriptor to replace.
 * @return fd2, or -1 with a pending error.
 * @exception OSError from dup2(2).
 */

int sp_proc_dup2(int fd, int fd2)
{
	int rc;

	do {
		rc = dup2(fd, fd2);
	} while (rc < 0 && errno == EINTR);

	if (rc < 0)
		sp_raise_errno(errno, NULL);

	return rc;
}

/**
 * @brief Waits until a descriptor can be read: select.select([fd], [], [], timeout).
 *
 * The end of a stream and a pidfd whose process has exited count as readable.
 *
 * @param fd       Descriptor.
 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
 * @return true when fd is readable; false on timeout or with a pending error.
 * @exception OSError from poll(2); KeyboardInterrupt in the main thread.
 */

bool sp_proc_fd_readable(int fd, double timeout)
{
	struct deadline dl = deadline_in(timeout);
	struct pollfd pfd = { fd, POLLIN, 0 };

	for (;;) {
		int ms = slice_ms(&dl);
		int ready = poll(&pfd, 1, ms == -2 ? 0 : ms);

		if (ready > 0)
			return true;

		if (ready < 0 && errno != EINTR) {
			sp_raise_errno(errno, NULL);

			return false;
		}

		if (check_interrupt() < 0 || ms == -2)
			return false;
	}
}

/**
 * @brief Reads once from a descriptor: os.read(fd, max).
 *
 * @param fd   Descriptor.
 * @param max  Most bytes to return.
 * @param len  Receives the number of bytes; 0 at the end of the stream.
 * @return The bytes, NUL-terminated; NULL with a pending error.
 * @exception OSError from read(2); KeyboardInterrupt in the main thread.
 */

char *sp_proc_fd_read(int fd, size_t max, size_t *len)
{
	char *buf = static_cast<char*>(sp_alloc_atomic(max + 1));
	ssize_t n = read_some(fd, buf, max);

	if (n < 0)
		return NULL;

	buf[n] = '\0';

	if (len)
		*len = (size_t)n;

	return buf;
}

/**
 * @brief Writes all the bytes to a descriptor: os.write(fd, data) until done.
 *
 * @param fd    Descriptor.
 * @param data  Bytes.
 * @param len   Number of bytes.
 * @return 0, or -1 with a pending error.
 * @exception BrokenPipeError, OSError from write(2); KeyboardInterrupt in the
 *            main thread.
 */

int sp_proc_fd_write(int fd, const char *data, size_t len)
{
	size_t done = 0;

	while (done < len) {
		ssize_t n = write(fd, data + done, len - done);

		if (n >= 0) {
			done += (size_t)n;
			continue;
		}

		if (errno == EAGAIN) {
			struct pollfd pfd = { fd, POLLOUT, 0 };

			poll(&pfd, 1, (int)(INTERRUPT_SLICE * 1000));
		} else if (errno != EINTR) {
			sp_raise_errno(errno, NULL);

			return -1;
		}

		if (check_interrupt() < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Raw handler behind sp_signal_handle(): wakes the service thread.
 *
 * A child between fork and exec shares the pipe; it must not report the
 * signals it receives as if they were the parent's.
 *
 * @param sig  Signal number.
 */

static void on_deferred_signal(int sig)
{
	int saved = errno;
	unsigned char byte = (unsigned char)sig;

	if (getpid() == wake_owner) {
		ssize_t written = write(wake_pipe[1], &byte, 1);

		(void)written;
	}

	errno = saved;
}

/**
 * @brief Raw handler behind sp_signal_interrupt(): turns the signal into a
 *        SIGINT for the main thread.
 *
 * @param sig  Signal number.
 */

static void on_relayed_signal(int sig)
{
	int saved = errno;

	(void)sig;
	syscall(SYS_tgkill, getpid(), getpid(), SIGINT);
	errno = saved;
}

/**
 * @brief Service thread: calls the handlers of the signals that arrived.
 *
 * @param arg  Unused.
 * @return NULL.
 */

static void *dispatch_signals(void *arg)
{
	sigset_t all;
	unsigned char byte;

	(void)arg;
	tls_is_dispatcher = true;

	/* Signals are better delivered to a thread whose blocking call they interrupt. */

	sigfillset(&all);
	sigdelset(&all, SIGSEGV);
	sigdelset(&all, SIGBUS);
	sigdelset(&all, SIGFPE);
	sigdelset(&all, SIGILL);
	pthread_sigmask(SIG_BLOCK, &all, NULL);

	for (;;) {
		struct deferred_handler handler;
		ssize_t n = read(wake_pipe[0], &byte, 1);

		if (n < 0 && errno == EINTR)
			continue;

		if (n <= 0)
			break;

		if (byte > SIGNAL_MAX)
			continue;

		pthread_mutex_lock(&signal_lock);
		handler = deferred[byte];
		pthread_mutex_unlock(&signal_lock);

		if (handler.fn) {
			handler.fn(handler.ctx, byte);
			sp_err_clear();
		}
	}

	return NULL;
}

/**
 * @brief Starts the service thread on first use.
 *
 * @return 0, or -1 with a pending error.
 * @exception OSError when the pipe cannot be made; RuntimeError when the
 *            thread cannot be started.
 */

static int start_dispatcher(void)
{
	unsigned long handle;
	int fds[2];
	int rc = 0;

	pthread_mutex_lock(&signal_lock);

	if (wake_pipe[0] < 0) {
		if (pipe2(fds, O_CLOEXEC) < 0) {
			sp_raise_errno(errno, NULL);
			rc = -1;
		} else {
			fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK);
			wake_owner = getpid();
			wake_pipe[1] = fds[1];
			wake_pipe[0] = fds[0];

			if (sp_thread_create(&handle, dispatch_signals, NULL) != 0) {
				close_fd(&wake_pipe[0]);
				close_fd(&wake_pipe[1]);
				sp_raise(&RuntimeError, "can't start new thread");
				rc = -1;
			} else {
				sp_thread_detach(handle);
			}
		}
	}

	pthread_mutex_unlock(&signal_lock);

	return rc;
}

/**
 * @brief Checks that a disposition may be changed here.
 *
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError off the main thread, or for a number out of range.
 */

static int signal_check(int sig)
{
	if (!on_main_thread() && !tls_is_dispatcher)
		return SP_RAISE_INT(&ValueError,
				    "signal only works in main thread of the main interpreter");

	if (sig < 1 || sig > SIGNAL_MAX)
		return SP_RAISE_INT(&ValueError, "signal number out of range");

	return 0;
}

/**
 * @brief Changes the disposition of a signal and returns the previous one.
 *
 * @param sig     Signal number.
 * @param action  New action; NULL only reads the current one.
 * @param fn      Handler for the service thread, NULL when there is none.
 * @param ctx     Passed to fn.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError.
 */

static struct sp_signal_state *set_disposition(int sig, const struct sigaction *action,
						sp_signal_handler_fn fn, void *ctx)
{
	struct sp_signal_state *previous;
	int err = 0;

	if (signal_check(sig) < 0)
		return NULL;

	previous = SP_NEW(struct sp_signal_state);
	pthread_mutex_lock(&signal_lock);

	if (sigaction(sig, action, &previous->action) < 0) {
		err = errno;
	} else {
		previous->fn = deferred[sig].fn;
		previous->ctx = deferred[sig].ctx;

		if (action) {
			deferred[sig].fn = fn;
			deferred[sig].ctx = ctx;
		}
	}

	pthread_mutex_unlock(&signal_lock);

	if (err)
		return static_cast<sp_signal_state*>(sp_raise_errno(err, NULL));

	return previous;
}

/**
 * @brief Installs a plain handler, SIG_IGN or SIG_DFL.
 *
 * @param sig      Signal number.
 * @param handler  Handler or special value.
 * @param fn       Handler for the service thread, NULL when there is none.
 * @param ctx      Passed to fn.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError.
 */

static struct sp_signal_state *set_handler(int sig, void (*handler)(int),
					    sp_signal_handler_fn fn, void *ctx)
{
	struct sigaction sa;

	/* No SA_RESTART: a blocked call must return so its caller sees the signal. */

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sigemptyset(&sa.sa_mask);

	return set_disposition(sig, &sa, fn, ctx);
}

/**
 * @brief Installs a handler for a signal: signal.signal(sig, handler).
 *
 * A blocking call of the thread that receives the signal is interrupted and
 * resumed by the sp_ function that made it. A handler that wants the main
 * thread to see KeyboardInterrupt calls sp_signal_interrupt_main().
 *
 * @param sig  Signal number.
 * @param fn   Handler.
 * @param ctx  Passed to fn.
 * @return The previous disposition, for sp_signal_restore(); NULL with a
 *         pending error.
 * @exception ValueError "signal only works in main thread of the main interpreter"
 *            when called from another thread than the main one or a handler,
 *            and "signal number out of range".
 * @exception OSError for a signal that cannot be caught.
 */

struct sp_signal_state *sp_signal_handle(int sig, sp_signal_handler_fn fn, void *ctx)
{
	if (signal_check(sig) < 0 || start_dispatcher() < 0)
		return NULL;

	return set_handler(sig, on_deferred_signal, fn, ctx);
}

/**
 * @brief Installs a raw handler that runs in signal context.
 *
 * The handler may only use async-signal-safe calls, typically to set a
 * `volatile sig_atomic_t` flag. System calls are not restarted.
 *
 * @param sig      Signal number.
 * @param handler  Handler.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_install(int sig, void (*handler)(int sig))
{
	return set_handler(sig, handler, NULL, NULL);
}

/**
 * @brief Ignores a signal: signal.signal(sig, signal.SIG_IGN).
 *
 * @param sig  Signal number.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_ignore(int sig)
{
	return set_handler(sig, SIG_IGN, NULL, NULL);
}

/**
 * @brief Gives a signal its default action: signal.signal(sig, signal.SIG_DFL).
 *
 * @param sig  Signal number.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_default(int sig)
{
	return set_handler(sig, SIG_DFL, NULL, NULL);
}

/**
 * @brief Makes a signal act as Ctrl-C does.
 *
 * This is the handler that raises KeyboardInterrupt: the interrupt flag of
 * sp_core.h is set and the main thread's blocking call fails with
 * KeyboardInterrupt. For SIGINT itself this is sp_sigint_install().
 *
 * @param sig  Signal number, e.g. SIGTERM.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_interrupt(int sig)
{
	struct sp_signal_state *previous;
	struct sigaction current;

	if (sig == SIGINT) {
		previous = set_disposition(sig, NULL, NULL, NULL);

		if (!previous)
			return NULL;

		pthread_mutex_lock(&signal_lock);
		deferred[sig].fn = NULL;
		deferred[sig].ctx = NULL;
		pthread_mutex_unlock(&signal_lock);
		sp_sigint_install();

		return previous;
	}

	if (signal_check(sig) < 0)
		return NULL;

	/* The relay needs something that turns SIGINT into the interrupt flag. */

	if (sigaction(SIGINT, NULL, &current) == 0 && current.sa_handler == SIG_DFL)
		sp_sigint_install();

	return set_handler(sig, on_relayed_signal, NULL, NULL);
}

/**
 * @brief Puts back a disposition returned by one of the functions above.
 *
 * @param sig    Signal number.
 * @param state  Disposition to restore.
 * @return 0, or -1 with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

int sp_signal_restore(int sig, const struct sp_signal_state *state)
{
	if (!set_disposition(sig, &state->action, state->fn, state->ctx))
		return -1;

	return 0;
}

/**
 * @brief Makes the main thread see a Ctrl-C.
 *
 * Sends SIGINT to the main thread. SIGINT must be under sp_sigint_install()
 * at that moment: a handler installed with sp_signal_handle() on SIGINT
 * restores the previous disposition first, and with the default action the
 * process ends.
 */

void sp_signal_interrupt_main(void)
{
	syscall(SYS_tgkill, getpid(), getpid(), SIGINT);
}

/**
 * @brief Adds a signal to, or removes it from, the calling thread's mask.
 *
 * @param how  SIG_BLOCK or SIG_UNBLOCK.
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception OSError for an invalid signal number.
 */

static int change_mask(int how, int sig)
{
	sigset_t set;
	int rc;

	sigemptyset(&set);

	if (sigaddset(&set, sig) < 0) {
		sp_raise_errno(errno, NULL);

		return -1;
	}

	rc = pthread_sigmask(how, &set, NULL);

	if (rc != 0) {
		sp_raise_errno(rc, NULL);

		return -1;
	}

	return 0;
}

/**
 * @brief Blocks a signal for the calling thread.
 *
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception OSError for an invalid signal number.
 */

int sp_signal_block(int sig)
{
	return change_mask(SIG_BLOCK, sig);
}

/**
 * @brief Unblocks a signal for the calling thread.
 *
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception OSError for an invalid signal number.
 */

int sp_signal_unblock(int sig)
{
	return change_mask(SIG_UNBLOCK, sig);
}

/**
 * @brief Name of a signal: signal.Signals(sig).name.
 *
 * @param sig  Signal number.
 * @return "SIGKILL" and the like; NULL when the number names no signal
 *         (where ValueError would be raised).
 */

const char *sp_signal_name(int sig)
{
	if (sig < 1 || sig > SIGNAL_MAX)
		return NULL;

	return signal_names[sig];
}

/**
 * @brief Number of a signal from its name.
 *
 * @param name  "SIGTERM" or "TERM"; aliases such as SIGCLD are known.
 * @return The number, or -1 when the name is unknown.
 */

int sp_signal_number(const char *name)
{
	static const struct {
		const char *name;
		int sig;
	} aliases[] = { { "SIGIOT", SIGABRT }, { "SIGCLD", SIGCHLD }, { "SIGPOLL", SIGIO } };
	const char *full;
	size_t i;

	if (sp_empty(name))
		return -1;

	full = sp_startswith(name, "SIG") ? name : sp_cat("SIG", name, NULL);

	for (i = 1; i <= SIGNAL_MAX; i++) {
		if (signal_names[i] && sp_streq(signal_names[i], full))
			return (int)i;
	}

	for (i = 0; i < SP_ARRAY_LEN(aliases); i++) {
		if (sp_streq(aliases[i].name, full))
			return aliases[i].sig;
	}

	return -1;
}

/**
 * @brief Runs the registered exit functions, last registered first.
 */

static void run_exit_hooks(void)
{
	for (;;) {
		struct exit_hook *hook;

		pthread_mutex_lock(&exit_lock);
		hook = exit_hooks && exit_hooks->len ? static_cast<struct exit_hook *>(sp_vec_pop(exit_hooks, -1)) : NULL;
		pthread_mutex_unlock(&exit_lock);

		if (!hook)
			return;

		sp_err_clear();
		hook->fn(hook->ctx);

		if (sp_err()) {
			fprintf(stderr, "Exception ignored in atexit callback:\n%s\n", sp_err_format());
			sp_err_clear();
		}
	}
}

/**
 * @brief Registers a function to run at normal exit: atexit.register(fn, ctx).
 *
 * The functions run last registered first, when main() returns or exit() is
 * called; not after _exit() or a fatal signal. An error one leaves pending is
 * reported on stderr and dropped.
 *
 * @param fn   Function.
 * @param ctx  Passed to fn.
 */

void sp_atexit(sp_atexit_fn fn, void *ctx)
{
	struct exit_hook *hook = SP_NEW(struct exit_hook);

	hook->fn = fn;
	hook->ctx = ctx;
	pthread_mutex_lock(&exit_lock);

	if (!exit_hooks)
		exit_hooks = sp_vec_new();

	sp_vec_push(exit_hooks, hook);

	if (!exit_registered) {
		exit_registered = true;
		atexit(run_exit_hooks);
	}

	pthread_mutex_unlock(&exit_lock);
}

/**
 * @brief Removes every registration of a function: atexit.unregister(fn).
 *
 * @param fn  Function.
 */

void sp_atexit_unregister(sp_atexit_fn fn)
{
	size_t i;

	pthread_mutex_lock(&exit_lock);

	for (i = exit_hooks ? exit_hooks->len : 0; i > 0; i--) {
		struct exit_hook *hook = static_cast<exit_hook*>(exit_hooks->items[i - 1]);

		if (hook->fn == fn)
			sp_vec_pop(exit_hooks, (int64_t)(i - 1));
	}

	pthread_mutex_unlock(&exit_lock);
}
