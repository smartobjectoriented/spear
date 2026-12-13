/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Runs a task's oracle tests against the workspace a run left behind, in a
 * sandboxed duplicate of it, through the child runner staged beside them.
 */

#include <client/benchmarks/acceptance.h>
#include <client/harness/sandbox/resource_control.h>
#include <client/harness/sandbox/sandbox.h>
#include <client/harness/sandbox/tool_runtime.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>

/* Executable of the child runner, and the name it is staged under. */

#define CHILD_PROGRAM "spear-acceptance-child"
#define CHILD_NAME "run_tests"

/*
 * One sandbox per timeout for the whole scoring process: preflight happens
 * once instead of once per task.
 */

static struct sp_map *runners;

/**
 * @brief Gives the shared runner of a timeout, creating it on first use.
 *
 * @param timeout  Seconds allowed for a command.
 * @return The runner.
 */

static struct tool_runtime_command_runner *runner_for(int64_t timeout)
{
	char *key = sp_int_str(timeout);
	struct tool_runtime_command_runner *runner;

	if (!runners)
		runners = sp_map_new();

	runner = static_cast<struct tool_runtime_command_runner*>(sp_map_get(runners, key));

	if (!runner) {
		struct bubblewrap_sandbox *sandbox;

		sandbox = bubblewrap_sandbox_new(
			SP_TEMP(struct bubblewrap_sandbox_opts, { .timeout_seconds = timeout }));
		runner = tool_runtime_command_runner_new(SP_TEMP(struct tool_runtime_command_runner_opts, {
			.timeout_seconds = timeout, .sandbox = sandbox }));
		sp_map_set(runners, key, runner);
	}

	return runner;
}

/**
 * @brief Writes the child runner and the task's tests into the duplicate.
 *
 * @param workspace  Root of the duplicated workspace.
 * @param tests      Dict, test file name -> source text.
 * @return The staged test files relative to the root, sorted; NULL with a
 *         pending error on failure.
 * @exception OSError when a file cannot be removed, copied or written.
 */

static struct sp_strv *stage_oracle(const char *workspace, const sp_val *tests)
{
	char *oracle = sp_path_join(workspace, ACCEPTANCE_ORACLE_DIR, NULL);
	struct sp_strv *names = sp_strv_new();
	const char *name;
	sp_val *source;

	if (sp_fs_exists(oracle) && sp_fs_rmtree(oracle, false) < 0)
		return NULL;

	if (sp_fs_mkdir(oracle, 0777, true, false) < 0)
		return NULL;

	if (!sp_fs_copy2(sp_app_program(CHILD_PROGRAM), sp_path_join(oracle, CHILD_NAME, NULL)))
		return NULL;

	SPV_DICT_FOREACH(tests, name, source) {
		if (sp_fs_write_text(sp_path_join(oracle, name, NULL), spv_str_or(source, "")) < 0)
			return NULL;

		sp_strv_push(names, sp_fmt("%s/%s", ACCEPTANCE_ORACLE_DIR, name));
	}

	return sp_strv_sorted(names);
}

/**
 * @brief Builds the single report of an oracle that decided nothing.
 *
 * @param names   The staged test files.
 * @param status  "not_run" or "unreadable".
 * @param error   Why; already bounded by the caller.
 * @return A list holding one {"path", "status", "error"} dict.
 */

static sp_val *undecided(const struct sp_strv *names, const char *status, const char *error)
{
	return spv_list_of(1, spv_dict_of("path", spv_str(sp_join(", ", names)), "status",
					  spv_str(status), "error", spv_str(error), NULL));
}

/**
 * @brief Gives the first non-empty text of three, or "".
 *
 * @param a  First choice.
 * @param b  Second choice.
 * @param c  Last choice.
 * @return The text chosen.
 */

static const char *first_text(const char *a, const char *b, const char *c)
{
	if (!sp_empty(a))
		return a;

	if (!sp_empty(b))
		return b;

	return sp_or(c, "");
}

/**
 * @brief Duplicates the workspace, runs the oracle in it and reads the reports.
 *
 * @param directory  Temporary directory the duplicate is made in.
 * @param root       Workspace the run left behind.
 * @param tests      Dict, test file name -> source text.
 * @param timeout    Seconds allowed when no runner is given.
 * @param runner     Runner to execute through, or NULL.
 * @param reports    Receives the reports.
 * @return As acceptance_run_acceptance_tests().
 */

static bool run_in(const char *directory, const char *root, const sp_val *tests,
		   int64_t timeout, struct tool_runtime_command_runner *runner, sp_val **reports)
{
	static const char *const ignored[] = { ".git", ".build", "*.o" };
	struct sp_strv *ignore = sp_strv_new();
	struct execution_profile *profile;
	struct workspace *workspace = NULL;
	struct tool_result *result = NULL;
	struct sp_set *capabilities;
	struct sp_strv *names, *argv;
	char *copy = sp_path_join(directory, "workspace", NULL);
	sp_val *parsed, *item;
	bool passed = true;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(ignored); i++)
		sp_strv_push(ignore, ignored[i]);

	if (!sp_fs_copytree(root, copy, SP_TEMP(struct sp_copytree_opts, { .ignore = ignore })))
		return false;

	names = stage_oracle(copy, tests);

	if (!names)
		return false;

	if (!runner)
		runner = runner_for(timeout);

	capabilities = sp_set_of(
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_FILESYSTEM_READ),
		tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_WORKSPACE_WRITE), NULL);
	profile = execution_profile_from_capabilities(capabilities, NULL, NULL);

	if (!profile)
		return false;

	argv = sp_strv_of(ACCEPTANCE_ORACLE_DIR "/" CHILD_NAME, NULL);
	sp_strv_extend(argv, names);
	workspace = workspace_from_path(copy, false, NULL);

	if (workspace)
		result = tool_runtime_command_runner_run_sandboxed(runner, workspace, argv, profile,
								   NULL, NULL);

	if (!result) {
		if (!sp_err_is(&OSError) && !sp_err_is(&ValueError))
			return false;

		*reports = undecided(names, "not_run",
				     sp_cpslice(sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg()),
						0, 240));
		sp_err_clear();

		return false;
	}

	if (sp_streq(result->status, "cancelled") ||
	    (sp_empty(result->stdout) && !sp_streq(result->status, "ok") && !result->exit_code)) {
		/*
		 * The sandbox itself refused or never started the command: no test
		 * ran, so nothing was decided.
		 */

		*reports = undecided(names, "not_run",
				     sp_cpslice(first_text(result->summary, result->stderr, ""), 0,
						240));

		return false;
	}

	parsed = sp_json_loads(result->stdout ? result->stdout : "");

	if (!spv_is_list(parsed)) {
		sp_err_clear();
		*reports = undecided(names, "unreadable",
				     sp_cpslice(first_text(result->stderr, result->stdout,
							   result->summary),
						-240, SP_END));

		return false;
	}

	/*
	 * One report per file, or the child did not run what it was given: an
	 * empty list would otherwise pass and read as a clean sweep.
	 */

	if (spv_len(parsed) != names->len) {
		*reports = spv_len(parsed) ? parsed
					   : undecided(names, "unreadable", "incomplete report");

		return false;
	}

	*reports = parsed;

	SPV_LIST_FOREACH(parsed, item) {
		if (!sp_streq(spv_str_or(spv_get(item, "status"), NULL), "passed"))
			passed = false;
	}

	return passed && (!result->exit_code || spv_as_int(result->exit_code, -1) == 0);
}

/**
 * @brief Runs a task's oracle tests in a sandboxed duplicate of a workspace.
 *
 * The workspace is duplicated into a temporary directory, without its
 * version-control data and build products (.build/, object files); the
 * spear-acceptance-child executable, found beside the running one, is
 * copied under ACCEPTANCE_ORACLE_DIR with the tests and run there with read
 * access to the filesystem and write access to the duplicate only. The
 * temporary directory is removed before returning.
 *
 * One report per test file is expected. A sandbox that cannot be established,
 * or that refuses or never starts the command, yields a single report of
 * status "not_run"; output that is not the expected JSON, or that does not
 * hold one report per file, yields "unreadable" (or the reports received).
 * Neither is a pass: an oracle that could not be evaluated has decided
 * nothing.
 *
 * @param root     Workspace the run left behind.
 * @param tests    Dict, test file name -> source text. Empty or NULL: nothing
 *                 runs and the answer is true with no report.
 * @param timeout  Seconds allowed for the whole run; callers default to 60.
 *                 Unused when a runner is given.
 * @param runner   Runner to execute through; NULL for the shared one of this
 *                 timeout, created on first use so that the sandbox preflight
 *                 happens once per scoring process.
 * @param reports  Receives the list of per-file reports (dicts with "path",
 *                 "status" and either "tests" and "failures" or "error").
 *                 May be NULL.
 * @return true when every file reported "passed" and the child did not exit
 *         with a failure status. false otherwise, and also with a pending
 *         error: test sp_err().
 * @exception OSError when the workspace cannot be duplicated, or the child
 *            program or the tests cannot be staged.
 */

bool acceptance_run_acceptance_tests(const char *root, const sp_val *tests, int64_t timeout,
				     struct tool_runtime_command_runner *runner,
				     sp_val **reports)
{
	struct sp_err_state *pending;
	sp_val *found = spv_list();
	char *directory;
	bool passed;

	if (reports)
		*reports = found;

	if (!spv_len(tests))
		return true;

	directory = sp_fs_mkdtemp("spear-accept-", NULL, NULL);

	if (!directory)
		return false;

	passed = run_in(directory, root, tests, timeout, runner, &found);

	/* The duplicate goes whatever happened, and an error raised in it survives. */

	pending = sp_err_fetch();
	sp_fs_rmtree(directory, true);
	sp_err_restore(pending);

	if (reports)
		*reports = found;

	return passed;
}
