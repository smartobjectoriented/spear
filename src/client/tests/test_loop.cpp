/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the conversation loop with a scripted model and a fake host. */

#include <client/agent/loop.h>
#include <client/agent/host.h>
#include <client/agent/tools.h>
#include <client/models/model_backend.h>
#include <common/sp_test.h>

/** @brief What the fake host saw. */

struct fake {
	int records;              /**< Calls of after_tool. */
	ToolRecord *last; /**< Last record. */
};

/**
 * @brief A host over a fake: every door answers from the fake's script.
 */

class FakeHost : public Host {
public:
	struct fake *f; /**< The fake behind the host. */

protected:
	const char *authorize_hook(const char *name, sp_val *arguments) override;
	const char *resolve_read_hook(const char *path, const char **refusal) override;
	const char *resolve_write_hook(const char *path, const char **refusal) override;
	const char *resolve_workdir_hook(const char *path, const char **refusal) override;
	const char *write_file_hook(const char *path, const char *content,
				    const char *action) override;
	const char *delete_file_hook(const char *path, const char *reason) override;
	CommandOutcome *run_command_hook(const char *command, const char *script,
					 int64_t timeout, int64_t output_chars) override;
	void after_tool_hook(ToolRecord *record) override;
};

/**
 * @brief Refuses write_file as a read-only turn would.
 *
 * @param name       Tool name.
 * @param arguments  Arguments.
 * @return The refusal, or NULL.
 */

const char *FakeHost::authorize_hook(const char *name, sp_val *arguments)
{
	return sp_streq(name, "write_file") ? "read-only turn" : NULL;
}

/**
 * @brief Resolves every path under /tmp.
 *
 * @param path     Path given.
 * @param refusal  Receives NULL.
 * @return The path under /tmp.
 */

const char *FakeHost::resolve_read_hook(const char *path, const char **refusal)
{
	return sp_cat("/tmp/", path, NULL);
}

/**
 * @brief Refuses /etc, resolves the rest under /tmp.
 *
 * @param path     Path given.
 * @param refusal  Receives "outside" for /etc.
 * @return The path, or NULL when refused.
 */

const char *FakeHost::resolve_write_hook(const char *path, const char **refusal)
{
	if (sp_startswith(path, "/etc")) {
		*refusal = "outside";

		return NULL;
	}

	return sp_cat("/tmp/", path, NULL);
}

/**
 * @brief Accepts every directory.
 *
 * @param path     Directory.
 * @param refusal  Receives NULL.
 * @return path.
 */

const char *FakeHost::resolve_workdir_hook(const char *path, const char **refusal)
{
	return path;
}

/**
 * @brief Pretends to write.
 *
 * @param path     File.
 * @param content  Content.
 * @param action   Tool.
 * @return NULL.
 */

const char *FakeHost::write_file_hook(const char *path, const char *content, const char *action)
{
	return NULL;
}

/**
 * @brief Pretends to delete.
 *
 * @param path    File.
 * @param reason  Why.
 * @return NULL.
 */

const char *FakeHost::delete_file_hook(const char *path, const char *reason)
{
	return NULL;
}

/**
 * @brief A command that printed "hi" and finished in /tmp.
 *
 * @param command       Command.
 * @param script        Script.
 * @param timeout       Seconds.
 * @param output_chars  Cap.
 * @return The outcome.
 */

CommandOutcome *FakeHost::run_command_hook(const char *command,
					   const char *script,
					   int64_t timeout,
					   int64_t output_chars)
{
	return CommandOutcome::create("ok", TOOLS_MARK "\nexit 0\nsize 3\ncwd /tmp\n" TOOLS_MARK
				   "\nhi\n", NULL, NULL);
}

/**
 * @brief Counts the records.
 *
 * @param record  Record of the call.
 */

void FakeHost::after_tool_hook(ToolRecord *record)
{
	struct fake *f = this->f;

	f->records++;
	f->last = record;
}

/**
 * @brief A host whose workspace is /tmp, without web access.
 *
 * @param f  The fake behind it.
 * @return The host.
 */

static Host *fake_host(struct fake *f)
{
	FakeHost *h = new FakeHost();

	h->f = f;
	h->workspace_root = "/tmp";

	return h;
}

/** @brief A scripted model: the turns it answers, in order. */

struct script {
	RawTurn **turns; /**< Turns to answer. */
	int next;                /**< Index of the next one. */
	sp_val *sent[8];         /**< Messages of each request. */
};

/**
 * @brief Answers the next scripted turn.
 *
 * @param ctx         The script.
 * @param messages    Wire messages.
 * @param tools       Tool definitions.
 * @param max_tokens  Output limit.
 * @return The turn.
 */

static RawTurn *scripted(void *ctx, sp_val *messages, sp_val *tools, int64_t max_tokens)
{
	struct script *s = static_cast<struct script*>(ctx);

	s->sent[s->next] = messages;

	return s->turns[s->next++];
}

/**
 * @brief The options of a run against the fake host.
 *
 * @param s  The script.
 * @param f  The fake behind the host.
 * @return The options.
 */

static struct loop_run_opts *opts_for(struct script *s, struct fake *f)
{
	struct loop_run_opts *o = SP_NEW(struct loop_run_opts);

	o->model = scripted;
	o->model_ctx = s;
	o->host = fake_host(f);
	o->system = "S";
	o->request = "go";
	o->tool_definitions = sp_json_loads("[{\"type\": \"function\", \"function\": {\"name\": "
					    "\"terminal\", \"parameters\": {\"properties\": "
					    "{\"command\": {}}}}}]");
	o->max_iterations = 9;
	o->max_tool_calls = 5;

	return o;
}

/**
 * @brief Duplicate calls run once, an unknown tool is answered, the answer
 *        is think-stripped and the wire copy is stripped.
 */

static void test_completed(void)
{
	RawTurn *turns[] = {
		RawTurn::create("", sp_json_loads("[{\"id\": \"a\", \"name\": \"ghost\", "
					       "\"arguments\": \"{}\"}, {\"id\": \"b\", \"name\": "
					       "\"ghost\", \"arguments\": \"{ }\"}]"),
			     "tool_calls", NULL, NULL, NULL, NULL),
		RawTurn::create("<think>x</think> Done. ", NULL, "stop", NULL, NULL, NULL, NULL),
	};
	struct script s = { turns, 0, { 0 } };
	struct fake f = { 0 };
	struct loop_run_opts *o = opts_for(&s, &f);
	CoreResult *r;

	o->history = sp_json_loads("[{\"role\": \"user\", \"content\": \" hi \"}]");
	r = loop_run(o);
	SP_EXPECT(r != NULL);
	if (!r)
		return;
	SP_EXPECT_STR(r->stop, "completed");
	SP_EXPECT_STR(r->final, "Done.");
	SP_EXPECT_INT(r->iterations, 2);
	SP_EXPECT_INT(r->records->len, 1);
	SP_EXPECT_INT(spv_len(r->messages), 6);
	SP_EXPECT_STR(spv_get_str(spv_at(r->messages, 4), "content"),
		      "{\"error\": \"Tool 'ghost' does not exist. Available tools: terminal\"}");
	SP_EXPECT_STR(spv_get_str(spv_at(s.sent[1], 1), "content"), "hi");
	SP_EXPECT_STR(spv_get_str(spv_at(r->messages, 1), "content"), " hi ");
}

/**
 * @brief Invalid arguments are retried silently twice, then answered.
 */

static void test_invalid_json(void)
{
	sp_val *calls = sp_json_loads("[{\"id\": \"a\", \"name\": \"terminal\", "
				      "\"arguments\": \"{bad\"}]");
	RawTurn *bad = RawTurn::create("x", calls, "tool_calls", NULL, NULL, NULL, NULL);
	RawTurn *turns[] = { bad, bad, bad,
				     RawTurn::create("ok", NULL, "stop", NULL, NULL, NULL, NULL) };
	struct script s = { turns, 0, { 0 } };
	struct fake f = { 0 };
	CoreResult *r = loop_run(opts_for(&s, &f));

	SP_EXPECT(r != NULL);
	if (!r)
		return;
	SP_EXPECT_STR(r->final, "ok");
	SP_EXPECT_INT(r->iterations, 4);
	SP_EXPECT_INT(spv_len(r->messages), 5);
	SP_EXPECT_STR(spv_get_str(spv_at(r->messages, 3), "content"),
		      "Error: Invalid JSON arguments. Expecting property name enclosed in double "
		      "quotes: line 1 column 2 (char 1). For tools with no required parameters, "
		      "use an empty object: {}. Please retry with valid JSON.");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_completed);
	SP_RUN(test_invalid_json);

	return sp_test_report();
}
