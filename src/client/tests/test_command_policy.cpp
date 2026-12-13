/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the shell command classifier and the mutation policy. The
 * expected values are the reference implementation's answers on the same
 * inputs, with no workspace bound and no observer declared.
 */

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

/**
 * @brief Checks the classification, the reason and the capabilities of an assessment.
 *
 * @param a               Assessment.
 * @param classification  Expected classification value.
 * @param reason          Expected reason.
 * @param caps            Expected capability values, sorted, joined with commas.
 */

static void check(const struct command_assessment *a, const char *classification,
		  const char *reason, const char *caps)
{
	SP_EXPECT(a != NULL);

	if (!a)
		return;

	SP_EXPECT_STR(command_classification_str(a->classification), classification);
	SP_EXPECT_STR(a->reason, reason);
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(a->required_capabilities)), caps);
}

/**
 * @brief Every refusal path of the classifier, alone and inside a script.
 */

static void test_classify(void)
{
	struct command_policy *p = command_policy_new(NULL, NULL);

	check(command_policy_classify(p, "ls -la"), "read_only",
	      "",
	      "filesystem:read");
	check(command_policy_classify(p, "rm -rf x"), "dangerous",
	      "unapproved executable: 'rm' — no tool can delete or rename a"
	      " file. Nothing here can do it: say which file should go and "
	      "why, and leave it to the operator. Emptying it instead leave"
	      "s a file behind.",
	      "");
	check(command_policy_classify(p, "mv a b"), "dangerous",
	      "unapproved executable: 'mv' — no tool can delete or rename a"
	      " file. Nothing here can do it: say which file should go and "
	      "why, and leave it to the operator. Emptying it instead leave"
	      "s a file behind.",
	      "");
	check(command_policy_classify(p, "sed -i s/a/b/ f"), "dangerous",
	      "in-place sed edits outside the checkpoint, so it cannot be r"
	      "olled back: use edit_file. To insert a line, pass the existi"
	      "ng surrounding line(s) as old_text and those same lines plus"
	      " the new one as new_text.",
	      "");
	check(command_policy_classify(p, "git status"), "read_only",
	      "",
	      "filesystem:read");
	check(command_policy_classify(p, "git commit -m 'msg'"), "workspace_mutating",
	      "",
	      "filesystem:read,workspace:write");
	check(command_policy_classify(p, "git commit --amend"), "dangerous",
	      "non-read-only git command",
	      "");
	check(command_policy_classify(p, "git push origin HEAD:refs/heads/fix/x"), "read_only",
	      "",
	      "filesystem:read,git:publish,network,workspace:write");
	check(command_policy_classify(p, "git push --force origin main"), "read_only",
	      "",
	      "filesystem:read,network,remote:write");
	check(command_policy_classify(p, "curl -X POST http://x"), "read_only",
	      "",
	      "network,remote:write");
	check(command_policy_classify(p, "wget http://x"), "workspace_mutating",
	      "",
	      "network,workspace:write");
	check(command_policy_classify(p, "foo bar"), "dangerous",
	      "build and test with make, cmake, ninja, gcc, pytest or `pyth"
	      "on3 -m unittest discover -s tests`; read with cat, ls, grep,"
	      " find, sed -n, head, tail, wc, stat, diff and read-only git;"
	      " copy files with cp; change files with edit_file/write_file."
	      " 'foo' is none of those, so it is not allowlisted.",
	      "");
	check(command_policy_classify(p, "cat ../x"), "dangerous",
	      "relative path leaves the workspace: '../x' — name it by abso"
	      "lute path instead.",
	      "");
	check(command_policy_classify(p, "find . -delete"), "dangerous",
	      "mutating find action",
	      "");
	check(command_policy_classify(p, "eval ls"), "dangerous",
	      "run the command itself as its own stage, where it is judged "
	      "as written: 'eval' runs code this cannot read, so it is refu"
	      "sed",
	      "");
	check(command_policy_classify(p, "awk 'BEGIN{system(\"ls\")}'"), "dangerous",
	      "an awk program that starts a command runs what this cannot r"
	      "ead.",
	      "");
	check(command_policy_classify(p, "bash -c 'rm -rf src'"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(command_policy_classify(p, "ls | grep x 2>/dev/null"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify(p, "echo hi > /etc/x"), "dangerous",
	      "a redirection would write outside the workspace: '/etc/x'.",
	      "");
	check(command_policy_classify(p, "cat < ../in"), "dangerous",
	      "relative path leaves the workspace: '../in' — name it by abs"
	      "olute path instead.",
	      "");
	check(command_policy_classify(p, "echo $(rm -rf a)"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(command_policy_classify(p, "echo \"$(ls"), "dangerous",
	      "a command substitution is not closed, so what it runs cannot"
	      " be read.",
	      "");
	check(command_policy_classify(p, "ls 'abc"), "dangerous",
	      "its quoting cannot be read (No closing quotation): close eve"
	      "ry quote, or write the text with write_file.",
	      "");
	check(command_policy_classify(p, "cp -f a b"), "dangerous",
	      "cp: explicit removal/backup options are not permitted; use a"
	      "n ordinary copy.",
	      "");
	check(command_policy_classify(p, "env FOO=1 ls"), "workspace_mutating",
	      "",
	      "filesystem:read,workspace:write");
	check(command_policy_classify(p, "watch ls"), "dangerous",
	      "run the command itself: 'watch' runs it under conditions thi"
	      "s does not model, so it is refused",
	      "");
	check(command_policy_classify(p, "ls; $X"), "dangerous",
	      "name the program literally: '$X' runs a program this cannot "
	      "read, so the pipeline that contains it cannot run.",
	      "");
	check(command_policy_classify(p, "X=ls; $X -l"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify(p, "python3 -m pytest"), "workspace_mutating",
	      "",
	      "filesystem:read,workspace:write");
	check(command_policy_classify(p, "bash -n s.sh"), "read_only",
	      "",
	      "filesystem:read");
	check(command_policy_classify(p, "cat /etc/shadow"), "dangerous",
	      "/etc/shadow holds credentials and is never read.",
	      "");
	check(command_policy_classify(p, "ls /"), "dangerous",
	      "/ contains the sandbox's own mounts and cannot be exposed — "
	      "name a subdirectory.",
	      "");
	check(command_policy_classify(p, "git -c a=b status"), "dangerous",
	      "non-read-only git command",
	      "");
	check(command_policy_classify(p, "find . -exec rm {} ;"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(command_policy_classify(p, "bash -c \"$(cat x)\""), "dangerous",
	      "bash -c with a script the outer shell expands (single quotes"
	      " pass it as written): what it would run cannot be read here,"
	      " so the pipeline that contains it cannot run.",
	      "");
	check(command_policy_classify(p, "for f in a b; do grep x $f; done"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify(p, "printf 'x' >> out.txt"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex,workspace:write");
	check(command_policy_classify(p, ""), "dangerous",
	      "empty command",
	      "");
	check(command_policy_classify_script(p, "true; tar -xIzstd f"), "dangerous",
	      "decompress with tar's own -z, -j or -J and run any other com"
	      "mand as its own stage: this option makes tar run a program t"
	      "his cannot read",
	      "");
	check(command_policy_classify_script(p, "true; timeout x make"), "dangerous",
	      "timeout without a duration: what it would run cannot be read"
	      " here, so the pipeline that contains it cannot run.",
	      "");
	check(command_policy_classify_script(p, "true; nice -n 5 rm x"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(command_policy_classify_script(p, "true; vim f"), "dangerous",
	      "'vim' edits files in place, outside the checkpoint, so its c"
	      "hange cannot be rolled back: use edit_file.",
	      "");
	check(command_policy_classify_script(p, "true; mapfile -C cb arr"), "dangerous",
	      "read the lines with 'mapfile' alone and run the command as i"
	      "ts own stage: -C runs a callback this cannot read",
	      "");
	check(command_policy_classify_script(p, "true; taskset -p 1 ls"), "dangerous",
	      "taskset -p: what it would run cannot be read here, so the pi"
	      "peline that contains it cannot run.",
	      "");
	check(command_policy_classify_script(p, "true; shopt -s expand_aliases"), "dangerous",
	      "write the command itself instead of an alias: expanded alias"
	      "es run bodies this cannot read",
	      "");
	check(command_policy_classify_script(p, "true; awk -f prog.awk"), "dangerous",
	      "pass the awk program inline (awk '...'), where it is read: a"
	      " program file runs what this cannot read",
	      "");
	check(command_policy_classify_script(p, "true; bash -c ls extra"), "dangerous",
	      "bash -c with arguments for its script: what it would run can"
	      "not be read here, so the pipeline that contains it cannot ru"
	      "n.",
	      "");
	check(command_policy_classify_script(p, "true; ls `echo x`"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify_script(p, "true; $(echo ls)"), "dangerous",
	      "name the program literally: a program named by a substitutio"
	      "n runs what it prints, which this cannot read.",
	      "");
	check(command_policy_classify_script(p, "cat x 2>&1 | head"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify_script(p, "mkdir -p dir"), "shell_complex",
	      "session script",
	      "filesystem:read,shell:complex,workspace:write");
	check(command_policy_classify_script(p, "diff <(git show HEAD:a.c) a.c"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify_script(p, "cat <<EOF\n/ % ls\nEOF"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(command_policy_classify_script(p, "cat <<EOF | bash\nrm -rf x\nEOF"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(command_policy_classify_script(p, "true; sed -i s/a/b/ f"), "dangerous",
	      "in-place sed edits outside the checkpoint, so it cannot be r"
	      "olled back: use edit_file. To insert a line, pass the existi"
	      "ng surrounding line(s) as old_text and those same lines plus"
	      " the new one as new_text.",
	      "");
	check(command_policy_classify_script(p, "ls # it's"), "shell_complex",
	      "session script",
	      "filesystem:read,shell:complex");
	check(command_policy_classify_script(p, "true; ls 'x"), "dangerous",
	      "its quoting cannot be read (\"ls 'x\"): close every quote, or "
	      "write the text with write_file.",
	      "");
}

/**
 * @brief Renders a list of argvs as words joined by spaces, argvs by " | ".
 *
 * @param argvs  The argvs.
 * @return The text.
 */

static char *argvs_text(const struct sp_vec *argvs)
{
	struct sp_strv *parts = sp_strv_new();
	size_t i;

	for (i = 0; i < argvs->len; i++)
		sp_strv_push(parts, sp_join(" ", static_cast<const struct sp_strv*>(argvs->items[i])));

	return sp_join(" | ", parts);
}

/**
 * @brief Stage reading, launchers, cleanup and git plans, builds, here-documents.
 */

static void test_readers(void)
{
	struct command_policy *p = command_policy_new(NULL, NULL);
	struct sp_vec *plan;
	struct command_policy_cleanup_step *step;
	struct command_policy_git_step *git;
	struct sp_strv *dirs;
	const char *sub, *refusal;

	SP_EXPECT_STR(argvs_text(command_policy_stage_argvs(
			      p, "FOO=1 timeout 5 nice -n 3 make -j4 && bash -c 'ls; cat a' | "
				 "xargs -0 grep y > out", 0)),
		      "make -j4 | ls | cat a | grep y");
	SP_EXPECT_STR(argvs_text(command_policy_unwrapped(p, sp_strv_of("flock", "-u", "f", "ls",
								       NULL), 0, "")),
		      "flock -u f ls");
	SP_EXPECT_STR(argvs_text(command_policy_unwrapped(p, sp_strv_of("env", "-i", "A=1", "ls",
								       "-l", NULL), 0, "")),
		      "ls -l");

	plan = command_policy_cleanup_plan(
		p, "cd build && rm -rf a b 2>/dev/null; find c -name '*.o' -delete");
	SP_EXPECT(plan && plan->len == 3);

	if (plan && plan->len == 3) {
		step = static_cast<struct command_policy_cleanup_step*>(plan->items[0]);
		SP_EXPECT_STR(step->kind, "cd");
		SP_EXPECT_STR(sp_join(" ", step->words), "build");
		step = static_cast<struct command_policy_cleanup_step*>(plan->items[1]);
		SP_EXPECT_STR(sp_join(" ", step->words), "a b");
		SP_EXPECT(step->recursive);
		step = static_cast<struct command_policy_cleanup_step*>(plan->items[2]);
		SP_EXPECT_STR(sp_join(" ", step->words), "c");
	}

	SP_EXPECT(command_policy_cleanup_plan(p, "rm $X") == NULL);
	SP_EXPECT(command_policy_cleanup_plan(p, "ls") == NULL);

	plan = command_policy_git_writes(p, "cd repo && git -C sub add f && git commit -m 'x y'");
	SP_EXPECT(plan && plan->len == 3);

	if (plan && plan->len == 3) {
		git = static_cast<struct command_policy_git_step*>(plan->items[1]);
		SP_EXPECT_STR(git->kind, "git");
		SP_EXPECT_STR(sp_join(" ", git->words), "sub");
		git = static_cast<struct command_policy_git_step*>(plan->items[2]);
		SP_EXPECT_INT(git->words->len, 0);
	}

	SP_EXPECT(command_policy_git_writes(p, "GIT_DIR=x git add f") == NULL);
	SP_EXPECT(command_policy_git_writes(p, "git add -p") == NULL);
	SP_EXPECT(command_policy_builds(p, "make -j4 2>&1 | tee build.log"));
	SP_EXPECT(!command_policy_builds(p, "make > generated/x"));
	SP_EXPECT(!command_policy_builds(p, "ls"));
	SP_EXPECT(command_policy_builds(p, "./build.sh"));
	SP_EXPECT(command_policy_writes_git(p, "git fetch origin"));
	SP_EXPECT(!command_policy_writes_git(p, "git status"));
	SP_EXPECT_STR(command_policy_strip_heredoc_bodies("cat > f <<'EOF'\nline\nEOF\nls"),
		      "cat > f <<'EOF'\nls");

	SP_EXPECT(command_policy_git_command(p, sp_strv_of("git", "-C", "a", "--no-pager", "log",
							    NULL), &sub, &dirs));
	SP_EXPECT_STR(sub, "log");
	SP_EXPECT_STR(sp_join(" ", dirs), "a");
	SP_EXPECT(!command_policy_git_command(p, sp_strv_of("git", "--git-dir=x", "log", NULL),
					      NULL, NULL));

	SP_EXPECT(!command_policy_inside_sandbox(p, "/workspace/../etc"));
	SP_EXPECT(command_policy_inside_sandbox(p, "/tmp/x"));
	SP_EXPECT(command_policy_inside_sandbox(p, "/dev/null"));
	SP_EXPECT(!command_policy_inside_sandbox(p, "/opt"));

	SP_EXPECT(command_policy_outside_read_target(p, "/nonexistent/zz", &refusal) == NULL);
	SP_EXPECT_STR(refusal, "");
	SP_EXPECT(command_policy_outside_read_target(p, "/home/x/.ssh/id", &refusal) == NULL);
	SP_EXPECT_STR(refusal, "/home/x/.ssh/id holds credentials and is never read.");
	SP_EXPECT_STR(command_policy_outside_read_target(p, "/usr/share/doc/*.txt", &refusal),
		      "/usr/share/doc");
}

/**
 * @brief Records each prompt and refuses it.
 *
 * @param ctx     Receives the last prompt (const char **).
 * @param prompt  Question.
 * @return False.
 */

static bool refuse(void *ctx, const char *prompt)
{
	*(const char **)ctx = prompt;

	return false;
}

/**
 * @brief Approves every prompt.
 *
 * @param ctx     Unused.
 * @param prompt  Question.
 * @return True.
 */

static bool accept(void *ctx, const char *prompt)
{
	return true;
}

/**
 * @brief Authorization in each mode, and the mutation policy.
 */

static void test_authorize(void)
{
	struct command_policy *p = command_policy_new(NULL, NULL);
	struct command_assessment *push =
		command_policy_classify(p, "git push origin HEAD:refs/heads/fix/x");
	struct authorization_result *r;
	const char *prompt = NULL;

	r = command_policy_authorize(p, push, EXECUTION_MODE_SAFE, refuse, &prompt);
	SP_EXPECT(!authorization_result_allowed(r));
	SP_EXPECT_STR(r->result->summary,
		      "required capabilities are not allowed: git:publish, network, "
		      "workspace:write Granted in --ask or --auto mode, which is the user's call "
		      "at launch — say what you need it for instead of retrying. To READ a web "
		      "page or a document, use the fetch_url tool instead: it is a native tool, "
		      "needs no shell capability, and works in every mode.");
	SP_EXPECT(prompt == NULL);

	r = command_policy_authorize(p, push, EXECUTION_MODE_ASK, refuse, &prompt);
	SP_EXPECT_STR(prompt, "Run: git push origin HEAD:refs/heads/fix/x ?");
	SP_EXPECT_STR(r->result->status, "cancelled");
	SP_EXPECT_STR(r->result->summary, "command was not approved");

	r = command_policy_authorize(p, push, EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT(authorization_result_allowed(r));
	SP_EXPECT_STR(sp_join(",", sp_set_sorted(r->granted_capabilities)),
		      "filesystem:read,git:publish,network,workspace:write");

	r = command_policy_authorize(p, command_policy_classify(p, "make"), EXECUTION_MODE_SAFE,
				     NULL, NULL);
	SP_EXPECT_STR(r->result->summary, "workspace_mutating commands are disabled in safe mode");
	r = command_policy_authorize(p, command_policy_classify(p, "ls"), EXECUTION_MODE_ASK, NULL,
				     NULL);
	SP_EXPECT(authorization_result_allowed(r));
	r = command_policy_authorize(p, command_policy_classify(p, "make"), EXECUTION_MODE_ASK,
				     accept, NULL);
	SP_EXPECT(authorization_result_allowed(r));
	r = command_policy_authorize(p, command_policy_classify(p, "rm x"), EXECUTION_MODE_AUTO,
				     NULL, NULL);
	SP_EXPECT_STR(r->result->status, "denied");
	SP_EXPECT(sp_startswith(r->result->summary, "command denied: unapproved exe"));
	r = command_policy_authorize(p, command_policy_classify(p, "ssh host ls"),
				     EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT_STR(r->result->summary,
		      "required capabilities are not allowed: remote:write, ssh No mode grants "
		      "that combination here; say so rather than trying another spelling of the "
		      "same command.");

	SP_EXPECT_STR(tool_policy_authorize_mutation(tool_policy_new(EXECUTION_MODE_SAFE, NULL,
								     NULL), "d")->summary,
		      "mutations are disabled in safe mode");
	SP_EXPECT(tool_policy_authorize_mutation(tool_policy_new(EXECUTION_MODE_AUTO, NULL, NULL),
						 "d") == NULL);
	SP_EXPECT_STR(tool_policy_authorize_mutation(tool_policy_new(EXECUTION_MODE_ASK, NULL,
								     NULL), "d")->status,
		      "cancelled");
	SP_EXPECT(tool_policy_authorize_mutation(tool_policy_new(EXECUTION_MODE_ASK, accept, NULL),
						 "d") == NULL);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	sp_env_unset("SPEAR_OBSERVE_COMMANDS");
	SP_RUN(test_classify);
	SP_RUN(test_readers);
	SP_RUN(test_authorize);

	return sp_test_report();
}
