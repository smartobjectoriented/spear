/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the command runner and of the audit records. */

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>

#include <client/harness/execution/session_scratch.h>
#include <client/harness/execution/tool_runtime.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Records one mutation and reads the record back.
 *
 * @param log      Log file.
 * @param command  Command line, or NULL.
 * @return The record as a dict.
 */

static sp_val *record(const char *log, const char *command)
{
	AuditLogger *logger = AuditLogger::create(log);
	Workspace *ws = Workspace::create("/srv/a", NULL);
	struct audit_logger_record_mutation_opts opts = { 0 };
	ToolResult *result = ToolResult::create("ok", "done");
	Strv *lines;

	opts.command = command;
	opts.paths = Strv::of("sub/f", "/elsewhere/g", NULL);
	opts.granted_capabilities = Set::of("network", "filesystem:read", NULL);
	SP_EXPECT_INT(logger->record_mutation("write_file", EXECUTION_MODE_AUTO, ws,
						   NULL, result, &opts),
		      0);
	lines = sp_fs_read_lines(log, false);

	return sp_json_loads(lines->items[lines->len - 1]);
}

/**
 * @brief Secrets and leading assignments never reach the summary.
 */

static void test_command_summary(void)
{
	char *dir = sp_fs_mkdtemp("audit-", NULL, NULL);
	char *log = sp_path_div(dir, "logs", "audit.jsonl", NULL);

	SP_EXPECT_STR(spv_get_str(record(log, "API_KEY=abc make -j4 all"), "command"),
		      "make (2 args)");
	SP_EXPECT(!spv_get(record(log, "FOO=1 BAR=2"), "command"));
	SP_EXPECT(!spv_get(record(log, ""), "command"));
	SP_EXPECT_STR(spv_get_str(record(log, "echo \"unterminated"), "command"),
		      "[complex command]");
	SP_EXPECT_STR(spv_get_str(record(log, "token = xyz /usr/bin/gcc a b"), "command"),
		      "gcc (2 args)");
	SP_EXPECT_STR(spv_get_str(record(log, "password=h\xC3\xA9llo ./run.sh x"), "command"),
		      "run.sh (1 args)");
	SP_EXPECT_STR(spv_get_str(record(log, "Secret=1 ls"), "command"), "ls (0 args)");
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Paths are labelled or rejected, capabilities sorted, keys sorted.
 */

static void test_record_fields(void)
{
	char *dir = sp_fs_mkdtemp("audit-", NULL, NULL);
	char *log = sp_path_div(dir, "audit.jsonl", NULL);
	sp_val *rec = record(log, NULL);
	Strv *lines = sp_fs_read_lines(log, false);

	SP_EXPECT_STR(sp_json_dumps(spv_get(rec, "paths")), "[\"sub/f\", \"[rejected path]\"]");
	SP_EXPECT_STR(sp_json_dumps(spv_get(rec, "granted_capabilities")),
		      "[\"filesystem:read\", \"network\"]");
	SP_EXPECT_STR(spv_get_str(rec, "workspace"), ".");
	SP_EXPECT(!spv_get(rec, "execution_profile"));
	SP_EXPECT(sp_startswith(lines->items[0],
				"{\"action\": \"write_file\", \"approved\": null"));
	SP_EXPECT(sp_endswith(spv_get_str(rec, "ts"), "+00:00"));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs a shell script through a runner.
 *
 * @param runner  The runner.
 * @param ws      Workspace the script runs in.
 * @param script  Shell script.
 * @return The result.
 */

static ToolResult *sh(ToolRuntimeCommandRunner *runner, Workspace *ws, const char *script)
{
	return runner->run(ws, Strv::of("/bin/sh", "-c", script, NULL), NULL);
}

/**
 * @brief The scratch of a live session is kept, whatever its pid; a dead one's goes.
 *
 * Runs first: the session's own scratch must not exist yet.
 */

static void test_scratch_prune(void)
{
	const char *root = sp_fs_mkdtemp(NULL, NULL, NULL);
	const char *live = sp_path_join(root, "999999998-live", NULL);
	const char *dead = sp_path_join(root, "999999999-dead", NULL);
	const char *own;
	int fd;

	setenv("SPEARKA_SCRATCH_ROOT", root, 1);
	SP_EXPECT(sp_fs_mkdir(live, 0700, true, true) == 0);
	SP_EXPECT(sp_fs_mkdir(dead, 0700, true, true) == 0);
	fd = open(live, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	SP_EXPECT(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0);

	own = session_scratch_directory(true);
	SP_EXPECT(own != NULL);
	SP_EXPECT(access(live, F_OK) == 0);
	SP_EXPECT(access(dead, F_OK) != 0);

	SP_EXPECT(rmdir(own) == 0);
	SP_EXPECT_STR(session_scratch_directory(true), own);
	SP_EXPECT(access(own, F_OK) == 0);
	close(fd);
}

/**
 * @brief A command runs in the workspace, with the session's scratch as TMPDIR.
 */

static void test_run(void)
{
	char *root = sp_fs_mkdtemp("run-", NULL, NULL);
	Workspace *ws = Workspace::from_path(root, NULL);
	ToolRuntimeCommandRunner *runner = ToolRuntimeCommandRunner::create(NULL);
	ToolResult *result = sh(runner, ws, "pwd; echo \"$TMPDIR\"; echo err >&2");

	SP_EXPECT_STR(result->status, "ok");
	SP_EXPECT_STR(result->stdout, sp_fmt("%s\n%s\n", ws->root, session_scratch_directory(false)));
	SP_EXPECT_STR(result->stderr, "err\n");
	SP_EXPECT(spv_eq(result->exit_code, spv_int(0)));
	result = sh(runner, ws, "exit 3");
	SP_EXPECT_STR(result->status, "failed");
	SP_EXPECT(spv_eq(result->exit_code, spv_int(3)));
	runner->max_output_chars = 4;
	SP_EXPECT_STR(sh(runner, ws, "echo 123456789")->stdout, "1234");
	SP_EXPECT(!runner->run(ws, Strv::create(), NULL));
	sp_err_clear();
	sp_fs_rmtree(root, true);
}

/**
 * @brief A timeout stops the whole group, and a background job does not
 *        hold the command open.
 */

static void test_process_group(void)
{
	char *root = sp_fs_mkdtemp("group-", NULL, NULL);
	char *pidfile = sp_path_div(root, "pid", NULL);
	Workspace *ws = Workspace::from_path(root, NULL);
	ToolRuntimeCommandRunner *runner = ToolRuntimeCommandRunner::create(NULL);
	ToolResult *result;
	int64_t pid;

	runner->timeout_seconds = 1;
	result = sh(runner, ws, "sleep 30 & echo $! > pid; wait");
	SP_EXPECT_STR(result->status, "timeout");
	SP_EXPECT(sp_parse_int(sp_strip(sp_fs_read_text(pidfile)), &pid));
	usleep(200000);
	SP_EXPECT(kill((pid_t)pid, 0) != 0);
	runner->timeout_seconds = 10;
	result = sh(runner, ws, "sleep 30 & echo $! > pid; echo done");
	SP_EXPECT_STR(result->status, "ok");
	SP_EXPECT_STR(result->stdout, "done\n");
	SP_EXPECT(sp_parse_int(sp_strip(sp_fs_read_text(pidfile)), &pid));
	usleep(200000);
	SP_EXPECT(kill((pid_t)pid, 0) != 0);
	sp_fs_rmtree(root, true);
}

/**
 * @brief git's non-interactive defaults, and the GitLab token handed to git
 *        only when it asks, through a helper whose words do not hold it.
 */

static void test_git_env(void)
{
	static const char *const cleared[] = {
		"GIT_EDITOR", "GIT_TERMINAL_PROMPT", "GIT_PAGER", "PAGER", "GIT_CONFIG_COUNT",
		"SPEARKA_GITLAB_TOKEN", "SPEARKA_GITLAB_TOKEN_FILE", "SPEARKA_GITLAB_BASE_URL", NULL };
	static const char *const fill =
		"export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null; "
		"printf 'protocol=https\nhost=git.example.org\n\n' | git credential fill";
	char *root = sp_fs_mkdtemp("git-env-", NULL, NULL);
	char *token_file = sp_path_div(root, "token", NULL);
	Workspace *ws = Workspace::from_path(root, NULL);
	ToolRuntimeCommandRunner *runner = ToolRuntimeCommandRunner::create(NULL);
	ToolResult *result;
	Strv *env;
	size_t i;

	for (i = 0; cleared[i]; i++)
		sp_env_unset(cleared[i]);

	env = tool_runtime_command_env();
	SP_EXPECT(env->contains("GIT_EDITOR=true"));
	SP_EXPECT(env->contains("GIT_TERMINAL_PROMPT=0"));
	SP_EXPECT(env->contains("GIT_PAGER=cat"));
	SP_EXPECT(env->contains("PAGER=cat"));
	SP_EXPECT(!sp_contains(sp_join("\n", env), "GIT_CONFIG_COUNT"));

	sp_env_set("GIT_EDITOR", "vi");
	env = tool_runtime_command_env();
	SP_EXPECT(env->contains("GIT_EDITOR=vi") && !env->contains("GIT_EDITOR=true"));
	sp_env_unset("GIT_EDITOR");

	sp_env_set("SPEARKA_GITLAB_TOKEN", "glpat-secret");
	sp_env_set("SPEARKA_GITLAB_BASE_URL", "https://git.example.org/api/v4");
	sp_env_set("GIT_CONFIG_COUNT", "1");
	sp_env_set("GIT_CONFIG_KEY_0", "a.b");
	sp_env_set("GIT_CONFIG_VALUE_0", "c");
	env = tool_runtime_command_env();
	SP_EXPECT(env->contains("GIT_CONFIG_COUNT=2") && !env->contains("GIT_CONFIG_COUNT=1"));
	SP_EXPECT(env->contains("GIT_CONFIG_KEY_1=credential.https://git.example.org.helper"));

	for (i = 0; i < env->len; i++)
		SP_EXPECT(!sp_contains(env->items[i], "glpat-secret") ||
			  sp_startswith(env->items[i], "SPEARKA_GITLAB_TOKEN="));

	result = sh(runner, ws, fill);
	SP_EXPECT_STR(result->status, "ok");
	SP_EXPECT(sp_contains(result->stdout, "username=oauth2\npassword=glpat-secret\n"));

	sp_env_unset("SPEARKA_GITLAB_TOKEN");
	sp_fs_write_text(token_file, "glpat-file\n");
	sp_env_set("SPEARKA_GITLAB_TOKEN_FILE", token_file);
	result = sh(runner, ws, fill);
	SP_EXPECT(sp_contains(result->stdout, "password=glpat-file\n"));

	for (i = 0; cleared[i]; i++)
		sp_env_unset(cleared[i]);

	sp_env_unset("GIT_CONFIG_KEY_0");
	sp_env_unset("GIT_CONFIG_VALUE_0");
	sp_fs_rmtree(root, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_scratch_prune);
	SP_RUN(test_run);
	SP_RUN(test_process_group);
	SP_RUN(test_git_env);
	SP_RUN(test_command_summary);
	SP_RUN(test_record_fields);

	return sp_test_report();
}
