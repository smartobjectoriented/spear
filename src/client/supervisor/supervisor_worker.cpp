/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Starts the worker session a supervisor plan names, through the bridge, and
 * waits until it is idle.
 */

#include <client/supervisor/supervisor_worker.h>

#include <client/bridge/bridge_watch.h>

/**
 * @brief Writes a session value the way the operator reads it.
 *
 * @param value  The value; NULL when the answer does not hold it.
 * @return Its text; "None" for NULL.
 */

static const char *shown(const sp_val *value)
{
	return value ? spv_to_str(value) : "None";
}

/**
 * @brief Tells whether a session answer reports a given state.
 *
 * @param session  The session dict.
 * @param state    The state to test for.
 * @return true when its "state" is that string.
 */

static bool in_state(const sp_val *session, const char *state)
{
	const char *value = spv_get_str(session, "state");

	return value && !strcmp(value, state);
}

/**
 * @brief Starts the session and follows it while it is still opening.
 *
 * A session takes minutes to open on a new image, so this waits a page of
 * 20 seconds at a time, 30 pages at most.
 *
 * @param client     The bridge.
 * @param arguments  Arguments of start_session.
 * @param name       Receives the session's id.
 * @return The session's last known state; NULL with a pending error.
 * @exception WatchError when the bridge refuses or cannot be reached.
 * @exception KeyError when the bridge's answer names no session.
 */

static sp_val *open_session(Client *client, const sp_val *arguments, const char **name)
{
	sp_val *session, *page;
	int round;

	session = client->get_call("start_session", arguments);
	if (!session)
		return NULL;

	if (!spv_has(session, "session"))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'session'"));

	*name = shown(spv_get(session, "session"));
	fprintf(stderr, "spearka-chat supervisor: worker session %s starting\n", *name);
	for (round = 0; round < 30; round++) {
		if (!in_state(session, "running"))
			break;

		page = client->get_call("wait",
				   spv_dict_of("session", spv_str(*name), "wait_seconds",
					       spv_int(20), NULL));
		if (!page)
			return NULL;

		session = spv_copy(session);
		spv_update(session, page);
	}

	return session;
}

/**
 * @brief Gives the last three lines of a session's console.
 *
 * @param client  The bridge.
 * @param name    The session's id.
 * @return The lines joined by newlines; NULL with a pending error.
 */

static char *console_tail(Client *client, const char *name)
{
	Strv *lines, *tail = Strv::create();
	sp_val *last;
	size_t i;

	last = client->get_call("read_output",
			   spv_dict_of("session", spv_str(name), "cursor", spv_int(0), NULL));
	if (!last)
		return NULL;

	lines = sp_splitlines(spv_str_or(spv_get(last, "output"), ""), false);
	for (i = lines->len > 3 ? lines->len - 3 : 0; i < lines->len; i++)
		tail->push(lines->items[i]);

	return sp_join("\n", tail);
}

/**
 * @brief Entry point of spearka-chat supervisor worker.
 *
 *     spearka-chat supervisor worker URL STATE_DIR CWD GROUP
 *
 * URL is the bridge's MCP endpoint, STATE_DIR the state directory holding
 * its token; an empty CWD or GROUP is not passed on. Prints the session's id
 * on the standard output once it is idle, progress on the standard error.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when the session is idle; 1 when the bridge refused or the
 *         session did not become idle; 2 on a usage error.
 */

int SupervisorWorker::main(int argc, char **argv)
{
	const char *name = NULL;
	Client *client;
	sp_val *arguments, *session;
	char *token, *tail;

	if (sp_app_help(argc, argv,
			"URL STATE_DIR CWD GROUP\n"
			"\n"
			"Starts the worker session a supervisor plan names, through the bridge\n"
			"at URL, and prints its id once it is idle."))
		return 0;

	if (argc != 5) {
		fprintf(stderr, "usage: spearka-chat supervisor worker URL STATE_DIR CWD GROUP\n");

		return 2;
	}

	token = bridge_watch_load_token(argv[2]);
	if (!token)
		goto fail;

	client = Client::create(argv[1], token);
	arguments = spv_dict_of("wait_seconds", spv_int(20), "args",
				spv_list_of(2, spv_str("--fresh"), spv_str("--single-root")), NULL);
	if (!sp_empty(argv[3]))
		spv_set_str(arguments, "cwd", argv[3]);

	if (!sp_empty(argv[4]))
		spv_set_str(arguments, "group", argv[4]);

	session = open_session(client, arguments, &name);
	if (!session) {
		if (!sp_err_is(&WatchError))
			goto fail;

		fprintf(stderr, "spearka-chat supervisor: %s\n", sp_err_msg());

		return 1;
	}

	if (!in_state(session, "idle")) {
		tail = console_tail(client, name);
		if (!tail)
			goto fail;

		fprintf(stderr, "spearka-chat supervisor: worker session %s is %s, not idle:\n%s\n", name,
			shown(spv_get(session, "state")), tail);

		return 1;
	}

	fprintf(stderr, "spearka-chat supervisor: worker session %s idle, in %s\n", name,
		shown(spv_get(session, "cwd")));
	printf("%s\n", name);

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}
