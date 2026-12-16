/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Child processes, signals and exit hooks.
 *
 * sp_proc_run() runs a command to completion; Popen is a handle on
 * a running child with its pipes. A return code follows the usual
 * convention: the exit status, or minus the signal number when a signal
 * ended the child.
 *
 * Timeouts are seconds. Where a function takes a timeout argument,
 * SP_NO_TIMEOUT waits without limit and a value of zero or less does not
 * wait at all. A wait made by the main thread notices Ctrl-C and fails with
 * KeyboardInterrupt; other threads are never interrupted.
 */

#ifndef SP_PROC_H
#define SP_PROC_H

#include <atomic>

#include <common/sp_core.h>
#include <common/sp_str.h>

class Popen;

/**
 * @brief Runs in the child between fork and exec.
 *
 * Only async-signal-safe calls are allowed: no allocation, no stdio, no lock.
 *
 * @param ctx  Context from the options.
 * @return 0 to go on; anything else aborts the spawn with SubprocessError.
 */

typedef int (*sp_proc_preexec_fn)(void *ctx);

/**
 * @brief Handler of a signal, called outside signal context.
 *
 * It runs on a service thread shortly after the signal, so it may allocate,
 * lock and print like any other code; it runs concurrently with the main
 * thread. An error it leaves pending is dropped.
 *
 * @param ctx  Context given to sp_signal_handle().
 * @param sig  Signal number.
 */

typedef void (*sp_signal_handler_fn)(void *ctx, int sig);

/**
 * @brief Called when the process exits.
 *
 * @param ctx  Context given to sp_atexit().
 */

typedef void (*sp_atexit_fn)(void *ctx);

#ifndef SP_NO_TIMEOUT
#define SP_NO_TIMEOUT (__builtin_inf())
#endif

/*
 * SubprocessError and its two subclasses. The payload of CalledProcessError
 * and TimeoutExpired is a dict with "cmd" (list of str), "returncode" (int),
 * "output" and "stdout" (str or None), "stderr" (str or None) and "timeout"
 * (float, TimeoutExpired only); sp_proc_err_result() gives the full result.
 */

SP_EXC_DECLARE(SubprocessError);
SP_EXC_DECLARE(CalledProcessError);
SP_EXC_DECLARE(TimeoutExpired);

/**
 * @brief Where one standard stream of the child goes.
 */

enum sp_proc_stdio {
	SP_PROC_INHERIT = 0, /**< The stream of the parent (None). */
	SP_PROC_PIPE,        /**< A pipe to the parent (PIPE). */
	SP_PROC_DEVNULL,     /**< /dev/null (DEVNULL). */
	SP_PROC_STDOUT,      /**< For stderr only: wherever stdout goes (STDOUT). */
	SP_PROC_FD,          /**< An open file: the matching *_fd field. */
};

/**
 * @brief What text decoding does with bytes that are not UTF-8.
 */

enum sp_proc_errors {
	SP_PROC_ERRORS_STRICT = 0, /**< Fail with UnicodeDecodeError. */
	SP_PROC_ERRORS_REPLACE,    /**< Put U+FFFD in their place. */
};

/**
 * @brief Keyword arguments of a spawn; a zeroed struct is the defaults.
 */

struct sp_proc_opts {
	const char *cwd;               /**< Directory of the child; NULL keeps the current one. */
	const Strv *env;     /**< "KEY=VALUE" items; NULL inherits, an empty list is an
					*   empty environment. */
	const char *input;             /**< sp_proc_run() only: bytes for stdin, which becomes a
					*   pipe; NULL for none. */
	size_t input_len;              /**< Length of input; 0 means strlen(input). */
	double timeout;                /**< sp_proc_run() only: seconds; 0 or less for none. */
	bool capture_output;           /**< stdout and stderr are pipes. */
	enum sp_proc_stdio stdin_mode;
	enum sp_proc_stdio stdout_mode;
	enum sp_proc_stdio stderr_mode;
	int stdin_fd;                  /**< With SP_PROC_FD. */
	int stdout_fd;                 /**< With SP_PROC_FD. */
	int stderr_fd;                 /**< With SP_PROC_FD. */
	bool text;                     /**< Decode captured output as UTF-8 and turn "\r\n" and
					*   "\r" into "\n". */
	enum sp_proc_errors errors;    /**< With text. */
	bool check;                    /**< sp_proc_run() only: a non-zero return code raises
					*   CalledProcessError. */
	bool raise_timeout;            /**< sp_proc_run() only: a timeout raises TimeoutExpired
					*   instead of being reported in the result. */
	bool shell;                    /**< Run `/bin/sh -c argv[0]`, further items being the
					*   shell's positional arguments. */
	bool start_new_session;        /**< The child calls setsid(): its pid is then the id of a
					*   new process group. */
	bool set_process_group;        /**< The child calls setpgid(0, process_group). */
	pid_t process_group;           /**< With set_process_group; 0 for a group of its own. */
	const int *pass_fds;           /**< Descriptors above 2 the child keeps open. */
	size_t pass_fds_len;
	bool keep_fds;                 /**< Do not close the other descriptors (close_fds=False);
					*   those marked close-on-exec are closed all the same. */
	bool keep_signals;             /**< Do not put SIGPIPE and SIGXFSZ back to their default
					*   action (restore_signals=False). */
	sp_proc_preexec_fn preexec;    /**< Called in the child just before exec. */
	void *preexec_ctx;
};

/**
 * @brief Outcome of a command.
 */

struct sp_proc_result {
	const Strv *args; /**< The command as executed. */
	const char *cmd;            /**< The command as error messages show it. */
	int returncode;             /**< Exit status, or minus the signal number. */
	char *out;                  /**< Captured stdout; NULL when it was not a pipe, never NULL
				     *   when it was. Always NUL-terminated. */
	size_t out_len;             /**< Bytes in out, which may hold NUL bytes. */
	char *err;                  /**< Captured stderr, as out. */
	size_t err_len;
	bool timed_out;             /**< The deadline passed: out and err are what was read up
				     *   to then, as raw bytes even in text mode. */
	double timeout;             /**< The timeout that applied; 0 when there was none. */
};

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

struct sp_proc_result *sp_proc_run(const Strv *argv, const struct sp_proc_opts *opts);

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

char *sp_proc_check_output(const Strv *argv, const struct sp_proc_opts *opts);

/**
 * @brief Raises CalledProcessError when a result has a non-zero return code:
 *        CompletedProcess.check_returncode().
 *
 * @param result  Result of a finished command.
 * @return 0, or -1 with a pending error.
 * @exception CalledProcessError "Command '...' returned non-zero exit status N."
 *            or "Command '...' died with <Signals.SIGKILL: 9>.".
 */

int sp_proc_check_returncode(const struct sp_proc_result *result);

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

void *sp_proc_raise_timeout(const struct sp_proc_result *result);

/**
 * @brief Result carried by a pending CalledProcessError or TimeoutExpired.
 *
 * @return The result (exc.stdout is its out, exc.stderr its err); NULL when
 *         no such error is pending.
 */

struct sp_proc_result *sp_proc_err_result(void);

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

class Popen {
public:
	const Strv *args;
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

	/**
	 * @brief Starts a child without waiting for it: subprocess.Popen(argv, ...).
	 *
	 * The input, timeout, check and raise_timeout options are ignored here. The
	 * pipes are closed when the handle is collected, but a child must be reaped
	 * with Popen::wait(), Popen::poll() or Popen::communicate().
	 *
	 * @param argv  Program and arguments.
	 * @param opts  Options; NULL for the defaults.
	 * @return The handle; NULL with a pending error.
	 * @exception FileNotFoundError, PermissionError, OSError as sp_proc_run().
	 * @exception SubprocessError when the pre-exec callback refuses.
	 * @exception ValueError when the options contradict each other.
	 */

	static Popen *create(const Strv *argv, const struct sp_proc_opts *opts);

	/**
	 * @brief Process id of the child.
	 *
	 * @return The pid.
	 */

	pid_t get_pid() const;

	/**
	 * @brief The command the child was started with.
	 *
	 * @return Program and arguments, the shell included when one was asked for.
	 */

	const Strv *get_args() const;

	/**
	 * @brief Checks whether the child has exited, without waiting: proc.poll().
	 *
	 * @param proc  Handle.
	 * @return true once the child has exited (`poll() is not None`); its code is
	 *         then Popen::get_returncode().
	 */

	static bool poll(Popen *proc);

	/**
	 * @brief Return code of the child: proc.returncode.
	 *
	 * @return The code once a poll, wait or communicate has seen the child exit;
	 *         0 before that, so test Popen::poll() first.
	 */

	int get_returncode() const;

	/**
	 * @brief Waits for the child to exit: proc.wait(timeout).
	 *
	 * @param timeout  Seconds to wait, or SP_NO_TIMEOUT.
	 * @return true when the child has exited; false when the timeout passed
	 *         first (where TimeoutExpired would be raised) or with a pending error.
	 * @exception KeyboardInterrupt in the main thread.
	 */

	bool wait(double timeout);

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

	static struct sp_proc_result *communicate(Popen *proc, const char *input,
						  size_t input_len, double timeout);

	/**
	 * @brief Sends a signal to the child: proc.send_signal(sig).
	 *
	 * Does nothing when the child has already exited.
	 *
	 * @param sig   Signal number.
	 * @return 0, or -1 with a pending error.
	 * @exception PermissionError, OSError from kill(2).
	 */

	int send_signal(int sig);

	/**
	 * @brief Sends SIGTERM to the child: proc.terminate().
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception OSError from kill(2).
	 */

	int terminate();

	/**
	 * @brief Sends SIGKILL to the child: proc.kill().
	 *
	 * @return 0, or -1 with a pending error.
	 * @exception OSError from kill(2).
	 */

	int kill();

	/**
	 * @brief Signals the process group the child leads: os.killpg(proc.pid, sig).
	 *
	 * For a child started with start_new_session or a process group of its own.
	 *
	 * @param sig   Signal number.
	 * @return 0, or -1 with a pending error.
	 * @exception ProcessLookupError when the group is gone; PermissionError, OSError.
	 */

	int killpg(int sig);

	/**
	 * @brief Descriptor of the pipe to the child's stdin: proc.stdin.fileno().
	 *
	 * @return The descriptor; -1 when stdin is not a pipe or was closed.
	 */

	int get_stdin_fd() const;

	/**
	 * @brief Descriptor of the pipe from the child's stdout: proc.stdout.fileno().
	 *
	 * @return The descriptor; -1 when stdout is not a pipe or was closed.
	 */

	int stdout_fd() const;

	/**
	 * @brief Descriptor of the pipe from the child's stderr: proc.stderr.fileno().
	 *
	 * @return The descriptor; -1 when stderr is not a pipe or was closed.
	 */

	int stderr_fd() const;

	/**
	 * @brief Writes all the bytes to the child's stdin: proc.stdin.write() and flush().
	 *
	 * @param data  Bytes.
	 * @param len   Number of bytes; 0 means strlen(data).
	 * @return 0, or -1 with a pending error.
	 * @exception BrokenPipeError when the child no longer reads.
	 * @exception ValueError "write to closed file" when stdin is not an open pipe.
	 * @exception KeyboardInterrupt in the main thread.
	 */

	int stdin_write(const char *data, size_t len);

	/**
	 * @brief Closes the pipe to the child's stdin: proc.stdin.close().
	 *
	 * @param proc  Handle.
	 */

	static void stdin_close(Popen *proc);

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

	static char *stdout_readline(Popen *proc);

	/**
	 * @brief Reads one line of the child's stderr: proc.stderr.readline().
	 *
	 * @param proc  Handle.
	 * @return As Popen::stdout_readline().
	 * @exception ValueError, UnicodeDecodeError, OSError, KeyboardInterrupt.
	 */

	static char *stderr_readline(Popen *proc);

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

	static char *stdout_read(Popen *proc, size_t max, size_t *len);

	/**
	 * @brief Reads what the child's stderr has ready.
	 *
	 * @param proc  Handle.
	 * @param max   Most bytes to return.
	 * @param len   Receives the number of bytes; 0 at the end of the stream.
	 * @return As Popen::stdout_read().
	 * @exception ValueError, OSError, KeyboardInterrupt.
	 */

	static char *stderr_read(Popen *proc, size_t max, size_t *len);

	/**
	 * @brief Closes the pipe from the child's stdout: proc.stdout.close().
	 *
	 * @param proc  Handle.
	 */

	static void stdout_close(Popen *proc);

	/**
	 * @brief Closes the pipe from the child's stderr: proc.stderr.close().
	 *
	 * @param proc  Handle.
	 */

	static void stderr_close(Popen *proc);

	/**
	 * @brief Closes every pipe of the handle; the child is neither signalled nor reaped.
	 *
	 * @param proc  Handle.
	 */

	static void close(Popen *proc);
};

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

int sp_kill(pid_t pid, int sig);

/**
 * @brief Sends a signal to a process group: os.killpg(pgid, sig).
 *
 * @param pgid  Process group id.
 * @param sig   Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError, PermissionError, OSError.
 */

int sp_killpg(pid_t pgid, int sig);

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

int sp_proc_pidfd_open(pid_t pid);

/**
 * @brief Signals the process behind a pidfd: signal.pidfd_send_signal(pidfd, sig).
 *
 * @param pidfd  Descriptor from sp_proc_pidfd_open().
 * @param sig    Signal number.
 * @return 0, or -1 with a pending error.
 * @exception ProcessLookupError when the process has exited; OSError.
 */

int sp_proc_pidfd_send_signal(int pidfd, int sig);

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

int sp_proc_pipe(int *read_fd, int *write_fd);

/**
 * @brief Duplicates a descriptor, close-on-exec: os.dup(fd).
 *
 * @param fd  Descriptor.
 * @return The new descriptor, or -1 with a pending error.
 * @exception OSError from fcntl(2).
 */

int sp_proc_dup(int fd);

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

int sp_proc_dup2(int fd, int fd2);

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

bool sp_proc_fd_readable(int fd, double timeout);

/**
 * @brief Reads once from a descriptor: os.read(fd, max).
 *
 * @param fd   Descriptor.
 * @param max  Most bytes to return.
 * @param len  Receives the number of bytes; 0 at the end of the stream.
 * @return The bytes, NUL-terminated; NULL with a pending error.
 * @exception OSError from read(2); KeyboardInterrupt in the main thread.
 */

char *sp_proc_fd_read(int fd, size_t max, size_t *len);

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

int sp_proc_fd_write(int fd, const char *data, size_t len);

/**
 * @brief A saved signal disposition: what signal.signal() returns.
 */

struct sp_signal_state;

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

struct sp_signal_state *sp_signal_handle(int sig, sp_signal_handler_fn fn, void *ctx);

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

struct sp_signal_state *sp_signal_install(int sig, void (*handler)(int sig));

/**
 * @brief Ignores a signal: signal.signal(sig, signal.SIG_IGN).
 *
 * @param sig  Signal number.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_ignore(int sig);

/**
 * @brief Gives a signal its default action: signal.signal(sig, signal.SIG_DFL).
 *
 * @param sig  Signal number.
 * @return The previous disposition; NULL with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

struct sp_signal_state *sp_signal_default(int sig);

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

struct sp_signal_state *sp_signal_interrupt(int sig);

/**
 * @brief Puts back a disposition returned by one of the functions above.
 *
 * @param sig    Signal number.
 * @param state  Disposition to restore.
 * @return 0, or -1 with a pending error.
 * @exception ValueError, OSError as sp_signal_handle().
 */

int sp_signal_restore(int sig, const struct sp_signal_state *state);

/**
 * @brief Makes the main thread see a Ctrl-C.
 *
 * Sends SIGINT to the main thread. SIGINT must be under sp_sigint_install()
 * at that moment: a handler installed with sp_signal_handle() on SIGINT
 * restores the previous disposition first, and with the default action the
 * process ends.
 */

void sp_signal_interrupt_main(void);

/**
 * @brief Blocks a signal for the calling thread.
 *
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception OSError for an invalid signal number.
 */

int sp_signal_block(int sig);

/**
 * @brief Unblocks a signal for the calling thread.
 *
 * @param sig  Signal number.
 * @return 0, or -1 with a pending error.
 * @exception OSError for an invalid signal number.
 */

int sp_signal_unblock(int sig);

/**
 * @brief Name of a signal: signal.Signals(sig).name.
 *
 * @param sig  Signal number.
 * @return "SIGKILL" and the like; NULL when the number names no signal
 *         (where ValueError would be raised).
 */

const char *sp_signal_name(int sig);

/**
 * @brief Number of a signal from its name.
 *
 * @param name  "SIGTERM" or "TERM"; aliases such as SIGCLD are known.
 * @return The number, or -1 when the name is unknown.
 */

int sp_signal_number(const char *name);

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

void sp_atexit(sp_atexit_fn fn, void *ctx);

/**
 * @brief Removes every registration of a function: atexit.unregister(fn).
 *
 * @param fn  Function.
 */

void sp_atexit_unregister(sp_atexit_fn fn);

#endif
