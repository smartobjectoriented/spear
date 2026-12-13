/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of child processes and signals. The expected messages and return
 * codes are the reference output for the same commands.
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <common/sp_proc.h>
#include <common/sp_test.h>
#include <common/sp_val.h>

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary origin.
 */

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Runs `sh -c script` with the given options.
 *
 * @param script  Shell script.
 * @param opts    Options; NULL for the defaults.
 * @return The result; NULL with a pending error.
 */

static struct sp_proc_result *sh(const char *script, const struct sp_proc_opts *opts)
{
	return sp_proc_run(sp_strv_of("sh", "-c", script, NULL), opts);
}

/**
 * @brief Input round trip, exit codes, signals and check=True.
 */

static void test_run_basics(void)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *r;

	opts.capture_output = true;
	opts.text = true;
	opts.input = "h\xC3\xA9llo\r\nx\ry";
	r = sp_proc_run(sp_strv_of("cat", NULL), &opts);
	SP_EXPECT(r && !sp_err());
	SP_EXPECT_STR(r->out, "h\xC3\xA9llo\nx\ny");
	SP_EXPECT_STR(r->err, "");
	SP_EXPECT_INT(r->returncode, 0);
	SP_EXPECT(!r->timed_out);

	r = sh("exit 3", NULL);
	SP_EXPECT_INT(r->returncode, 3);
	SP_EXPECT(r->out == NULL && r->err == NULL);

	r = sh("kill -TERM $$", NULL);
	SP_EXPECT_INT(r->returncode, -15);

	opts = (struct sp_proc_opts){ .check = true };
	SP_EXPECT(!sh("exit 3", &opts));
	SP_EXPECT(sp_err_is(&CalledProcessError) && sp_err_is(&SubprocessError));
	SP_EXPECT_STR(sp_err_msg(),
		      "Command '['sh', '-c', 'exit 3']' returned non-zero exit "
		      "status 3.");
	SP_EXPECT_INT(spv_as_int(spv_get(sp_err_payload(), "returncode"), 0), 3);
	SP_EXPECT(sp_proc_err_result() && sp_proc_err_result()->returncode == 3);
	sp_err_clear();

	SP_EXPECT(!sh("kill -9 $$", &opts));
	SP_EXPECT_STR(sp_err_msg(),
		      "Command '['sh', '-c', 'kill -9 $$']' died with "
		      "<Signals.SIGKILL: 9>.");
	sp_err_clear();

	opts = (struct sp_proc_opts){ .stdout_mode = SP_PROC_PIPE, .stderr_mode = SP_PROC_STDOUT,
				      .text = true };
	SP_EXPECT(!sp_proc_check_output(sp_strv_of("sh", "-c", "echo out; echo err >&2; exit 1",
						   NULL), &opts));
	SP_EXPECT(sp_err_is(&CalledProcessError));
	SP_EXPECT_STR(spv_as_str(spv_get(sp_err_payload(), "output")), "out\nerr\n");
	sp_err_clear();

	r = sh("echo out; echo err >&2", &opts);
	SP_EXPECT_STR(r->out, "out\nerr\n");
	SP_EXPECT(r->err == NULL);

	opts = (struct sp_proc_opts){ .capture_output = true, .text = true, .shell = true };
	r = sp_proc_run(sp_strv_of("echo $0 $1", NULL), &opts);
	SP_EXPECT_STR(r->out, "/bin/sh\n");
}

/**
 * @brief The program, the directory or the environment cannot be used.
 */

static void test_run_errors(void)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *r;

	SP_EXPECT(!sp_proc_run(sp_strv_of("no-such-prog-xyz", NULL), NULL));
	SP_EXPECT(sp_err_is(&FileNotFoundError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 2] No such file or directory: 'no-such-prog-xyz'");
	sp_err_clear();

	SP_EXPECT(!sp_proc_run(sp_strv_of("/etc/passwd", NULL), NULL));
	SP_EXPECT(sp_err_is(&PermissionError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 13] Permission denied: '/etc/passwd'");
	sp_err_clear();

	opts.cwd = "/no/such/dir";
	SP_EXPECT(!sp_proc_run(sp_strv_of("true", NULL), &opts));
	SP_EXPECT(sp_err_is(&FileNotFoundError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 2] No such file or directory: '/no/such/dir'");
	sp_err_clear();

	opts = (struct sp_proc_opts){
		.cwd = "/tmp", .env = sp_strv_of("FOO=bar baz", NULL), .capture_output = true,
		.text = true };
	r = sp_proc_run(sp_strv_of("env", NULL), &opts);
	SP_EXPECT(r && !sp_err());
	SP_EXPECT_STR(r ? r->out : NULL, "FOO=bar baz\n");
	r = sp_proc_run(sp_strv_of("pwd", NULL), &opts);
	SP_EXPECT_STR(r ? r->out : NULL, "/tmp\n");

	opts = (struct sp_proc_opts){ .capture_output = true, .text = true };
	r = sp_proc_run(sp_strv_of("printf", "a\\377b", NULL), &opts);
	SP_EXPECT(!r && sp_err_is(&UnicodeDecodeError));
	SP_EXPECT_STR(sp_err_msg(),
		      "'utf-8' codec can't decode byte 0xff in position 1: invalid "
		      "start byte");
	sp_err_clear();

	r = sp_proc_run(sp_strv_of("printf", "a\\303", NULL), &opts);
	SP_EXPECT_STR(sp_err_msg(),
		      "'utf-8' codec can't decode byte 0xc3 in position 1: "
		      "unexpected end of data");
	sp_err_clear();

	opts.errors = SP_PROC_ERRORS_REPLACE;
	r = sp_proc_run(sp_strv_of("printf", "a\\377b", NULL), &opts);
	SP_EXPECT_STR(r ? r->out : NULL, "a\xEF\xBF\xBD" "b");

	opts = (struct sp_proc_opts){ .capture_output = true, .stdout_mode = SP_PROC_PIPE };
	SP_EXPECT(!sp_proc_run(sp_strv_of("true", NULL), &opts) && sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief A timeout kills the child and keeps what it wrote.
 */

static void test_run_timeout(void)
{
	struct sp_proc_opts opts = {
		.timeout = 0.5, .capture_output = true, .text = true };
	struct sp_proc_result *r;
	double start = now();

	r = sh("echo part; sleep 5", &opts);
	SP_EXPECT(r && !sp_err());
	SP_EXPECT(r->timed_out);
	SP_EXPECT_STR(r->out, "part\n");
	SP_EXPECT_INT(r->returncode, -9);
	SP_EXPECT(now() - start < 3);

	opts.raise_timeout = true;
	SP_EXPECT(!sh("echo part; sleep 5", &opts));
	SP_EXPECT(sp_err_is(&TimeoutExpired));
	SP_EXPECT_STR(sp_err_msg(),
		      "Command '['sh', '-c', 'echo part; sleep 5']' timed out "
		      "after 0.5 seconds");
	SP_EXPECT_STR(spv_as_str(spv_get(sp_err_payload(), "stdout")), "part\n");
	SP_EXPECT(spv_is_none(spv_get(sp_err_payload(), "stderr")));
	sp_err_clear();

	opts.timeout = 1;
	SP_EXPECT(!sh("sleep 5", &opts));
	SP_EXPECT_STR(sp_err_msg(), "Command '['sh', '-c', 'sleep 5']' timed out after 1 seconds");
	sp_err_clear();
}

/**
 * @brief Megabytes through both pipes at once do not deadlock.
 */

static void test_large_output(void)
{
	struct sp_proc_opts opts = { .capture_output = true };
	struct sp_proc_result *r;
	char *input = static_cast<char*>(sp_alloc_atomic((1 << 20) + 1));
	size_t i;

	r = sh("head -c 1048576 /dev/zero; head -c 1048577 /dev/zero >&2", &opts);
	SP_EXPECT(r && !sp_err());
	SP_EXPECT_INT(r->out_len, 1048576);
	SP_EXPECT_INT(r->err_len, 1048577);
	SP_EXPECT(r->out[0] == 0 && r->out[1048575] == 0);

	for (i = 0; i < (1 << 20); i++)
		input[i] = (char)('a' + i % 26);

	opts.input = input;
	opts.input_len = 1 << 20;
	r = sp_proc_run(sp_strv_of("cat", NULL), &opts);
	SP_EXPECT(r && r->out_len == (1 << 20) && memcmp(r->out, input, 1 << 20) == 0);
}

/**
 * @brief The Popen handle: lines, poll, wait, communicate in steps, signals.
 */

static void test_popen(void)
{
	struct sp_proc_opts opts = { .stdin_mode = SP_PROC_PIPE, .stdout_mode = SP_PROC_PIPE,
				     .text = true };
	struct sp_proc_result *r;
	struct sp_popen *p;
	int rfd, wfd;
	char *buf;
	size_t n;

	p = sp_popen_new(sp_strv_of("cat", NULL), &opts);
	SP_EXPECT(p && sp_popen_pid(p) > 0);
	SP_EXPECT(sp_popen_stdin_write(p, "one\r\ntwo\n", 0) == 0);
	SP_EXPECT_STR(sp_popen_stdout_readline(p), "one\n");
	SP_EXPECT_STR(sp_popen_stdout_readline(p), "two\n");
	SP_EXPECT(!sp_popen_poll(p));
	sp_popen_stdin_close(p);
	SP_EXPECT(sp_popen_stdout_readline(p) == NULL && !sp_err());
	SP_EXPECT(sp_popen_wait(p, SP_NO_TIMEOUT));
	SP_EXPECT_INT(sp_popen_returncode(p), 0);
	SP_EXPECT(sp_popen_stdin_write(p, "x", 0) < 0 && sp_err_is(&ValueError));
	sp_err_clear();

	opts = (struct sp_proc_opts){ .stdout_mode = SP_PROC_PIPE, .text = true };
	p = sp_popen_new(sp_strv_of("sh", "-c", "echo a; sleep 0.6; echo b", NULL), &opts);
	r = sp_popen_communicate(p, NULL, 0, 0.2);
	SP_EXPECT(r && r->timed_out);
	SP_EXPECT_STR(r->out, "a\n");
	r = sp_popen_communicate(p, NULL, 0, SP_NO_TIMEOUT);
	SP_EXPECT(r && !r->timed_out);
	SP_EXPECT_STR(r->out, "a\nb\n");
	SP_EXPECT_INT(r->returncode, 0);

	p = sp_popen_new(sp_strv_of("sleep", "10", NULL), NULL);
	SP_EXPECT(!sp_popen_wait(p, 0.1) && !sp_err());
	SP_EXPECT(sp_popen_terminate(p) == 0);
	SP_EXPECT(sp_popen_wait(p, 5));
	SP_EXPECT_INT(sp_popen_returncode(p), -15);
	SP_EXPECT(sp_popen_kill(p) == 0);

	SP_EXPECT(sp_proc_pipe(&rfd, &wfd) == 0);
	opts = (struct sp_proc_opts){ .pass_fds = &wfd, .pass_fds_len = 1 };
	r = sh(sp_fmt("echo passed >&%d", wfd), &opts);
	SP_EXPECT(r && r->returncode == 0);
	close(wfd);
	buf = sp_proc_fd_read(rfd, 100, &n);
	SP_EXPECT_STR(buf, "passed\n");
	close(rfd);

	/* Without pass_fds the descriptor is closed in the child. */

	SP_EXPECT(sp_proc_pipe(&rfd, &wfd) == 0);
	opts = (struct sp_proc_opts){ .stderr_mode = SP_PROC_DEVNULL };
	r = sh(sp_fmt("echo leaked >&%d", wfd), &opts);
	SP_EXPECT(r && r->returncode != 0);
	close(wfd);
	close(rfd);
}

/**
 * @brief Killing the process group of a new session reaches the grandchild.
 */

static void test_process_group(void)
{
	struct sp_proc_opts opts = {
		.stdout_mode = SP_PROC_PIPE, .text = true, .start_new_session = true };
	struct sp_popen *p;
	const char *line;
	pid_t grandchild;
	int i;

	p = sp_popen_new(sp_strv_of("sh", "-c", "sleep 30 & echo $!; wait", NULL), &opts);
	line = sp_popen_stdout_readline(p);
	SP_EXPECT(line != NULL);
	grandchild = line ? (pid_t)atoi(line) : 0;
	SP_EXPECT(grandchild > 0);
	SP_EXPECT_INT(getpgid(grandchild), sp_popen_pid(p));
	SP_EXPECT(sp_popen_killpg(p, SIGKILL) == 0);
	SP_EXPECT(sp_popen_wait(p, 5));
	SP_EXPECT_INT(sp_popen_returncode(p), -9);

	/* The orphan is reaped by init; wait until it is gone. */

	for (i = 0; i < 100 && kill(grandchild, 0) == 0; i++)
		usleep(20000);

	SP_EXPECT(sp_kill(grandchild, 0) < 0 && sp_err_is(&ProcessLookupError));
	sp_err_clear();
	SP_EXPECT(sp_killpg(sp_popen_pid(p), SIGKILL) < 0 && sp_err_is(&ProcessLookupError));
	sp_err_clear();
}

static volatile int usr1_count;

/**
 * @brief Deferred handler of SIGUSR1 used by test_signals().
 *
 * @param ctx  Unused.
 * @param sig  Signal number.
 */

static void on_usr1(void *ctx, int sig)
{
	if (sig == SIGUSR1)
		usr1_count++;
}

/**
 * @brief Sends SIGINT to the process after a short delay.
 *
 * @param arg  Unused.
 * @return NULL.
 */

static void *send_sigint(void *arg)
{
	usleep(300000);
	kill(getpid(), SIGINT);

	return NULL;
}

/**
 * @brief Signal names, deferred handlers and Ctrl-C during a run.
 */

static void test_signals(void)
{
	struct sp_signal_state *previous;
	unsigned long thread;
	double start;
	int i;

	SP_EXPECT_STR(sp_signal_name(9), "SIGKILL");
	SP_EXPECT_STR(sp_signal_name(6), "SIGABRT");
	SP_EXPECT_STR(sp_signal_name(17), "SIGCHLD");
	SP_EXPECT_STR(sp_signal_name(29), "SIGIO");
	SP_EXPECT_STR(sp_signal_name(34), "SIGRTMIN");
	SP_EXPECT_STR(sp_signal_name(64), "SIGRTMAX");
	SP_EXPECT(sp_signal_name(35) == NULL);
	SP_EXPECT_INT(sp_signal_number("SIGTERM"), 15);
	SP_EXPECT_INT(sp_signal_number("TERM"), 15);
	SP_EXPECT_INT(sp_signal_number("SIGCLD"), 17);
	SP_EXPECT_INT(sp_signal_number("SIGNOPE"), -1);

	previous = sp_signal_handle(SIGUSR1, on_usr1, NULL);
	SP_EXPECT(previous != NULL);
	kill(getpid(), SIGUSR1);

	for (i = 0; i < 100 && !usr1_count; i++)
		usleep(10000);

	SP_EXPECT_INT(usr1_count, 1);
	SP_EXPECT(sp_signal_restore(SIGUSR1, previous) == 0);
	SP_EXPECT(sp_signal_handle(0, on_usr1, NULL) == NULL && sp_err_is(&ValueError));
	sp_err_clear();

	sp_sigint_install();
	sp_thread_create(&thread, send_sigint, NULL);
	start = now();
	SP_EXPECT(!sp_proc_run(sp_strv_of("sleep", "10", NULL), NULL));
	SP_EXPECT(sp_err_is(&KeyboardInterrupt));
	SP_EXPECT(now() - start < 3);
	sp_err_clear();
	sp_thread_join(thread, NULL);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_run_basics);
	SP_RUN(test_run_errors);
	SP_RUN(test_run_timeout);
	SP_RUN(test_large_output);
	SP_RUN(test_popen);
	SP_RUN(test_process_group);
	SP_RUN(test_signals);

	return sp_test_report();
}
