/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/event_stream: the test is both ends of the stream, its own
 * standard descriptors being pipes.
 */

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_term.h>
#include <common/sp_test.h>

#include <client/cli/event_stream.h>
#include <client/cli/terminal_ui.h>

static int to_session;
static FILE *from_session;

/**
 * @brief Sends one request, as the operator's program does.
 *
 * @param text  The request's line.
 */

static void request(const char *text)
{
	SP_EXPECT_INT(dprintf(to_session, "%s\n", text), (int)strlen(text) + 1);
}

/**
 * @brief Reads the next event.
 *
 * @return The event.
 */

static sp_val *event(void)
{
	char *text = NULL;
	size_t size = 0;

	SP_EXPECT(getline(&text, &size, from_session) > 0);

	return sp_json_loads(text);
}

/**
 * @brief Printed text, structured events, and what the programs run print.
 */

static void test_output(void)
{
	sp_val *got;

	sp_print("\033[2mhello\033[0m");
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "text");
	SP_EXPECT_STR(spv_get_str(got, "text"), "hello\n");

	/* A line without its end goes before the next event, not after it. */

	printf("half");
	terminal_ui_print_assistant("**bold** é");
	SP_EXPECT_STR(spv_get_str(event(), "text"), "half");
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "assistant");
	SP_EXPECT_STR(spv_get_str(got, "text"), "**bold** é");

	terminal_ui_tool_step("Read", "a/b.c", NULL);
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "tool");
	SP_EXPECT_STR(spv_get_str(got, "name"), "Read");
	SP_EXPECT_STR(spv_get_str(got, "arg"), "a/b.c");

	terminal_ui_show_diff("a\nb", "a\nc", 1);
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "diff");
	SP_EXPECT_STR(spv_get_str(got, "text"), "-b\n+c\n");

	SP_EXPECT_INT(system("echo child"), 0);
	SP_EXPECT_STR(spv_get_str(event(), "text"), "child\n");
}

/**
 * @brief Questions: the answer of another one, an approval, a refusal, a line.
 */

static void test_ask(void)
{
	sp_val *got;

	request("{\"type\":\"message\",\"text\":\"later\"}");
	event_stream_propose("/nonexistent/new.c", "x\n");

	/* Answered before it is asked: the identifiers are known to the test. */

	request("{\"type\":\"noise\"}");
	SP_EXPECT_STR(spv_get_str(event_stream_read(), "text"), "later");
	SP_EXPECT_STR(spv_get_str(event_stream_read(), "type"), "noise");

	if (!fork()) {
		usleep(200000);
		request("{\"type\":\"answer\",\"id\":99,\"approved\":true}");
		request("{\"type\":\"answer\",\"id\":1,\"approved\":true}");
		usleep(200000);
		request("{\"type\":\"interrupt\"}");
		usleep(200000);
		request("{\"type\":\"answer\",\"id\":3,\"text\":\"a line\"}");
		_exit(0);
	}

	SP_EXPECT(event_stream_confirm("Modify \033[1mnew.c\033[0m ?"));
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "ask");
	SP_EXPECT_STR(spv_get_str(got, "prompt"), "Modify new.c ?");
	SP_EXPECT_STR(spv_get_str(spv_get(got, "change"), "after"), "x\n");
	SP_EXPECT(!spv_truthy(spv_get(spv_get(got, "change"), "before")));
	SP_EXPECT(spv_truthy(spv_get(event(), "answered")));

	SP_EXPECT(!event_stream_confirm("Run ?"));
	SP_EXPECT(!spv_has(event(), "change"));
	SP_EXPECT(!spv_truthy(spv_get(event(), "answered")));

	SP_EXPECT_STR(sp_term_input("File: "), "a line");
	SP_EXPECT_STR(spv_get_str(event(), "kind"), "input");
	event();
}

/**
 * @brief The editor: announced, then an action answered, then one interrupted.
 */

static void test_editor(void)
{
	sp_val *got;

	SP_EXPECT(!event_stream_has_editor());
	request("{\"type\":\"editor\"}");
	request("{\"type\":\"noise\"}");
	SP_EXPECT_STR(spv_get_str(event_stream_read(), "type"), "noise");
	SP_EXPECT(event_stream_has_editor());

	if (!fork()) {
		usleep(200000);
		request("{\"type\":\"editor_result\",\"id\":4,\"status\":\"ok\",\"text\":\"done\"}");
		usleep(200000);
		request("{\"type\":\"interrupt\"}");
		_exit(0);
	}

	got = event_stream_editor("open", spv_dict_of("path", spv_str("a.c"), NULL));
	SP_EXPECT_STR(spv_get_str(got, "text"), "done");
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "editor");
	SP_EXPECT_STR(spv_get_str(got, "action"), "open");
	SP_EXPECT_STR(spv_get_str(spv_get(got, "arguments"), "path"), "a.c");
	SP_EXPECT(spv_truthy(spv_get(event(), "answered")));

	SP_EXPECT(!event_stream_editor("state", spv_dict()));
	event();
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "editor_done");
	SP_EXPECT(!spv_truthy(spv_get(got, "answered")));
}

/**
 * @brief A change of a file, and an interrupt, which only a running turn gets.
 */

static void test_change_and_interrupt(void)
{
	char path[] = "/tmp/spearka-events-XXXXXX";
	int fd = mkstemp(path);
	sp_val *got;
	char *before;

	SP_EXPECT_INT(write(fd, "old\n", 4), 4);
	before = event_stream_text_of(path);
	SP_EXPECT_STR(before, "old\n");
	event_stream_changed(path, before);
	SP_EXPECT_INT(write(fd, "new\n", 4), 4);
	event_stream_changed(path, before);
	got = event();
	SP_EXPECT_STR(spv_get_str(got, "type"), "change");
	SP_EXPECT_STR(spv_get_str(got, "before"), "old\n");
	SP_EXPECT_STR(spv_get_str(got, "after"), "old\nnew\n");
	close(fd);
	unlink(path);

	sp_sigint_install();
	request("{\"type\":\"interrupt\"}");
	request("{\"type\":\"noise\"}");
	SP_EXPECT(event_stream_read() != NULL);
	SP_EXPECT(!sp_sigint_pending());

	event_stream_state(true);
	SP_EXPECT_STR(spv_get_str(event(), "state"), "busy");
	request("{\"type\":\"interrupt\"}");
	request("{\"type\":\"noise\"}");
	SP_EXPECT(event_stream_read() != NULL);
	SP_EXPECT(sp_sigint_pending());
	sp_sigint_clear();
	event_stream_state(false);
	event();

	close(to_session);
	SP_EXPECT(!event_stream_read());
	SP_EXPECT(sp_err_is(&EOFError));
	sp_err_clear();
}

/**
 * @brief Entry point of the test.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	int in[2], out[2];

	sp_init();
	alarm(60);
	SP_EXPECT(!event_stream_on());
	SP_EXPECT_INT(pipe2(in, O_CLOEXEC), 0);
	SP_EXPECT_INT(pipe2(out, O_CLOEXEC), 0);
	dup2(in[0], STDIN_FILENO);
	dup2(out[1], STDOUT_FILENO);
	to_session = in[1];
	from_session = fdopen(out[0], "r");
	SP_EXPECT_INT(event_stream_start(), 0);
	SP_EXPECT(event_stream_on());

	SP_RUN(test_output);
	SP_RUN(test_ask);
	SP_RUN(test_editor);
	SP_RUN(test_change_and_interrupt);

	return sp_test_report();
}
