/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the shell command classifier and the mutation policy. The
 * expected values are the reference implementation's answers on the same
 * inputs, with no workspace bound and no observer declared.
 */

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/tool_primitives.h>
#include <common/sp_fs.h>
#include <common/sp_test.h>

#include <stdlib.h>
#include <unistd.h>

/**
 * @brief Checks the classification, the reason and the capabilities of an assessment.
 *
 * @param a               Assessment.
 * @param classification  Expected classification value.
 * @param reason          Expected reason.
 * @param caps            Expected capability values, sorted, joined with commas.
 */

static void check(const CommandAssessment *a, const char *classification,
		  const char *reason, const char *caps)
{
	SP_EXPECT(a != NULL);

	if (!a)
		return;

	SP_EXPECT_STR(command_classification_str(a->classification), classification);
	SP_EXPECT_STR(a->reason, reason);
	SP_EXPECT_STR(sp_join(",", a->required_capabilities->sorted()), caps);
}

/**
 * @brief Every refusal path of the classifier, alone and inside a script.
 */

static void test_classify(void)
{
	CommandPolicy *p = CommandPolicy::create(NULL, NULL);

	check(p->classify("ls -la"), "read_only",
	      "",
	      "filesystem:read");
	check(p->classify("rm -rf x"), "dangerous",
	      "unapproved executable: 'rm' — no tool can delete or rename a"
	      " file. Nothing here can do it: say which file should go and "
	      "why, and leave it to the operator. Emptying it instead leave"
	      "s a file behind.",
	      "");
	check(p->classify("mv a b"), "dangerous",
	      "unapproved executable: 'mv' — no tool can delete or rename a"
	      " file. Nothing here can do it: say which file should go and "
	      "why, and leave it to the operator. Emptying it instead leave"
	      "s a file behind.",
	      "");
	check(p->classify("sed -i s/a/b/ f"), "dangerous",
	      "in-place sed edits outside the checkpoint, so it cannot be r"
	      "olled back: use edit_file. To insert a line, pass the existi"
	      "ng surrounding line(s) as old_text and those same lines plus"
	      " the new one as new_text.",
	      "");
	check(p->classify("curl -X POST http://x"), "read_only",
	      "",
	      "network,remote:write");
	check(p->classify("wget http://x"), "workspace_mutating",
	      "",
	      "network,workspace:write");
	check(p->classify("foo bar"), "dangerous",
	      "build and test with make, cmake, ninja, gcc, pytest or `pyth"
	      "on3 -m unittest discover -s tests`; read with cat, ls, grep,"
	      " find, sed -n, head, tail, wc, stat and diff; run any git co"
	      "mmand; copy files with cp; change files with edit_file/write_file."
	      " 'foo' is none of those, so it is not allowlisted.",
	      "");
	check(p->classify("cat ../x"), "dangerous",
	      "relative path leaves the workspace: '../x' — name it by abso"
	      "lute path instead.",
	      "");
	check(p->classify("find . -delete"), "dangerous",
	      "mutating find action",
	      "");
	check(p->classify("eval ls"), "dangerous",
	      "run the command itself as its own stage, where it is judged "
	      "as written: 'eval' runs code this cannot read, so it is refu"
	      "sed",
	      "");
	check(p->classify("awk 'BEGIN{system(\"ls\")}'"), "dangerous",
	      "an awk program that starts a command runs what this cannot r"
	      "ead.",
	      "");
	check(p->classify("bash -c 'rm -rf src'"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(p->classify("ls | grep x 2>/dev/null"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify("echo hi > /etc/x"), "dangerous",
	      "a redirection would write outside the workspace: '/etc/x'.",
	      "");
	check(p->classify("cat < ../in"), "dangerous",
	      "relative path leaves the workspace: '../in' — name it by abs"
	      "olute path instead.",
	      "");
	check(p->classify("echo $(rm -rf a)"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(p->classify("echo \"$(ls"), "dangerous",
	      "a command substitution is not closed, so what it runs cannot"
	      " be read.",
	      "");
	check(p->classify("ls 'abc"), "dangerous",
	      "its quoting cannot be read (No closing quotation): close eve"
	      "ry quote, or write the text with write_file.",
	      "");
	check(p->classify("cp -f a b"), "dangerous",
	      "cp: explicit removal/backup options are not permitted; use a"
	      "n ordinary copy.",
	      "");
	check(p->classify("env FOO=1 ls"), "workspace_mutating",
	      "",
	      "filesystem:read,workspace:write");
	check(p->classify("watch ls"), "dangerous",
	      "run the command itself: 'watch' runs it under conditions thi"
	      "s does not model, so it is refused",
	      "");
	check(p->classify("ls; $X"), "dangerous",
	      "name the program literally: '$X' runs a program this cannot "
	      "read, so the pipeline that contains it cannot run.",
	      "");
	check(p->classify("X=ls; $X -l"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify("python3 -m pytest"), "workspace_mutating",
	      "",
	      "filesystem:read,workspace:write");
	check(p->classify("bash -n s.sh"), "read_only",
	      "",
	      "filesystem:read");
	check(p->classify("cat /etc/shadow"), "dangerous",
	      "/etc/shadow holds credentials and is never read.",
	      "");
	check(p->classify("ls /"), "read_only",
	      "",
	      "filesystem:read,host:read");
	check(p->classify("find . -exec rm {} ;"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(p->classify("bash -c \"$(cat x)\""), "dangerous",
	      "bash -c with a script the outer shell expands (single quotes"
	      " pass it as written): what it would run cannot be read here,"
	      " so the pipeline that contains it cannot run.",
	      "");
	check(p->classify("for f in a b; do grep x $f; done"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify("printf 'x' >> out.txt"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex,workspace:write");
	check(p->classify(""), "dangerous",
	      "empty command",
	      "");
	check(p->classify_script("true; tar -xIzstd f"), "dangerous",
	      "decompress with tar's own -z, -j or -J and run any other com"
	      "mand as its own stage: this option makes tar run a program t"
	      "his cannot read",
	      "");
	check(p->classify_script("true; timeout x make"), "dangerous",
	      "timeout without a duration: what it would run cannot be read"
	      " here, so the pipeline that contains it cannot run.",
	      "");
	check(p->classify_script("true; nice -n 5 rm x"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(p->classify_script("true; vim f"), "dangerous",
	      "'vim' edits files in place, outside the checkpoint, so its c"
	      "hange cannot be rolled back: use edit_file.",
	      "");
	check(p->classify_script("true; mapfile -C cb arr"), "dangerous",
	      "read the lines with 'mapfile' alone and run the command as i"
	      "ts own stage: -C runs a callback this cannot read",
	      "");
	check(p->classify_script("true; taskset -p 1 ls"), "dangerous",
	      "taskset -p: what it would run cannot be read here, so the pi"
	      "peline that contains it cannot run.",
	      "");
	check(p->classify_script("true; shopt -s expand_aliases"), "dangerous",
	      "write the command itself instead of an alias: expanded alias"
	      "es run bodies this cannot read",
	      "");
	check(p->classify_script("true; awk -f prog.awk"), "dangerous",
	      "pass the awk program inline (awk '...'), where it is read: a"
	      " program file runs what this cannot read",
	      "");
	check(p->classify_script("true; bash -c ls extra"), "dangerous",
	      "bash -c with arguments for its script: what it would run can"
	      "not be read here, so the pipeline that contains it cannot ru"
	      "n.",
	      "");
	check(p->classify_script("true; ls `echo x`"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify_script("true; $(echo ls)"), "dangerous",
	      "name the program literally: a program named by a substitutio"
	      "n runs what it prints, which this cannot read.",
	      "");
	check(p->classify_script("cat x 2>&1 | head"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify_script("mkdir -p dir"), "shell_complex",
	      "session script",
	      "filesystem:read,shell:complex,workspace:write");
	check(p->classify_script("diff <(git show HEAD:a.c) a.c"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify_script("cat <<EOF\n/ % ls\nEOF"), "shell_complex",
	      "shell syntax",
	      "filesystem:read,shell:complex");
	check(p->classify_script("cat <<EOF | bash\nrm -rf x\nEOF"), "dangerous",
	      "'rm' is not allowlisted, so the pipeline that contains it ca"
	      "nnot run.",
	      "");
	check(p->classify_script("true; sed -i s/a/b/ f"), "dangerous",
	      "in-place sed edits outside the checkpoint, so it cannot be r"
	      "olled back: use edit_file. To insert a line, pass the existi"
	      "ng surrounding line(s) as old_text and those same lines plus"
	      " the new one as new_text.",
	      "");
	check(p->classify_script("ls # it's"), "shell_complex",
	      "session script",
	      "filesystem:read,shell:complex");
	check(p->classify_script("true; ls 'x"), "dangerous",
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

static char *argvs_text(const Vec *argvs)
{
	Strv *parts = Strv::create();
	size_t i;

	for (i = 0; i < argvs->len; i++)
		parts->push(sp_join(" ", static_cast<const Strv*>(argvs->items[i])));

	return sp_join(" | ", parts);
}

/**
 * @brief Stage reading, launchers, cleanup and git plans, builds, here-documents.
 */

static void test_readers(void)
{
	CommandPolicy *p = CommandPolicy::create(NULL, NULL);
	Vec *plan;
	struct command_policy_cleanup_step *step;
	Strv *dirs;
	const char *sub, *refusal;

	SP_EXPECT_STR(argvs_text(p->stage_argvs("FOO=1 timeout 5 nice -n 3 make -j4 && bash -c 'ls; cat a' | "
				 "xargs -0 grep y > out", 0)),
		      "make -j4 | ls | cat a | grep y");
	SP_EXPECT_STR(argvs_text(p->unwrapped(Strv::of("flock", "-u", "f", "ls",
								       NULL), 0, "")),
		      "flock -u f ls");
	SP_EXPECT_STR(argvs_text(p->unwrapped(Strv::of("env", "-i", "A=1", "ls",
								       "-l", NULL), 0, "")),
		      "ls -l");

	plan = p->cleanup_plan("cd build && rm -rf a b 2>/dev/null; find c -name '*.o' -delete");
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

	SP_EXPECT(p->cleanup_plan("rm $X") == NULL);
	SP_EXPECT(p->cleanup_plan("ls") == NULL);

	SP_EXPECT(p->builds("make -j4 2>&1 | tee build.log"));
	SP_EXPECT(!p->builds("make > generated/x"));
	SP_EXPECT(!p->builds("ls"));
	SP_EXPECT(p->builds("./build.sh"));
	SP_EXPECT_STR(CommandPolicy::strip_heredoc_bodies("cat > f <<'EOF'\nline\nEOF\nls"),
		      "cat > f <<'EOF'\nls");

	SP_EXPECT(p->git_command(Strv::of("git", "-C", "a", "--no-pager", "log",
							    NULL), &sub, &dirs));
	SP_EXPECT_STR(sub, "log");
	SP_EXPECT_STR(sp_join(" ", dirs), "a");
	SP_EXPECT(!p->git_command(Strv::of("git", "--git-dir", "x", "-C", "b", "log", NULL),
					      &sub, &dirs));
	SP_EXPECT_STR(sub, "log");
	SP_EXPECT_STR(sp_join(" ", dirs), "b");

	SP_EXPECT(!p->inside_workspace("/workspace/../etc"));
	SP_EXPECT(p->inside_workspace("/tmp/x"));
	SP_EXPECT(p->inside_workspace("/dev/null"));
	SP_EXPECT(!p->inside_workspace("/opt"));

	SP_EXPECT(p->outside_read_target("/nonexistent/zz", &refusal) == NULL);
	SP_EXPECT_STR(refusal, "");
	SP_EXPECT(p->outside_read_target("/home/x/.ssh/id", &refusal) == NULL);
	SP_EXPECT_STR(refusal, "/home/x/.ssh/id holds credentials and is never read.");
	SP_EXPECT_STR(p->outside_read_target("/usr/share/doc/*.txt", &refusal),
		      "/usr/share/doc");
}

/**
 * @brief Every git command runs, classified by what it touches.
 */

static void test_git_table(void)
{
	static const char *const R = "filesystem:read";
	static const char *const W = "filesystem:read,workspace:write";
	static const char *const N = "filesystem:read,network";
	static const char *const NW = "filesystem:read,network,workspace:write";
	static const char *const P = "filesystem:read,network,remote:write";
	static const struct {
		const char *command, *classification, *caps;
	} table[] = {
		{ "git status", "read_only", R },
		{ "git log --oneline -5", "read_only", R },
		{ "git branch -a", "read_only", R },
		{ "git branch --contains HEAD", "read_only", R },
		{ "git tag -l 'v*'", "read_only", R },
		{ "git stash list", "read_only", R },
		{ "git config --get user.name", "read_only", R },
		{ "git ls-remote origin", "read_only", N },
		{ "git diff --output=d.patch", "workspace_mutating", W },
		{ "git branch new", "workspace_mutating", W },
		{ "git branch -D old", "workspace_mutating", W },
		{ "git commit --amend", "workspace_mutating", W },
		{ "git rebase -i HEAD~3", "workspace_mutating", W },
		{ "git reset --hard HEAD~1", "workspace_mutating", W },
		{ "git tag -a v1 -m v1", "workspace_mutating", W },
		{ "git stash", "workspace_mutating", W },
		{ "git add -p", "workspace_mutating", W },
		{ "git -c user.name=x commit -m m", "workspace_mutating", W },
		{ "git -C sub --git-dir=.git --work-tree . checkout -b x", "workspace_mutating", W },
		{ "GIT_EDITOR=true git commit --amend", "workspace_mutating", W },
		{ "GIT_SEQUENCE_EDITOR=\"sed -i 1s/pick/reword/\" git rebase -i HEAD~2",
		  "workspace_mutating", W },
		{ "git fetch origin", "workspace_mutating", NW },
		{ "git pull --rebase", "workspace_mutating", NW },
		{ "git remote update", "workspace_mutating", NW },
		{ "git submodule update --init", "workspace_mutating", NW },
		{ "git push --force origin main", "read_only", P },
		{ "git push origin --delete fix/x", "read_only", P },
		{ "git push --tags", "read_only", P },
		{ "git push --mirror backup", "read_only", P },
		{ "GIT_SSH_COMMAND='ssh -v' git push -u origin HEAD", "workspace_mutating",
		  "filesystem:read,network,remote:write,workspace:write" },
		{ "git -C sub --no-pager log", "read_only", R },
		{ "git -c core.pager=cat log", "workspace_mutating", W },
		{ "GIT_PAGER=cat git log", "workspace_mutating", W },
		{ "git send-email --to=a@b 0001.patch", "read_only", P },
		{ "git my-alias", "workspace_mutating", NW },
	};
	CommandPolicy *p = CommandPolicy::create(NULL, NULL);
	size_t i;

	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		check(p->classify(table[i].command), table[i].classification, "", table[i].caps);

	/* The assignments stay the command's environment. */

	SP_EXPECT_STR(sp_join(" ", p->classify("GIT_EDITOR=true git commit --amend")->argv),
		      "env GIT_EDITOR=true git commit --amend");

	/* Inside a script, the same capabilities and no refusal. */

	check(p->classify("cd sub && GIT_EDITOR=true git rebase --continue"), "shell_complex",
	      "shell syntax", "filesystem:read,shell:complex,workspace:write");
	check(p->classify("git push origin main && git push origin v1"), "shell_complex",
	      "shell syntax", "filesystem:read,network,remote:write,shell:complex");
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
	CommandPolicy *p = CommandPolicy::create(NULL, NULL);
	CommandAssessment *push = p->classify("git push --force origin main");
	AuthorizationResult *r;
	const char *prompt = NULL;

	/* SAFE grants no network: the session layer asks instead, for git alone. */

	r = p->authorize(push, EXECUTION_MODE_SAFE, refuse, &prompt);
	SP_EXPECT(!r->allowed());
	SP_EXPECT(sp_startswith(r->result->summary,
				"required capabilities are not allowed: network, remote:write"));
	SP_EXPECT(prompt == NULL);

	r = p->authorize(push, EXECUTION_MODE_ASK, refuse, &prompt);
	SP_EXPECT_STR(prompt, "Run: git push --force origin main ?");
	SP_EXPECT_STR(r->result->status, "cancelled");
	SP_EXPECT_STR(r->result->summary, "command was not approved");

	r = p->authorize(push, EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT(r->allowed());
	SP_EXPECT_STR(sp_join(",", r->granted_capabilities->sorted()),
		      "filesystem:read,network,remote:write");

	r = p->authorize(p->classify("GIT_SEQUENCE_EDITOR=true git rebase -i HEAD~2"),
			 EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT(r->allowed());
	r = p->authorize(p->classify("git branch -D old"), EXECUTION_MODE_ASK, refuse, &prompt);
	SP_EXPECT_STR(prompt, "Run: git branch -D old ?");

	r = p->authorize(p->classify("make"), EXECUTION_MODE_SAFE,
				     NULL, NULL);
	SP_EXPECT_STR(r->result->summary, "workspace_mutating commands are disabled in safe mode");
	r = p->authorize(p->classify("ls"), EXECUTION_MODE_ASK, NULL,
				     NULL);
	SP_EXPECT(r->allowed());
	r = p->authorize(p->classify("make"), EXECUTION_MODE_ASK,
				     accept, NULL);
	SP_EXPECT(r->allowed());
	r = p->authorize(p->classify("rm x"), EXECUTION_MODE_AUTO,
				     NULL, NULL);
	SP_EXPECT_STR(r->result->status, "denied");
	SP_EXPECT(sp_startswith(r->result->summary, "command denied: unapproved exe"));
	r = p->authorize(p->classify("curl -X POST http://x"),
			 EXECUTION_MODE_SAFE, refuse, &prompt);
	SP_EXPECT(!r->allowed());
	SP_EXPECT_STR(r->result->summary,
		      "required capabilities are not allowed: network, remote:write "
		      "Granted in --ask or --auto mode, which is the user's call "
		      "at launch — say what you need it for instead of retrying. To READ a web "
		      "page or a document, use the fetch_url tool instead: it is a native tool, "
		      "needs no shell capability, and works in every mode.");

	r = p->authorize(p->classify("ssh host ls"),
				     EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT_STR(r->result->summary,
		      "required capabilities are not allowed: ssh No mode grants "
		      "that combination here; say so rather than trying another spelling of the "
		      "same command.");
	r = p->authorize(p->classify("curl -X POST http://x"),
			 EXECUTION_MODE_ASK, accept, NULL);
	SP_EXPECT(r->allowed());
	r = p->authorize(p->classify("curl -X POST http://x"),
			 EXECUTION_MODE_AUTO, NULL, NULL);
	SP_EXPECT_STR(sp_join(",", r->granted_capabilities->sorted()),
		      "network,remote:write");

	SP_EXPECT_STR((ToolPolicy::create(EXECUTION_MODE_SAFE, NULL,
								     NULL))->authorize_mutation("d")->summary,
		      "mutations are disabled in safe mode");
	SP_EXPECT((ToolPolicy::create(EXECUTION_MODE_AUTO, NULL, NULL))->authorize_mutation(
						 "d") == NULL);
	SP_EXPECT_STR((ToolPolicy::create(EXECUTION_MODE_ASK, NULL,
								     NULL))->authorize_mutation("d")->status,
		      "cancelled");
	SP_EXPECT((ToolPolicy::create(EXECUTION_MODE_ASK, accept, NULL))->authorize_mutation(
						 "d") == NULL);
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed.
 */

static void test_browser_policy(void)
{
	const CapabilityPolicy *policy = tool_primitives_default_capability_policy();
	const CapabilityPolicy *offline = policy->without_network();
	SP_EXPECT(!Set::has(policy->for_mode(EXECUTION_MODE_SAFE), "browser"));
	SP_EXPECT(Set::has(policy->for_mode(EXECUTION_MODE_ASK), "browser"));
	SP_EXPECT(Set::has(policy->for_mode(EXECUTION_MODE_AUTO), "browser"));
	SP_EXPECT(!Set::has(offline->for_mode(EXECUTION_MODE_ASK), "browser"));
	SP_EXPECT(!Set::has(offline->for_mode(EXECUTION_MODE_AUTO), "browser"));
	SP_EXPECT(CommandPolicy::holds_credentials("/run/spearka-browser/browser.sock"));
	SP_EXPECT(CommandPolicy::holds_credentials("/run/spearka-browser/relay.py"));
}

/** @brief The login each kind of image keeps for Claude Code is never read. */

static void test_image_login(void)
{
	const char *home = sp_env_get("HOME", NULL);
	char tmpl[] = "/tmp/test_image_login.XXXXXX";
	const char *base = mkdtemp(tmpl);
	const char *dir = sp_path_join(base, ".claude-images/acme-base", NULL);

	SP_EXPECT_INT(sp_fs_makedirs(dir, 0700, true), 0);
	sp_env_set("HOME", base);
	SP_EXPECT(CommandPolicy::holds_credentials(sp_path_join(dir, ".credentials.json", NULL)));
	SP_EXPECT(!CommandPolicy::holds_credentials(sp_path_join(base, "notes.md", NULL)));
	sp_env_set("HOME", home ? home : "");
	SP_EXPECT(system(sp_cat("rm -rf '", base, "'", NULL)) == 0);
}

int main(void)
{
	sp_init();
	sp_env_unset("SPEARKA_OBSERVE_COMMANDS");
	SP_RUN(test_classify);
	SP_RUN(test_readers);
	SP_RUN(test_git_table);
	SP_RUN(test_authorize);
	SP_RUN(test_browser_policy);
	SP_RUN(test_image_login);

	return sp_test_report();
}
