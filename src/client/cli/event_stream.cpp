/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The session as a stream of events, for a program that shows it.
 *
 * One thread reads the requests, so that an interrupt is heard while a turn
 * runs: `docker exec` forwards no signal, the request is the only way in.
 */

#include <client/cli/event_stream.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_term.h>
#include <common/sp_thread.h>

/* Seconds a turn is given to stop once its reader is gone. */

#define GONE_GRACE 20

static bool on;
static int out_fd = -1;
static int in_fd = -1;
static int printed_fd = -1;

/* The order of the events; `line` is the text printed without its newline yet. */

static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;
static Buf *line;

/* What the reading thread hands over. */

static pthread_mutex_t in_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t in_cond = PTHREAD_COND_INITIALIZER;
static Vec *requests;
static bool ended;
static bool busy;
static int64_t asked;
static bool waiting;
static sp_val *answer;
static bool editor;

static const char *proposed_path;
static const char *proposed_after;

/**
 * @brief Tells whether the session is a stream of events.
 *
 * @return True after event_stream_start().
 */

bool event_stream_on(void)
{
	return on;
}

/**
 * @brief Writes one event on the protocol's descriptor.
 *
 * Called with the lock of the output held.
 *
 * @param event  The event.
 */

static void send(const sp_val *event)
{
	char *text = sp_json_dumps(event);
	const char *p;
	size_t left;

	if (!text) {
		sp_err_clear();

		return;
	}

	text = sp_cat(text, "\n", NULL);

	for (p = text, left = strlen(text); left;) {
		ssize_t n = write(out_fd, p, left);

		if (n < 0 && errno == EINTR)
			continue;

		if (n < 0)
			return;

		p += n;
		left -= (size_t)n;
	}
}

/**
 * @brief Sends printed text as an event, without its terminal styles.
 *
 * Called with the lock of the output held.
 *
 * @param text  The text.
 */

static void send_text(const char *text)
{
	send(spv_dict_of("type", spv_str("text"), "text", spv_str(sp_term_strip_ansi(text)), NULL));
}

/**
 * @brief Write function of the standard output: whole lines become text events.
 *
 * @param cookie  Unused.
 * @param buf     Bytes printed.
 * @param size    How many.
 * @return size.
 */

static ssize_t print_write(void *cookie, const char *buf, size_t size)
{
	size_t whole = size;

	pthread_mutex_lock(&out_lock);

	while (whole && buf[whole - 1] != '\n')
		whole--;

	if (whole) {
		line->addn(buf, whole);
		send_text(line->str());
		line = Buf::create();
	}

	line->addn(buf + whole, size - whole);
	pthread_mutex_unlock(&out_lock);

	return (ssize_t)size;
}

/**
 * @brief Body of the thread that prints what the session's programs print.
 *
 * @param ctx  Unused.
 */

static void printed_thread(void *ctx)
{
	char buf[4096];
	ssize_t n;

	while ((n = read(printed_fd, buf, sizeof(buf))) != 0) {
		if (n < 0 && errno != EINTR)
			return;

		if (n > 0)
			print_write(NULL, buf, (size_t)n);
	}
}

/**
 * @brief Hands one request over, or acts on it at once.
 *
 * @param request  The request.
 */

static void take(sp_val *request)
{
	const char *type = sp_or(spv_get_str(request, "type"), "");

	pthread_mutex_lock(&in_lock);

	if (sp_streq(type, "editor")) {
		editor = true;
	} else if (sp_streq(type, "answer") || sp_streq(type, "editor_result")) {
		if (waiting && spv_as_int(spv_get(request, "id"), 0) == asked) {
			answer = request;
			waiting = false;
		}
	} else if (sp_streq(type, "interrupt")) {
		waiting = false;

		if (busy)
			kill(getpid(), SIGINT);
	} else {
		requests->push(request);
	}

	pthread_cond_broadcast(&in_cond);
	pthread_mutex_unlock(&in_lock);
}

/**
 * @brief Ends the session of a reader that is gone.
 *
 * The turn is stopped as an interrupt stops it, so that what it did is kept;
 * one that does not stop is forced, then the process.
 */

static void gone(void)
{
	bool working;

	pthread_mutex_lock(&in_lock);
	ended = true;
	waiting = false;
	working = busy;
	pthread_cond_broadcast(&in_cond);
	pthread_mutex_unlock(&in_lock);

	if (working)
		kill(getpid(), SIGINT);

	sleep(GONE_GRACE);
	kill(getpid(), SIGINT);
	sleep(GONE_GRACE);
	_exit(1);
}

/**
 * @brief Body of the thread that reads the requests.
 *
 * @param ctx  Unused.
 */

static void request_thread(void *ctx)
{
	FILE *in = fdopen(in_fd, "r");
	char *text = NULL;
	size_t size = 0;
	sigset_t signals;

	sigemptyset(&signals);
	sigaddset(&signals, SIGINT);
	pthread_sigmask(SIG_BLOCK, &signals, NULL);

	while (in && getline(&text, &size, in) >= 0) {
		sp_val *request = sp_json_loads(text);

		if (spv_is_dict(request)) {
			take(request);
		} else {
			sp_err_clear();
			event_stream_emit("error", spv_dict_of("code", spv_str("bad_request"), "text",
							       spv_str("a request is one JSON object per line"),
							       NULL));
		}
	}

	gone();
}

/**
 * @brief Answers a question of the line editor's callers through an event.
 *
 * @param prompt  The question.
 * @return The answer; NULL with a pending error.
 * @exception EOFError when none came.
 */

static char *asked_line(const char *prompt);

/**
 * @brief Turns the session into a stream of events.
 *
 * The descriptors of the protocol are moved out of reach of the programs the
 * session runs: what those print becomes text events, and they read nothing.
 *
 * @return 0, or -1 with a pending error.
 * @exception OSError when the descriptors cannot be set up.
 */

int event_stream_start(void)
{
	cookie_io_functions_t io = { .write = print_write };
	int ends[2], null;
	FILE *stream;

	if (on)
		return 0;

	fflush(stdout);
	null = open("/dev/null", O_RDONLY | O_CLOEXEC);
	in_fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
	out_fd = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);

	if (null < 0 || in_fd < 0 || out_fd < 0 || pipe2(ends, O_CLOEXEC) < 0 ||
	    dup2(null, STDIN_FILENO) < 0 || dup2(ends[1], STDOUT_FILENO) < 0)
		return SP_RAISE_INT(&OSError, "--events: %s", strerror(errno));

	close(null);
	close(ends[1]);
	printed_fd = ends[0];
	line = Buf::create();
	requests = Vec::create();
	stream = fopencookie(NULL, "w", io);

	if (!stream)
		return SP_RAISE_INT(&OSError, "--events: %s", strerror(errno));

	setvbuf(stream, NULL, _IOLBF, BUFSIZ);
	stdout = stream;
	on = true;
	sp_term_set_input_hook(asked_line);

	if (!Thread::spawn(printed_thread, NULL, "events-printed", true) ||
	    !Thread::spawn(request_thread, NULL, "events-requests", true))
		return -1;

	return 0;
}

/**
 * @brief Sends one event; does nothing when the stream is off.
 *
 * Text printed before it is sent first.
 *
 * @param type   Type of the event.
 * @param event  Its fields, a dict this call completes; NULL for none.
 */

void event_stream_emit(const char *type, sp_val *event)
{
	sp_val *whole = spv_dict_of("type", spv_str(type), NULL);
	const char *key;
	sp_val *value;

	if (!on)
		return;

	SPV_DICT_FOREACH(event, key, value)
		spv_set(whole, key, value);

	fflush(stdout);
	pthread_mutex_lock(&out_lock);

	if (*line->str()) {
		send_text(line->str());
		line = Buf::create();
	}

	send(whole);
	pthread_mutex_unlock(&out_lock);
}

/**
 * @brief Says whether the session waits for a message or works on one.
 *
 * @param working  Whether it works.
 */

void event_stream_state(bool working)
{
	if (!on)
		return;

	pthread_mutex_lock(&in_lock);
	busy = working;
	pthread_mutex_unlock(&in_lock);
	event_stream_emit("state", spv_dict_of("state", spv_str(working ? "busy" : "idle"), NULL));
}

/**
 * @brief Waits for the next request of the operator's program.
 *
 * @return The request, a dict with its `type`; NULL with a pending error.
 * @exception EOFError when the input ended.
 */

sp_val *event_stream_read(void)
{
	sp_val *request = NULL;

	pthread_mutex_lock(&in_lock);

	while (!requests->len && !ended)
		pthread_cond_wait(&in_cond, &in_lock);

	if (requests->len && !ended)
		request = static_cast<sp_val*>(requests->pop(0));

	pthread_mutex_unlock(&in_lock);

	if (!request)
		return static_cast<sp_val*>(sp_raise(&EOFError, "the reader of the events is gone"));

	return request;
}

/**
 * @brief Sends an event that has an answer, and waits for it.
 *
 * @param type   Type of the event.
 * @param after  Type of the event that closes it, answered or not.
 * @param event  Its fields, which get the identifier.
 * @return The answer, a dict; NULL when none came.
 */

static sp_val *exchange(const char *type, const char *after, sp_val *event)
{
	sp_val *given;

	pthread_mutex_lock(&in_lock);
	asked++;
	answer = NULL;
	waiting = !ended;
	spv_set(event, "id", spv_int(asked));
	pthread_mutex_unlock(&in_lock);
	event_stream_emit(type, event);
	pthread_mutex_lock(&in_lock);

	while (waiting)
		pthread_cond_wait(&in_cond, &in_lock);

	given = answer;
	pthread_mutex_unlock(&in_lock);

	/* Whoever shows the question takes it down, also when nobody answered it. */

	event_stream_emit(after, spv_dict_of("id", spv_int(asked), "answered",
					     spv_bool(given != NULL), NULL));

	return given;
}

/**
 * @brief Sends a question and waits for its answer.
 *
 * @param kind    "confirm" or "input".
 * @param prompt  The question.
 * @return The answer, a dict; NULL when none came.
 */

static sp_val *ask(const char *kind, const char *prompt)
{
	sp_val *event = spv_dict_of("kind", spv_str(kind), "prompt",
				    spv_str(sp_strip(sp_term_strip_ansi(prompt))), NULL);

	if (proposed_path) {
		char *before = event_stream_text_of(proposed_path);

		spv_set(event, "change",
			spv_dict_of("path", spv_str(proposed_path), "before",
				    before ? spv_str(before) : NULL, "after",
				    spv_str(proposed_after), NULL));
		event_stream_propose(NULL, NULL);
	}

	return exchange("ask", "asked", event);
}

/**
 * @brief Asks the operator to approve an action.
 *
 * @param prompt  The question, in terminal styles or without.
 * @return True when approved; false too when the turn is interrupted or the
 *         input ended.
 */

bool event_stream_confirm(const char *prompt)
{
	sp_val *given = ask("confirm", prompt);
	sp_val *approved = spv_get(given, "approved");

	return spv_is_bool(approved) && spv_truthy(approved);
}

static char *asked_line(const char *prompt)
{
	sp_val *given = ask("input", prompt);
	const char *text = spv_get_str(given, "text");

	if (!text)
		return static_cast<char*>(sp_raise(&EOFError, "no answer"));

	return sp_strdup(text);
}

/**
 * @brief Tells whether the operator's program is an editor SPEARKA may act in.
 *
 * @return True once the program said so.
 */

bool event_stream_has_editor(void)
{
	bool has;

	pthread_mutex_lock(&in_lock);
	has = editor && !ended;
	pthread_mutex_unlock(&in_lock);

	return on && has;
}

/**
 * @brief Asks the operator's editor for one action and waits for its answer.
 *
 * @param action     The action.
 * @param arguments  Its arguments, a dict.
 * @return The answer, a dict with `status` and `text`; NULL when the turn was
 *         interrupted or the input ended.
 */

sp_val *event_stream_editor(const char *action, const sp_val *arguments)
{
	return exchange("editor", "editor_done",
			spv_dict_of("action", spv_str(action), "arguments",
				    spv_copy(arguments), NULL));
}

/**
 * @brief Attaches the change of a file to the next question.
 *
 * @param path   The file; NULL forgets the change attached before.
 * @param after  The text it would hold.
 */

void event_stream_propose(const char *path, const char *after)
{
	if (!on)
		return;

	if (path && strlen(sp_or(after, "")) > EVENT_STREAM_FILE_BYTES)
		path = NULL;

	proposed_path = path;
	proposed_after = path ? sp_or(after, "") : NULL;
}

/**
 * @brief Tells a file that is not text, by a zero byte near its start.
 *
 * @param path  The file.
 * @return True for such a file, and for one that cannot be read.
 */

static bool binary(const char *path)
{
	FILE *file = fopen(path, "re");
	char start[8192];
	size_t n;

	if (!file)
		return true;

	n = fread(start, 1, sizeof(start), file);
	fclose(file);

	return memchr(start, 0, n) != NULL;
}

/**
 * @brief The text a file holds before a write, for event_stream_changed().
 *
 * @param path  The file.
 * @return Its text; NULL when the stream is off, the file does not exist or
 *         its text is not sent.
 */

char *event_stream_text_of(const char *path)
{
	struct sp_err_state *pending;
	char *text = NULL;

	if (!on || !sp_fs_is_file(path))
		return NULL;

	pending = sp_err_fetch();

	if (sp_fs_getsize(path) <= EVENT_STREAM_FILE_BYTES && !binary(path))
		text = sp_fs_read_text_ex(path, SP_DECODE_REPLACE, true);

	sp_err_clear();
	sp_err_restore(pending);

	return text;
}

/**
 * @brief Reports a file the session changed.
 *
 * @param path    The file.
 * @param before  Its text before; NULL when it did not exist.
 */

void event_stream_changed(const char *path, const char *before)
{
	char *after;

	if (!on)
		return;

	after = event_stream_text_of(path);

	if (before && after && sp_streq(before, after))
		return;

	event_stream_emit("change", spv_dict_of("path", spv_str(path), "before",
						before ? spv_str(before) : NULL, "after",
						after ? spv_str(after) : NULL, "exists",
						spv_bool(sp_fs_is_file(path)), NULL));
}
