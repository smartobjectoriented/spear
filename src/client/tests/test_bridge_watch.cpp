/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the session follower: tail alignment, messages in place, notices. */

#include <client/bridge/bridge_watch.h>
#include <common/sp_test.h>

/**
 * @brief What the fake bridge answers read_output with.
 */

struct fake_bridge {
	const char *output;
	const char *state;
};

/**
 * @brief A bridge that knows one running session.
 *
 * @param ctx        The struct fake_bridge.
 * @param name       The tool.
 * @param arguments  Its arguments.
 * @return The tool's answer.
 */

static sp_val *fake_call(void *ctx, const char *name, const sp_val *arguments)
{
	struct fake_bridge *bridge = static_cast<struct fake_bridge*>(ctx);

	if (sp_streq(name, "list_sessions"))
		return sp_json_loads("{\"bridge_sessions\": [{\"session\": \"s1\", \"state\": "
				     "\"running\", \"cwd\": \"/w\", \"started\": \"T0\", "
				     "\"messages_sent\": 1, \"console_chars\": 12}]}");

	if (sp_streq(name, "read_output"))
		return spv_dict_of("output", spv_str(bridge->output), "cursor", spv_int(14),
				   "more", spv_bool(false), "state", spv_str(bridge->state), NULL);

	return spv_dict_of("json",
			   spv_str("[{\"task_id\": \"t1\", \"conversation\": [{\"role\": "
				   "\"system\", \"content\": \"x\"}, {\"role\": \"user\", "
				   "\"content\": [{\"type\": \"text\", \"text\": \"do it\\n\\n"
				   "[Tools executed: x]\"}, \"zz\"]}]}]"),
			   "more", spv_bool(false), NULL);
}

/**
 * @brief A clock stopped at 100 s.
 *
 * @param ctx  Unused.
 * @return 100.
 */

static double stopped_clock(void *ctx)
{
	return 100.0;
}

/**
 * @brief Reads back what a memory stream holds, and closes it.
 *
 * @param out   The stream.
 * @param text  Its buffer.
 * @return The text written.
 */

static char *drain(FILE *out, char **text)
{
	fclose(out);

	return sp_strdup(*text);
}

/**
 * @brief Two polls: the tail starts at a line, messages land in place.
 */

static void test_follower(void)
{
	struct fake_bridge fake = { "abc\ndef\nghi\njk", "running" };
	Client *client = Client::create("http://127.0.0.1:1/mcp", "t");
	char *text = NULL;
	size_t size = 0;
	FILE *out = open_memstream(&text, &size);
	Follower *follower;
	struct follower_message *message = SP_NEW(struct follower_message);

	client->call = fake_call;
	client->call_ctx = &fake;
	follower = Follower::create(client, "s1", "/nonexistent", out, 5,
				SP_TEMP(struct follower_opts, { .live = spv_bool(false),
							 .clock = stopped_clock }));
	SP_EXPECT_STR(follower->poll(), "running");
	SP_EXPECT_STR(drain(out, &text),
		      "\x1b[2m── following s1 in /w (started T0, 1 messages sent) — last 5 chars "
		      "· Ctrl-C stops watching, not the session ──\x1b[0m\n\n\x1b[1;36m▶ "
		      "request:\x1b[0m do it\ndef\nghi\n\x1b[2m── s1: running ──\x1b[0m\n… jk\n");

	out = open_memstream(&text, &size);
	follower->out = out;
	message->at = spv_int(13);
	message->kind = "prompt";
	message->text = "hello  ";
	follower->pending->push(message);
	fake.output = "jk more\nnext";
	fake.state = "idle";
	SP_EXPECT_STR(follower->poll(), "idle");
	SP_EXPECT_STR(drain(out, &text),
		      "\n\x1b[1;36m▶ prompt:\x1b[0m hello\njk more\n\x1b[2m── s1: idle ──\x1b[0m\n");
	SP_EXPECT_INT(follower->pending->len, 0);
}

/**
 * @brief The newest running session, and none when all have exited.
 */

static void test_newest_running(void)
{
	sp_val *sessions = sp_json_loads(
		"[{\"session\": \"a\", \"state\": \"exited (0)\", \"started\": \"2026-01-02\"},"
		" {\"session\": \"b\", \"state\": \"idle\", \"started\": \"2026-01-01\"},"
		" {\"session\": \"c\", \"state\": \"running\", \"started\": \"2026-01-01\"}]");

	SP_EXPECT_STR(spv_get_str(bridge_watch_newest_running(sessions), "session"), "b");
	SP_EXPECT(!bridge_watch_newest_running(spv_slice(sessions, 0, 1)));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_follower);
	SP_RUN(test_newest_running);

	return sp_test_report();
}
