/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the dispatcher: refusals, records, the terminal's causal keys, the contract check. */

#include <client/agent/dispatch.h>
#include <client/agent/host.h>
#include <client/agent/tools.h>
#include <common/sp_test.h>

/** @brief What the fake host saw. */

struct fake {
	int records;              /**< Calls of after_tool. */
	struct tool_record *last; /**< Last record. */
};

/**
 * @brief Refuses write_file as a read-only turn would.
 *
 * @param self       The fake.
 * @param name       Tool name.
 * @param arguments  Arguments.
 * @return The refusal, or NULL.
 */

static const char *fake_authorize(void *self, const char *name, sp_val *arguments)
{
	return sp_streq(name, "write_file") ? "read-only turn" : NULL;
}

/**
 * @brief Resolves every path under /tmp.
 *
 * @param self     The fake.
 * @param path     Path given.
 * @param refusal  Receives NULL.
 * @return The path under /tmp.
 */

static const char *fake_resolve_read(void *self, const char *path, const char **refusal)
{
	return sp_cat("/tmp/", path, NULL);
}

/**
 * @brief Refuses /etc, resolves the rest under /tmp.
 *
 * @param self     The fake.
 * @param path     Path given.
 * @param refusal  Receives "outside" for /etc.
 * @return The path, or NULL when refused.
 */

static const char *fake_resolve_write(void *self, const char *path, const char **refusal)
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
 * @param self     The fake.
 * @param path     Directory.
 * @param refusal  Receives NULL.
 * @return path.
 */

static const char *fake_resolve_workdir(void *self, const char *path, const char **refusal)
{
	return path;
}

/**
 * @brief Pretends to write.
 *
 * @param self     The fake.
 * @param path     File.
 * @param content  Content.
 * @param action   Tool.
 * @return NULL.
 */

static const char *fake_write_file(void *self, const char *path, const char *content,
				   const char *action)
{
	return NULL;
}

/**
 * @brief Pretends to delete.
 *
 * @param self    The fake.
 * @param path    File.
 * @param reason  Why.
 * @return NULL.
 */

static const char *fake_delete_file(void *self, const char *path, const char *reason)
{
	return NULL;
}

/**
 * @brief A command that printed "hi" and finished in /tmp.
 *
 * @param self          The fake.
 * @param command       Command.
 * @param script        Script.
 * @param timeout       Seconds.
 * @param output_chars  Cap.
 * @return The outcome.
 */

static struct command_outcome *fake_run_command(void *self, const char *command,
						const char *script, int64_t timeout,
						int64_t output_chars)
{
	return command_outcome_new("ok", TOOLS_MARK "\nexit 0\nsize 3\ncwd /tmp\n" TOOLS_MARK
				   "\nhi\n", NULL, NULL);
}

/**
 * @brief Counts the records.
 *
 * @param self    The fake.
 * @param record  Record of the call.
 */

static void fake_after_tool(void *self, struct tool_record *record)
{
	struct fake *f = static_cast<struct fake*>(self);

	f->records++;
	f->last = record;
}

/**
 * @brief A host whose workspace is /tmp, without web access.
 *
 * @param f  The fake behind it.
 * @return The host.
 */

static struct host *fake_host(struct fake *f)
{
	struct host *h = SP_NEW(struct host);

	h->self = f;
	h->workspace_root = "/tmp";
	h->authorize = fake_authorize;
	h->resolve_read = fake_resolve_read;
	h->resolve_write = fake_resolve_write;
	h->resolve_workdir = fake_resolve_workdir;
	h->write_file = fake_write_file;
	h->delete_file = fake_delete_file;
	h->run_command = fake_run_command;
	h->after_tool = fake_after_tool;

	return h;
}

/**
 * @brief Executes one call against a fresh fake host.
 *
 * @param f       The fake behind the host.
 * @param state   The tool state.
 * @param name    Tool name.
 * @param args    JSON of the arguments.
 * @param record  Receives the record.
 * @return What the model reads.
 */

static const char *run(struct fake *f, sp_val *state, const char *name, const char *args,
		       struct tool_record **record)
{
	struct sp_strv *available = sp_strv_of("delete_file", "write_file", "terminal",
					       "search_internet", NULL);

	return dispatch_execute(fake_host(f), state, "c1", name, sp_json_loads(args), available,
				record);
}

/**
 * @brief Unknown tools, host refusals and invalid web calls are refused and recorded.
 */

static void test_refusals(void)
{
	struct fake f = { 0 };
	sp_val *state = tools_new_state();
	struct tool_record *r;

	SP_EXPECT_STR(run(&f, state, "nope", "{}", &r),
		      "{\"error\": \"Tool 'nope' does not exist. Available tools: delete_file, "
		      "write_file, terminal, search_internet\"}");
	SP_EXPECT(r->refused && !r->ok);
	SP_EXPECT_STR(run(&f, state, "write_file", "{\"path\": \"a\", \"content\": \"x\"}", &r),
		      "{\"error\": \"read-only turn\"}");
	SP_EXPECT(r->refused);
	SP_EXPECT_STR(run(&f, state, "delete_file", "{\"path\": \"/etc/x\"}", &r),
		      "{\"error\": \"outside\"}");
	SP_EXPECT_STR(run(&f, state, "search_internet", "{\"query\": \"q\", \"x\": 1}", &r),
		      "{\"error\": \"invalid read-only web arguments\"}");
	SP_EXPECT_STR(run(&f, state, "search_internet", "{\"query\": \"q\"}", &r),
		      "{\"error\": \"web access unavailable\"}");
	SP_EXPECT_INT(f.records, 5);
}

/**
 * @brief A deletion names the resolved file in changed_paths.
 */

static void test_delete(void)
{
	struct fake f = { 0 };
	struct tool_record *r;

	SP_EXPECT_STR(run(&f, tools_new_state(), "delete_file",
			  "{\"path\": \"d.txt\", \"reason\": \"r\"}", &r),
		      "{\"success\": true, \"deleted\": \"d.txt\"}");
	SP_EXPECT(r->ok && !r->refused);
	SP_EXPECT_INT(r->changed_paths->len, 1);
	SP_EXPECT_STR(sp_strv_at(r->changed_paths, 0), "/tmp/d.txt");
}

/**
 * @brief Terminal: timeout cap, workdir refusal, and a run that updates the
 *        session and carries the causal metadata.
 */

static void test_terminal(void)
{
	struct fake f = { 0 };
	sp_val *state = tools_new_state();
	struct tool_record *r;

	SP_EXPECT_STR(run(&f, state, "terminal",
			  "{\"command\": \"echo hi\", \"timeout\": 900}", &r),
		      "{\"error\": \"Foreground timeout 900s exceeds the maximum of 600s.\"}");
	SP_EXPECT(!r->refused && !r->ok);
	SP_EXPECT_STR(run(&f, state, "terminal",
			  "{\"command\": \"echo hi\", \"workdir\": \"a;b\"}", &r),
		      "{\"output\": \"\", \"exit_code\": -1, \"error\": \"Blocked: workdir "
		      "contains disallowed character ';'. Use a simple filesystem path without "
		      "shell metacharacters.\", \"status\": \"blocked\"}");
	SP_EXPECT(r->refused);
	SP_EXPECT_STR(run(&f, state, "terminal", "{\"command\": \"echo hi\"}", &r),
		      "{\"output\": \"hi\", \"exit_code\": 0, \"error\": null}");
	SP_EXPECT(r->ok);
	SP_EXPECT_INT(spv_as_int(r->exit_code, -9), 0);
	SP_EXPECT_INT(strlen(spv_get_str(r->metadata, "causal_command_key")), 64);
	SP_EXPECT(spv_get(r->metadata, "causal_env_key") == NULL);
	SP_EXPECT(spv_get_bool(r->metadata, "causal_at_root"));
	SP_EXPECT(spv_get_bool(r->metadata, "causal_executed"));
	SP_EXPECT_STR(spv_get_str(spv_get(state, "terminal"), "last"), "/tmp");
}

/**
 * @brief The contract check names tools without a handler and unread arguments, sorted.
 */

static void test_contract(void)
{
	sp_val *defs = sp_json_loads(
		"[{\"function\": {\"name\": \"nope\"}}, {\"name\": \"terminal\", \"parameters\": "
		"{\"properties\": {\"command\": {}, \"zz\": {}, \"aa\": {}}}}, {\"type\": "
		"\"function\", \"function\": {\"name\": \"read_file\", \"parameters\": "
		"{\"properties\": {\"path\": {}}}}}]");

	SP_EXPECT_INT(dispatch_check_contract(defs), -1);
	SP_EXPECT(sp_err_is(&dispatch_ToolContractError) && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "tool surface not executable by the agent core -- nope: no "
				    "handler; terminal: arguments no handler reads: aa, zz");
	sp_err_clear();
	SP_EXPECT_INT(dispatch_check_contract(spv_list()), 0);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_refusals);
	SP_RUN(test_delete);
	SP_RUN(test_terminal);
	SP_RUN(test_contract);

	return sp_test_report();
}
