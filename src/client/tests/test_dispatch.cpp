/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the dispatcher: refusals, records, the terminal's causal keys, the contract check. */

#include <client/agent/dispatch.h>
#include <client/agent/host.h>
#include <client/agent/tools.h>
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
		       ToolRecord **record)
{
	Strv *available = Strv::of("delete_file", "write_file", "terminal",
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
	ToolRecord *r;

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
	ToolRecord *r;

	SP_EXPECT_STR(run(&f, tools_new_state(), "delete_file",
			  "{\"path\": \"d.txt\", \"reason\": \"r\"}", &r),
		      "{\"success\": true, \"deleted\": \"d.txt\"}");
	SP_EXPECT(r->ok && !r->refused);
	SP_EXPECT_INT(r->changed_paths->len, 1);
	SP_EXPECT_STR(Strv::at(r->changed_paths, 0), "/tmp/d.txt");
}

/**
 * @brief Terminal: timeout cap, workdir refusal, and a run that updates the
 *        session and carries the causal metadata.
 */

static void test_terminal(void)
{
	struct fake f = { 0 };
	sp_val *state = tools_new_state();
	ToolRecord *r;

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

class BrowserHost : public FakeHost {
public:
	int calls = 0;
	const char *last_name = NULL;
	sp_val *last_arguments = NULL;
	bool deny = false;

protected:
	const char *browser_hook(const char *name, sp_val *arguments,
				 const char **status) override
	{
		calls++;
		last_name = name;
		last_arguments = spv_copy(arguments);
		*status = deny ? "denied" : "ok";
		return deny ? "ERROR: browser not granted" : "browser result";
	}
};

static void test_browser_dispatch(void)
{
	struct fake f = { 0 };
	BrowserHost *host = new BrowserHost();
	host->f = &f;
	host->workspace_root = "/tmp";
	sp_val *state = tools_new_state();
	Strv *available = Strv::of("browser_list", "browser_call", NULL);
	ToolRecord *record;

	SP_EXPECT_STR(dispatch_execute(host, state, "list", "browser_list",
					spv_dict(), available, &record), "browser result");
	SP_EXPECT(record->ok && !record->refused);
	SP_EXPECT_STR(host->last_name, "browser_list");
	sp_val *args = sp_json_loads("{\"name\":\"browser_click\",\"arguments\":{\"target\":\"e1\"}}");
	SP_EXPECT_STR(dispatch_execute(host, state, "call", "browser_call",
					args, available, &record), "browser result");
	SP_EXPECT_STR(host->last_name, "browser_call");
	SP_EXPECT_STR(sp_json_dumps(host->last_arguments), sp_json_dumps(args));
	SP_EXPECT_INT(host->calls, 2);

	dispatch_execute(host, state, "invalid", "browser_call",
			 sp_json_loads("{\"name\":\"browser_click\",\"arguments\":[]}"),
			 available, &record);
	SP_EXPECT(record->refused && !record->ok);
	SP_EXPECT_INT(host->calls, 2);

	host->deny = true;
	SP_EXPECT_STR(dispatch_execute(host, state, "denied", "browser_call",
					args, available, &record), "ERROR: browser not granted");
	SP_EXPECT(record->refused && !record->ok);
	SP_EXPECT_INT(host->calls, 3);
	SP_EXPECT_INT(f.records, 4);

	host->deny = false;
	available = Strv::of("editor", NULL);
	dispatch_execute(host, state, "open", "editor",
			 sp_json_loads("{\"action\":\"open\",\"path\":\"a.c\"}"), available, &record);
	SP_EXPECT(record->ok);
	SP_EXPECT_STR(host->last_name, "editor");
	dispatch_execute(host, state, "empty", "editor", spv_dict(), available, &record);
	SP_EXPECT(record->refused);
	SP_EXPECT_INT(host->calls, 4);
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
	SP_RUN(test_browser_dispatch);

	return sp_test_report();
}
