/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The terminal primitives that can be checked without a person at a
 * keyboard: text helpers, key decoding, piped input, the history file,
 * and line editing driven through a pseudo-terminal. Expected values are
 * what the reference interpreter gives for the same input.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <common/sp_term.h>
#include <common/sp_test.h>

#define LEGACY_PROMPT "\001\033[1m\002> \001\033[0m\002"

static int capture_saved = -1;
static int capture_read = -1;

/**
 * @brief Sends standard output to a pipe until capture_end().
 */

static void capture_begin(void)
{
	int fds[2];

	fflush(stdout);

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	capture_saved = dup(STDOUT_FILENO);
	dup2(fds[1], STDOUT_FILENO);
	close(fds[1]);
	capture_read = fds[0];
}

/**
 * @brief Gives standard output back and returns what was written meanwhile.
 *
 * @return The captured bytes as a string.
 */

static char *capture_end(void)
{
	struct sp_buf *out = sp_buf_new();
	char block[4096];
	ssize_t n;

	fflush(stdout);
	dup2(capture_saved, STDOUT_FILENO);
	close(capture_saved);

	while ((n = read(capture_read, block, sizeof(block))) > 0)
		sp_buf_addn(out, block, (size_t)n);

	close(capture_read);

	return sp_strdup(out->len ? sp_buf_str(out) : "");
}

/**
 * @brief Creates a file with the given text.
 *
 * @param path  File to write.
 * @param text  Its content.
 */

static void write_file(const char *path, const char *text)
{
	FILE *file = fopen(path, "w");

	if (!file)
		sp_panic("%s: %s", path, strerror(errno));

	fputs(text, file);
	fclose(file);
}

/**
 * @brief Reads a whole file.
 *
 * @param path  File to read.
 * @return Its content, "" when it cannot be opened.
 */

static char *read_file(const char *path)
{
	struct sp_buf *out = sp_buf_new();
	FILE *file = fopen(path, "r");
	char block[4096];
	size_t n;

	if (!file)
		return (char*)"";

	while ((n = fread(block, 1, sizeof(block), file)) > 0)
		sp_buf_addn(out, block, n);

	fclose(file);

	return sp_strdup(out->len ? sp_buf_str(out) : "");
}

/**
 * @brief Colour stripping, escape stripping and visible widths.
 */

static void test_ansi(void)
{
	static const struct {
		const char *text;
		const char *no_sgr;
		size_t vlen;
		const char *no_ansi;
		size_t width;
	} cases[] = {
		{ "\033[1mbold\033[0m plain", "bold plain", 10, "bold plain", 10 },
		{ "\033[38;5;77m✻\033[0m Thinking… \033[2m(3s · ctrl+c to interrupt)\033[0m",
		  "✻ Thinking… (3s · ctrl+c to interrupt)", 38,
		  "✻ Thinking… (3s · ctrl+c to interrupt)", 38 },
		{ "a\033[Kb\033[2Jc\033[?25l", "a\033[Kb\033[2Jc\033[?25l", 16, "abc", 3 },
		{ "\033]0;title\007text\033]8;;http://x\033\\link",
		  "\033]0;title\007text\033]8;;http://x\033\\link", 33, "textlink", 8 },
		{ LEGACY_PROMPT, "\001\002> \001\002", 6, "> ", 2 },
		{ "日本語 text ｆｕｌｌ", "日本語 text ｆｕｌｌ", 13, "日本語 text ｆｕｌｌ", 20 },
		{ "e\xCC\x81 cafe\xCC\x81 \xE2\x80\x8Bzero\xC2\xADsoft",
		  "e\xCC\x81 cafe\xCC\x81 \xE2\x80\x8Bzero\xC2\xADsoft", 19,
		  "e\xCC\x81 cafe\xCC\x81 \xE2\x80\x8Bzero\xC2\xADsoft", 16 },
		{ "\033[31", "\033[31", 4, "\033[31", 3 },
		{ "\033]unterminated", "\033]unterminated", 14, "\033]unterminated", 13 },
		{ "\033[1;31;4mX\033[m", "X", 1, "X", 1 },
		{ "한글 🎉 ok", "한글 🎉 ok", 7, "한글 🎉 ok", 10 },
		{ "tab\there", "tab\there", 8, "tab\there", 7 },
	};
	static const struct {
		uint32_t cp;
		int width;
	} widths[] = {
		{ 0x41, 1 }, { 0x300, 0 }, { 0xAD, 1 }, { 0x1160, 0 }, { 0x3042, 2 },
		{ 0xFF21, 2 }, { 0x1F600, 2 }, { 0x200D, 0 }, { 0xFE0F, 0 }, { 0x20000, 2 },
		{ 0xE0001, 0 }, { 0x7F, 0 }, { 0x0A, 0 }, { 0x2E3A, 1 }, { 0xA0, 1 },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT_STR(sp_term_strip_sgr(cases[i].text), cases[i].no_sgr);
		SP_EXPECT_INT(sp_term_vlen(cases[i].text), cases[i].vlen);
		SP_EXPECT_STR(sp_term_strip_ansi(cases[i].text), cases[i].no_ansi);
		SP_EXPECT_INT(sp_term_width(cases[i].text), cases[i].width);
	}

	for (i = 0; i < SP_ARRAY_LEN(widths); i++)
		SP_EXPECT_INT(sp_term_cp_width(widths[i].cp), widths[i].width);

	SP_EXPECT_STR(sp_term_strip_ansi(NULL), "");
	SP_EXPECT_INT(sp_term_width(NULL), 0);
	SP_EXPECT_STR(SP_TERM_FG256(77) "x" SP_TERM_RESET, "\033[38;5;77mx\033[0m");
	SP_EXPECT_STR(SP_TERM_BGRGB(37, 59, 80), "\033[48;2;37;59;80m");
}

/**
 * @brief Ignore markers around the escape sequences of a prompt.
 */

static void test_prompt_escape(void)
{
	SP_EXPECT_STR(sp_term_prompt_escape("\033[1m> \033[0m"), LEGACY_PROMPT);
	SP_EXPECT_STR(sp_term_prompt_escape(LEGACY_PROMPT), LEGACY_PROMPT);
	SP_EXPECT_STR(sp_term_prompt_escape("plain> "), "plain> ");
	SP_EXPECT_STR(sp_term_prompt_escape("\033]0;t\007a\033[Kb"),
		      "\001\033]0;t\007\002a\001\033[K\002b");
	SP_EXPECT_INT(sp_term_width(sp_term_prompt_escape("\033[1;96m  ❯ YOU\033[K")), 7);
}

/**
 * @brief Key decoding from buffers, and key reading from a pipe.
 */

static void test_keys(void)
{
	static const struct {
		const char *bytes;
		bool final;
		size_t used;
		const char *name;
	} cases[] = {
		{ "\033[A", false, 3, "up" },
		{ "\033[1;5C", false, 6, "ctrl+right" },
		{ "\033OP", false, 3, "f1" },
		{ "\033OH", false, 3, "home" },
		{ "\033[15~", false, 5, "f5" },
		{ "\033[24~", false, 5, "f12" },
		{ "\033[3~", false, 4, "delete" },
		{ "\033[5;3~", false, 6, "alt+pageup" },
		{ "\033[Z", false, 3, "shift+tab" },
		{ "\033[1;2P", false, 6, "shift+f1" },
		{ "\033x", false, 2, "alt+x" },
		{ "\033\r", false, 2, "alt+enter" },
		{ "\003", false, 1, "ctrl+c" },
		{ "\r", false, 1, "enter" },
		{ "\t", false, 1, "tab" },
		{ "\177", false, 1, "backspace" },
		{ "a", false, 1, "a" },
		{ "\xC3\xA9z", false, 2, "é" },
		{ "\xE6\x97\xA5", false, 3, "日" },
		{ SP_TERM_PASTE_START "x", false, 6, "paste-start" },
		{ SP_TERM_PASTE_END, false, 6, "paste-end" },
		{ "\033", true, 1, "escape" },
		{ "\033\033[A", false, 1, "escape" },
		{ "\033[99q", false, 5, "unknown" },
		{ "\033[1", true, 3, "unknown" },
	};
	static const char *const incomplete[] = { "\033", "\033[", "\033[1;", "\033O", "\xE6\x97" };
	struct sp_term_key key;
	int fds[2];
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		size_t used = sp_term_key_decode(cases[i].bytes, strlen(cases[i].bytes),
						 cases[i].final, &key);

		SP_EXPECT_INT(used, cases[i].used);
		SP_EXPECT_STR(sp_term_key_name(&key), cases[i].name);
	}

	for (i = 0; i < SP_ARRAY_LEN(incomplete); i++)
		SP_EXPECT_INT(sp_term_key_decode(incomplete[i], strlen(incomplete[i]), false, &key), 0);

	sp_term_key_decode("\033[1;5C", 6, false, &key);
	SP_EXPECT(key.code == SP_TERM_KEY_RIGHT && key.ctrl && !key.alt && !key.shift);
	SP_EXPECT_STR(key.seq, "\033[1;5C");
	SP_EXPECT_INT(key.len, 6);

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	SP_EXPECT_INT(sp_term_select(fds[0], 0.01), 0);
	SP_EXPECT_INT(sp_term_read_key(fds[0], 0.01, &key), 0);
	SP_EXPECT_INT(write(fds[1], "q\033[B\xC3\xA9\033[200~\033", 13), 13);
	SP_EXPECT_INT(sp_term_select(fds[0], 0.0), 1);
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), 1);
	SP_EXPECT_STR(sp_term_key_name(&key), "q");
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), 1);
	SP_EXPECT_STR(sp_term_key_name(&key), "down");
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), 1);
	SP_EXPECT_STR(sp_term_key_name(&key), "é");
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), 1);
	SP_EXPECT(key.code == SP_TERM_KEY_PASTE_START);
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), 1);
	SP_EXPECT(key.code == SP_TERM_KEY_ESCAPE);

	close(fds[1]);
	SP_EXPECT_INT(sp_term_read_key(fds[0], 1.0, &key), -1);
	SP_EXPECT(sp_err_is(&EOFError));
	sp_err_clear();
	close(fds[0]);
}

/**
 * @brief Unbuffered reads and the non-blocking switch.
 */

static void test_nonblocking(void)
{
	char byte;
	int fds[2];

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	SP_EXPECT(!(fcntl(fds[0], F_GETFL) & O_NONBLOCK));

	SP_EXPECT_INT(sp_term_set_nonblocking(fds[0], true), 0);
	SP_EXPECT_INT(sp_term_read(fds[0], &byte, 1), -1);
	SP_EXPECT(sp_err_is(&BlockingIOError));
	sp_err_clear();
	SP_EXPECT_INT(sp_term_set_nonblocking(fds[0], false), 1);

	close(fds[1]);
	SP_EXPECT_INT(sp_term_read(fds[0], &byte, 1), 0);
	close(fds[0]);

	SP_EXPECT_INT(sp_term_set_nonblocking(fds[0], true), -1);
	SP_EXPECT(sp_err_is(&OSError));
	sp_err_clear();
}

/**
 * @brief Terminal size and the colour rule, from the environment.
 */

static void test_environment(void)
{
	int cols = 0, lines = 0;

	setenv("COLUMNS", "132", 1);
	setenv("LINES", "43", 1);
	sp_term_size(&cols, &lines);
	SP_EXPECT_INT(cols, 132);
	SP_EXPECT_INT(lines, 43);

	if (!sp_term_isatty(STDOUT_FILENO)) {
		setenv("COLUMNS", "x", 1);
		setenv("LINES", "-3", 1);
		sp_term_size_fallback(&cols, &lines, 100, 30);
		SP_EXPECT_INT(cols, 100);
		SP_EXPECT_INT(lines, 30);
		unsetenv("COLUMNS");
		sp_term_size(&cols, NULL);
		SP_EXPECT_INT(cols, 80);
		SP_EXPECT_INT(sp_term_fd_size(STDOUT_FILENO, &cols, &lines), -1);
		SP_EXPECT(sp_err_is(&OSError));
		sp_err_clear();
	}

	unsetenv("COLUMNS");
	unsetenv("LINES");

	unsetenv("NO_COLOR");
	unsetenv("COLORTERM");
	setenv("TERM", "xterm", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_16);
	setenv("TERM", "xterm-256color", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_256);
	setenv("COLORTERM", "TrueColor", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_TRUE);
	setenv("COLORTERM", "24bit", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_TRUE);
	unsetenv("COLORTERM");
	setenv("TERM", "xterm-direct", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_TRUE);
	setenv("TERM", "dumb", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_NONE);
	setenv("TERM", "", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_NONE);
	unsetenv("TERM");
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_NONE);
	setenv("TERM", "xterm-256color", 1);
	setenv("NO_COLOR", "", 1);
	SP_EXPECT(sp_term_color_depth() == SP_TERM_COLOR_NONE);
	unsetenv("NO_COLOR");

	SP_EXPECT(!sp_term_color_enabled(-1));

	setenv("LOGNAME", "", 1);
	setenv("USER", "tester", 1);
	SP_EXPECT_STR(sp_term_getuser(), "tester");
}

/**
 * @brief History entries and the history file, in both directions.
 */

static void test_history(void)
{
	static const char *const lines[] = { "one", "two words", "trois", "quatre", "ünï cödé" };
	char dir[] = "/tmp/sp_term_test.XXXXXX";
	const char *path, *other;
	size_t i;

	if (!mkdtemp(dir))
		sp_panic("mkdtemp: %s", strerror(errno));

	path = sp_cat(dir, "/history", NULL);
	other = sp_cat(dir, "/written-elsewhere", NULL);

	SP_EXPECT_INT(sp_term_history_get_length(), -1);

	for (i = 0; i < SP_ARRAY_LEN(lines); i++)
		sp_term_history_add(lines[i]);

	SP_EXPECT_INT(sp_term_history_length(), 5);
	sp_term_history_set_length(3);
	SP_EXPECT_INT(sp_term_history_write(path), 0);
	SP_EXPECT_STR(read_file(path), "trois\nquatre\nünï cödé\n");
	SP_EXPECT_INT(sp_term_history_length(), 5);

	sp_term_history_set_length(-1);
	sp_term_history_add("multi\nline");
	SP_EXPECT_INT(sp_term_history_write(path), 0);
	SP_EXPECT_STR(read_file(path), "one\ntwo words\ntrois\nquatre\nünï cödé\nmulti\nline\n");

	sp_term_history_clear();
	SP_EXPECT_INT(sp_term_history_length(), 0);
	SP_EXPECT_INT(sp_term_history_read(path), 0);
	SP_EXPECT_INT(sp_term_history_length(), 7);
	SP_EXPECT_STR(sp_term_history_item(5), "ünï cödé");
	SP_EXPECT_STR(sp_term_history_item(7), "line");

	sp_term_history_clear();
	write_file(other, "alpha\n\nbeta gamma\r\ndelta");
	SP_EXPECT_INT(sp_term_history_read(other), 0);
	SP_EXPECT_INT(sp_term_history_length(), 2);
	SP_EXPECT(sp_term_history_item(0) == NULL);
	SP_EXPECT_STR(sp_term_history_item(1), "alpha");
	SP_EXPECT_STR(sp_term_history_item(2), "beta gamma");
	SP_EXPECT(sp_term_history_item(3) == NULL);

	SP_EXPECT_INT(sp_term_history_remove(0), 0);
	SP_EXPECT_INT(sp_term_history_length(), 1);
	SP_EXPECT_STR(sp_term_history_item(1), "beta gamma");
	SP_EXPECT_INT(sp_term_history_remove(-1), -1);
	SP_EXPECT(sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "History index cannot be negative");
	sp_err_clear();
	SP_EXPECT_INT(sp_term_history_remove(7), -1);
	SP_EXPECT_STR(sp_err_msg(), "No history item at position 7");
	sp_err_clear();
	SP_EXPECT_INT(sp_term_history_replace(0, "replaced"), 0);
	SP_EXPECT_STR(sp_term_history_item(1), "replaced");

	SP_EXPECT_INT(sp_term_history_read(sp_cat(dir, "/nope", NULL)), -1);
	SP_EXPECT(sp_err_is(&FileNotFoundError));
	SP_EXPECT_STR(sp_err_msg(), "[Errno 2] No such file or directory");
	sp_err_clear();

	sp_term_history_set_length(0);
	SP_EXPECT_INT(sp_term_history_write(path), 0);
	SP_EXPECT_STR(read_file(path), "");
	SP_EXPECT_INT(sp_term_history_write(sp_cat(dir, "/no/such/dir/history", NULL)), -1);
	SP_EXPECT(sp_err_is(&FileNotFoundError));
	sp_err_clear();

	sp_term_history_set_length(-1);
	sp_term_history_clear();
	unlink(path);
	unlink(other);
	rmdir(dir);
}

/**
 * @brief Frame function of the ticker under test: counts its calls.
 *
 * @param ctx   The counter.
 * @param tick  Frame number.
 * @return "frame <tick>".
 */

static char *count_frame(void *ctx, int64_t tick)
{
	int *frames = static_cast<int*>(ctx);

	(*frames)++;

	return sp_fmt("frame %lld", (long long)tick);
}

/**
 * @brief Status line, status-aware printing, cursor sequences and the ticker.
 */

static void test_status(void)
{
	struct sp_term_ticker *ticker;
	struct sp_term_spinner *spinner;
	struct timespec nap = { 0, 30 * 1000 * 1000 };
	int frames = 0;
	char *out;

	capture_begin();
	sp_term_write("");
	sp_term_status_clear();
	sp_term_status_show("working");
	SP_EXPECT(sp_term_status_pending());
	sp_term_status_show("still working");
	sp_term_puts("a line");
	SP_EXPECT(!sp_term_status_pending());
	sp_term_printf("%d-%s", 7, "x");
	sp_term_cursor_up(2);
	sp_term_cursor_down(0);
	sp_term_cursor_column(5);
	sp_term_clear_line();
	sp_term_clear_eol();
	sp_term_cursor_visible(false);
	out = capture_end();
	SP_EXPECT_STR(out, "\r\033[Kworking\r\033[Kstill working\r\033[Ka line\n7-x\033[2A\033[5G"
			   "\r\033[K\033[K\033[?25l");

	capture_begin();
	ticker = sp_term_ticker_start(0.01, count_frame, &frames);
	SP_EXPECT(ticker != NULL);
	nanosleep(&nap, NULL);
	sp_term_ticker_stop(ticker, 1.0);
	sp_term_status_clear();
	out = capture_end();
	SP_EXPECT(frames >= 2);
	SP_EXPECT(sp_startswith(out, "\r\033[Kframe 0\r\033[Kframe 1"));
	SP_EXPECT(sp_endswith(out, "\r\033[K"));

	/* Standard output is a pipe here: the spinner must stay silent. */

	capture_begin();
	spinner = sp_term_spinner_start("Thinking…");
	sp_term_spinner_update(spinner, "Still thinking…");
	nanosleep(&nap, NULL);
	SP_EXPECT(sp_term_spinner_elapsed(spinner) > 0.0);
	sp_term_spinner_stop(spinner, "done");
	out = capture_end();
	SP_EXPECT_STR(out, "");
}

/**
 * @brief Line input from a pipe: prompts, a bracketed paste, end of input,
 *        no history.
 */

static void test_input_pipe(void)
{
	static const char data[] = "first line\nsecond\r\nthird\rno newline\n"
				   "\033[200~pasted\nlines\033[201~\nlast";
	int fds[2];
	char *out, *line;

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	SP_EXPECT_INT(write(fds[1], data, sizeof(data) - 1), (ssize_t)sizeof(data) - 1);
	close(fds[1]);
	dup2(fds[0], STDIN_FILENO);
	close(fds[0]);

	capture_begin();
	line = sp_term_input("P> ");
	out = capture_end();
	SP_EXPECT_STR(line, "first line");
	SP_EXPECT_STR(out, "P> ");

	capture_begin();
	sp_term_status_show("busy");
	line = sp_term_input(LEGACY_PROMPT);
	out = capture_end();
	SP_EXPECT_STR(line, "second\r");
	SP_EXPECT_STR(out, "\r\033[Kbusy\r\033[K" LEGACY_PROMPT);

	SP_EXPECT_STR(sp_term_input(NULL), "third\rno newline");
	SP_EXPECT_STR(sp_term_input(""), "pasted\nlines");
	SP_EXPECT_STR(sp_term_input(""), "last");
	SP_EXPECT_INT(sp_term_history_length(), 0);

	capture_begin();
	line = sp_term_input("Q");
	out = capture_end();
	SP_EXPECT(line == NULL);
	SP_EXPECT(sp_err_is(&EOFError));
	SP_EXPECT_STR(sp_err_msg(), "EOF when reading a line");
	SP_EXPECT_STR(out, "Q");
	sp_err_clear();
}

/**
 * @brief Raw and cbreak modes on a pseudo-terminal, and their restore.
 */

static void test_modes(void)
{
	struct termios before, saved, now;
	int master, slave, fds[2], cols = 0, lines = 0;
	struct winsize ws = { .ws_row = 24, .ws_col = 48 };

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	SP_EXPECT_INT(sp_term_getattr(fds[0], &now), -1);
	SP_EXPECT(sp_err_is(&TermiosError) && !sp_err_is(&OSError));
	SP_EXPECT_STR(sp_err_msg(), "(25, 'Inappropriate ioctl for device')");
	SP_EXPECT_STR(sp_err_format(), "termios.error: (25, 'Inappropriate ioctl for device')");
	sp_err_clear();
	SP_EXPECT_INT(sp_term_setcbreak(fds[0], &saved), -1);
	sp_err_clear();
	SP_EXPECT(!sp_term_isatty(fds[0]));
	close(fds[0]);
	close(fds[1]);

	if (openpty(&master, &slave, NULL, NULL, &ws) != 0) {
		fprintf(stderr, "no pseudo-terminal: mode checks skipped\n");

		return;
	}

	SP_EXPECT(sp_term_isatty(slave));
	SP_EXPECT_INT(sp_term_fd_size(slave, &cols, &lines), 0);
	SP_EXPECT_INT(cols, 48);
	SP_EXPECT_INT(lines, 24);
	SP_EXPECT_INT(sp_term_getattr(slave, &before), 0);
	SP_EXPECT((before.c_lflag & ICANON) && (before.c_lflag & ECHO));

	SP_EXPECT_INT(sp_term_setcbreak(slave, &saved), 0);
	SP_EXPECT_INT(sp_term_getattr(slave, &now), 0);
	SP_EXPECT(!(now.c_lflag & (ICANON | ECHO)) && (now.c_lflag & ISIG) && (now.c_oflag & OPOST));
	SP_EXPECT(now.c_cc[VMIN] == 1 && now.c_cc[VTIME] == 0);
	SP_EXPECT(saved.c_lflag == before.c_lflag);
	SP_EXPECT_INT(sp_term_setattr(slave, TCSANOW, &saved), 0);

	SP_EXPECT_INT(sp_term_setraw(slave, &saved), 0);
	SP_EXPECT_INT(sp_term_getattr(slave, &now), 0);
	SP_EXPECT(!(now.c_lflag & (ICANON | ECHO | ISIG | IEXTEN)) && !(now.c_oflag & OPOST));
	SP_EXPECT(!(now.c_iflag & (ICRNL | IXON)) && (now.c_cflag & CSIZE) == CS8);
	SP_EXPECT_INT(sp_term_setattr(slave, TCSANOW, &saved), 0);
	SP_EXPECT_INT(sp_term_getattr(slave, &now), 0);
	SP_EXPECT(now.c_lflag == before.c_lflag && now.c_iflag == before.c_iflag &&
		  now.c_oflag == before.c_oflag);

	close(slave);
	close(master);
}

static int report_fd = -1;

/**
 * @brief Sends one line of result from the edited child to the test.
 *
 * @param text  Line to send, without newline.
 */

static void report(const char *text)
{
	char *line = sp_cat(text, "\n", NULL);

	if (write(report_fd, line, strlen(line)) < 0)
		_exit(3);
}

/**
 * @brief Completer of the edited child: two commands, and a trace of the call.
 *
 * @param ctx    Unused.
 * @param text   Word being completed.
 * @param state  Candidate number.
 * @return The candidate, or NULL.
 */

static const char *child_completer(void *ctx, const char *text, int state)
{
	static const char *const commands[] = { "/search", "/session" };
	static int next;

	(void)ctx;

	if (state == 0) {
		next = 0;
		report(sp_fmt("COMPLETE %s|%lld", sp_term_get_line_buffer(),
			      (long long)sp_term_get_endidx()));
	}

	while (next < (int)SP_ARRAY_LEN(commands)) {
		const char *candidate = commands[next++];

		if (sp_startswith(candidate, text))
			return candidate;
	}

	return NULL;
}

/**
 * @brief The edited child: reads lines on its terminal and reports them.
 */

[[noreturn]] static void editor_child(void)
{
	sp_sigint_install();
	sp_term_set_completer_delims(" \t\n");
	sp_term_set_completer(child_completer, NULL);

	for (;;) {
		char *line = sp_term_input(LEGACY_PROMPT);

		if (line) {
			report(sp_cat("VALUE ", sp_json_dumps_ex(spv_str(line), SP_JSON_UNICODE, -1), NULL));
			continue;
		}

		if (sp_err_is(&KeyboardInterrupt)) {
			sp_err_clear();
			report("INTERRUPTED");
			continue;
		}

		report(sp_fmt("%s %lld %s", sp_err_type()->name, (long long)sp_term_history_length(),
			      sp_or(sp_term_history_item(1), "")));
		break;
	}

	fflush(stdout);
	_exit(0);
}

static struct sp_buf *screen;
static struct sp_buf *reports;

/**
 * @brief Collects the child's terminal output and reports until a report
 *        line arrives or the terminal showed a marker.
 *
 * @param master   The terminal's master side.
 * @param reports_fd  Where the child's reports come from.
 * @param marker   Text to wait for on the terminal, or NULL to wait for a
 *                 report line.
 * @return The report line without its newline, "" when the marker showed;
 *         NULL after five seconds of waiting.
 */

static const char *child_wait(int master, int reports_fd, const char *marker)
{
	struct pollfd fds[2] = { { .fd = master, .events = POLLIN },
				 { .fd = reports_fd, .events = POLLIN } };
	char block[4096];
	int rounds;

	for (rounds = 0; rounds < 100; rounds++) {
		ssize_t n;
		char *head, *tail;

		if (marker && screen->len && sp_contains(sp_buf_str(screen), marker))
			return "";

		if (!marker && reports->len && sp_partition(sp_buf_str(reports), "\n", &head, &tail)) {
			reports = sp_buf_new();
			sp_buf_add(reports, tail);

			return head;
		}

		if (poll(fds, 2, 50) <= 0)
			continue;

		if (fds[0].revents & POLLIN) {
			n = read(master, block, sizeof(block));

			if (n > 0)
				sp_buf_addn(screen, block, (size_t)n);
		}

		if (fds[1].revents & POLLIN) {
			n = read(reports_fd, block, sizeof(block));

			if (n > 0)
				sp_buf_addn(reports, block, (size_t)n);
		}
	}

	return NULL;
}

/**
 * @brief Types on the child's terminal once the editor is reading it.
 *
 * Between two lines the terminal is back in canonical mode, where the
 * kernel itself would handle erase and end-of-file keys typed ahead: like
 * a person, the test waits for the editor first.
 *
 * @param master  The terminal's master side.
 * @param keys    Bytes to send.
 */

static void child_type(int master, const char *keys)
{
	struct timespec nap = { 0, 5 * 1000 * 1000 };
	struct termios mode;
	int rounds;

	for (rounds = 0; rounds < 400; rounds++) {
		if (tcgetattr(master, &mode) == 0 && !(mode.c_lflag & ICANON))
			break;

		nanosleep(&nap, NULL);
	}

	if (write(master, keys, strlen(keys)) < 0)
		sp_panic("write: %s", strerror(errno));
}

/**
 * @brief Line editing on a pseudo-terminal: editing keys, history recall,
 *        pasted text, UTF-8, a line past the canonical limit, completion,
 *        interrupt and end of input.
 */

static void test_editor(void)
{
	struct winsize ws = { .ws_row = 24, .ws_col = 100 };
	struct timespec nap = { 0, 20 * 1000 * 1000 };
	int master, fds[2], status = 0, rounds;
	pid_t pid;

	if (pipe(fds) != 0)
		sp_panic("pipe: %s", strerror(errno));

	setenv("TERM", "xterm-256color", 1);
	setenv("HOME", "/nonexistent", 1);
	fflush(NULL);
	pid = forkpty(&master, NULL, NULL, &ws);

	if (pid < 0) {
		fprintf(stderr, "no pseudo-terminal: line editing checks skipped\n");

		return;
	}

	if (pid == 0) {
		close(fds[0]);
		report_fd = fds[1];
		editor_child();
	}

	close(fds[1]);
	screen = sp_buf_new();
	reports = sp_buf_new();

	/* The prompt's sequences reach the terminal, its last one included. */

	SP_EXPECT(child_wait(master, fds[0], "\033[1m> \033[0m") != NULL);
	SP_EXPECT(sp_contains(sp_buf_str(screen), SP_TERM_PASTE_ON));

	child_type(master, "trajectory\001Analyze \005 now\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"Analyze trajectory now\"");

	child_type(master, "\033[A\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"Analyze trajectory now\"");

	child_type(master, SP_TERM_PASTE_START "line one\nsecond\tline\rthird" SP_TERM_PASTE_END " end\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL),
		      "VALUE \"line one\\nsecond\\tline\\nthird end\"");

	child_type(master, "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\177\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"caf\xC3\xA9 \xE6\x97\xA5\"");

	/* Left, Delete, Ctrl+W, Ctrl+K and Ctrl+U edit in place. */

	child_type(master, "abc\033[D\033[D\033[3~ one two\027three\001\013\025kept\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"kept\"");
	child_type(master, "x one two\027\001\006\013\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"x\"");

	child_type(master, sp_cat(sp_repeat("y", 5000), "\r", NULL));
	SP_EXPECT_STR(child_wait(master, fds[0], NULL),
		      sp_cat("VALUE \"", sp_repeat("y", 5000), "\"", NULL));

	child_type(master, "\xC3\xA9 /sea\t");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "COMPLETE \xC3\xA9 /sea|6");
	child_type(master, "x\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"\xC3\xA9 /search x\"");

	/* Two candidates sharing no more than the word are listed. */

	child_type(master, "/se\t");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "COMPLETE /se|3");
	SP_EXPECT(child_wait(master, fds[0], "/search  /session") != NULL);
	child_type(master, "s\t");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "COMPLETE /ses|4");
	child_type(master, "\r");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "VALUE \"/session \"");

	child_type(master, "abandoned\003");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "INTERRUPTED");

	child_type(master, "\004");
	SP_EXPECT_STR(child_wait(master, fds[0], NULL), "EOFError 8 Analyze trajectory now");

	for (rounds = 0; rounds < 100 && waitpid(pid, &status, WNOHANG) == 0; rounds++)
		nanosleep(&nap, NULL);

	if (rounds == 100) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}

	SP_EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	SP_EXPECT(sp_contains(sp_buf_str(screen), SP_TERM_PASTE_OFF));
	close(master);
	close(fds[0]);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_ansi);
	SP_RUN(test_prompt_escape);
	SP_RUN(test_keys);
	SP_RUN(test_nonblocking);
	SP_RUN(test_environment);
	SP_RUN(test_history);
	SP_RUN(test_status);
	SP_RUN(test_modes);
	SP_RUN(test_editor);
	SP_RUN(test_input_pipe);

	return sp_test_report();
}
