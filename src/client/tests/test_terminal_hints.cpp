/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the terminal_hints module. The expected values are the reference output
 * for the same inputs.
 */

#include <client/agent/hermes/terminal_hints.h>
#include <common/sp_test.h>

/**
 * @brief Recovery hints of failed commands and masked successes.
 */

static void test_terminal_hints(void)
{
	SP_EXPECT_STR(
		terminal_hints_annotate_failure("gh pr view --json foo", 1,
						"Unknown JSON field: \"foo\"\nAvailable fields:"),
		"The installed gh does not support the JSON field 'foo'. The valid field "
		"list is printed in the output above \342\200\224 retry using only fields"
		" from that list.");
	SP_EXPECT_STR(terminal_hints_annotate_failure("python x.py", 127,
						      "bash: line 1: python: command not found"),
		      "This system has no bare `python` \342\200\224 use `python3`, or the proj"
		      "ect venv's interpreter (e.g. .venv/bin/python).");
	SP_EXPECT_STR(
		terminal_hints_annotate_failure("node", 127, "sh: 1: node: command not found"),
		"`node` is not installed or not on PATH. Verify with `which node`; instal"
		"l it or use an absolute path instead of retrying the same command.");
	SP_EXPECT_STR(terminal_hints_annotate_failure(
			      "x", 1, "ModuleNotFoundError: No module named 'numpy.core'"),
		      "Python cannot import 'numpy.core'. Most often the wrong interpreter is r"
		      "unning: activate the project venv (e.g. `source .venv/bin/activate`) or "
		      "invoke its python directly. Only pip install if the package is genuinely"
		      " absent from that venv.");
	SP_EXPECT_STR(terminal_hints_annotate_failure(
			      "git merge b", 1,
			      "Auto-merging f\nCONFLICT (content): Merge conflict in f"),
		      "Git merge conflict. Do not retry this command. Resolve the conflicted fi"
		      "les listed above (edit, then `git add`), then continue (`git rebase --co"
		      "ntinue` / commit the merge) \342\200\224 or abort with `--abort`.");
	SP_EXPECT_STR(terminal_hints_annotate_failure("git branch x", 128,
						      "fatal: a branch named 'x' already exists"),
		      "'x' already exists \342\200\224 retrying unchanged will keep failing. Re"
		      "use it, choose another name, or delete it first if it is genuinely stale"
		      ".");
	SP_EXPECT_STR(terminal_hints_annotate_failure("x", 126, "nothing here"),
		      "Exit 126: the file was found but is not executable \342\200\224 `chmod +"
		      "x` it or invoke it via its interpreter (e.g. `bash script.sh`).");
	SP_EXPECT_STR(terminal_hints_annotate_failure("x", 0, "Permission denied"), NULL);
	SP_EXPECT_STR(terminal_hints_annotate_failure("x", 1, "open: EACCES"),
		      "Permission denied. Check ownership/mode of the target path (`ls -la`); p"
		      "refer a user-writable location. Only escalate to sudo if the task genuin"
		      "ely requires it.");
	SP_EXPECT_STR(terminal_hints_annotate_masked_success("cargo build 2>&1 | tail -20",
							     "error[E0308]: mismatched types"),
		      "exit_code 0 here is the status of the last pipeline command (tail/head/c"
		      "at/...), NOT of the command before the pipe \342\200\224 and the output "
		      "contains failure indicators. Treat this run as FAILED until proven other"
		      "wise: re-run the command WITHOUT the pipe (output is auto-truncated and "
		      "the full text is saved to a file, so piping through tail/head is never n"
		      "eeded) to get the real exit code.");
	SP_EXPECT_STR(
		terminal_hints_annotate_masked_success("pytest || true", "=== 2 failed, 3 passed"),
		"exit_code 0 here is the status of the `||` fallback (echo/true), NOT of "
		"the command before it \342\200\224 and the output contains failure indic"
		"ators. Treat this run as FAILED until proven otherwise: re-run the comma"
		"nd bare to get its real exit code.");
	SP_EXPECT_STR(terminal_hints_annotate_masked_success("grep x | head",
							     "Traceback (most recent call last)"),
		      NULL);
	SP_EXPECT_STR(terminal_hints_annotate_masked_success("make", "make: *** [all] Error 1"),
		      NULL);
	SP_EXPECT_STR(terminal_hints_annotate_masked_success("make | tee log", "ok"), NULL);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_terminal_hints);

	return sp_test_report();
}
