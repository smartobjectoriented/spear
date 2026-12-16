/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Command classification and authorization.
 *
 * CommandPolicy decides what a shell command needs and whether the
 * current mode grants it; ToolPolicy does the same for filesystem and
 * persistence mutations. Neither runs anything.
 */

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/stat.h>

#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/control_overrides.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/sandbox/session_scratch.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#define CAP(name) tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_##name)

/*
 * Credentials that sit beside what a read may be granted: SPEAR's own, in
 * its state directory, and the usual stores of a home directory. A read that
 * names one is refused; a read of a directory holding one gets it masked in
 * the sandbox, since a bound directory shows everything under it.
 */

static const char *const state_credentials[] = {
	"bridge/token", "bridge/events/subscriptions.json", "connect/bridge.auth",
	"connect/control-plane.key", "connect/tunnel-client.yaml", "connect/gitlab.token", NULL,
};

static const char *const home_credentials[] = {
	".ssh", ".gnupg", ".aws", ".docker", ".kube", ".netrc", ".pgpass", ".git-credentials",
	".claude.json", ".claude/.credentials.json", ".codex", ".config/gh", ".bash_history", NULL,
};

/* A redirection that duplicates a descriptor: `>&2`, the `>&1` of `2>&1`. */

#define FD_DUPLICATE "[<>]&(?:\\d+|-)(?![\\w./])"

/*
 * `sed -i` edits in place. It is refused rather than granted workspace
 * write: edit_file shows a diff, and routing edits through it is what keeps
 * them visible and reviewable. Matches -i, -i.bak, -ni and --in-place.
 */

#define SED_IN_PLACE "^(--in-place|-[a-hj-zA-Z]*i)"

/* Every interpreter is one program whatever its version. */

#define VERSIONED_INTERPRETER "(?:python|pypy|perl|ruby|lua|php|tclsh|node)\\d[\\d.]*"

#define DEFERRED_HINT_FMT                                                              \
	"run the command itself as its own stage, where it is judged as written: '%s' " \
	"runs code this cannot read, so it is refused"

/*
 * tar options that run a program: to receive each extracted file, to
 * (de)compress, at a checkpoint, between volumes, or as the remote shell.
 */

#define TAR_RUNS                                                                      \
	"--(?:to-command|use-compress-program|checkpoint-action|info-script|"         \
	"new-volume-script|rsh-command|rmt-command)(?:=|$)"

/* An awk program that starts a command runs what this cannot read. */

#define AWK_RUNS "\\bsystem\\s*\\(|\\|\\s*\"|\"\\s*\\|\\s*getline|\\|&"

/*
 * A ref this accepts: ref syntax without shell metacharacters, no "." or
 * ".." component, so neither a path nor a command can hide in the name.
 */

#define GIT_SAFE_REF "^(?!-)[A-Za-z0-9_@][A-Za-z0-9._/@-]*\\Z"

/*
 * The one publication this allows: HEAD of the current branch to a
 * feature-branch ref of the workspace's own `origin`, named by one plain
 * segment under fix/, feature/ or feat/.
 */

#define GIT_PUBLISH_REF "^HEAD:refs/heads/(?:fix|feature|feat)/[A-Za-z0-9][A-Za-z0-9._-]*\\Z"

/*
 * The same publication, in the natural form: the branch by name instead of
 * HEAD:refs/heads/, on `origin` alone, optionally with -u to set up
 * tracking. Nothing else may accompany it.
 */

#define GIT_PUBLISH_BRANCH "^(?:fix|feature|feat)/[A-Za-z0-9][A-Za-z0-9._-]*\\Z"

/*
 * GitLab's fixed push options for creating a merge request with automatic
 * merge: the only options that may accompany the publication. Each is
 * spelled as the two words git reads.
 */

static const char *const git_merge_request_options[] = {
	"-o merge_request.create",
	"-o merge_request.target=main",
	"-o merge_request.merge_when_pipeline_succeeds",
	NULL,
};

#define SHELL_SYNTAX "[|&;<>`$\\(\\)\\n]"

/*
 * Mount points the sandbox builds for itself. An outside read may not be
 * granted at one of these, nor at any ancestor of one: the bind would be
 * applied over a mount the sandbox needs.
 */

static const char *const fixed_sandbox_mount_points[] = {
	"/proc", "/dev", "/usr", "/bin", "/lib", "/lib64", "/etc", NULL,
};

/*
 * Credential material stays refused even though reading is otherwise open:
 * the model is served over the network, so a file read here is a file sent
 * there.
 */

#define SECRET_PATHS                                                                  \
	"(^|/)(\\.ssh|\\.gnupg|\\.aws|\\.docker|\\.kube|\\.netrc|\\.pgpass|"          \
	"\\.git-credentials|id_[a-z0-9]+|shadow|gshadow|sudoers)(/|$)"

#define REMOVE_OPTION "-[rRfvd]+|--(?:recursive|force|verbose|dir)"
#define UNREAD "[$`*?\\[\\]{}~]"

/*
 * A literal assignment: `F=x`, `F='x'`. A value built from a substitution is
 * not known before the command runs: the unquoted form needs at least one
 * character, and every form must end the word.
 */

#define LITERAL_ASSIGNMENT                                                            \
	"(?:^|[\\s;&|(])([A-Za-z_]\\w*)=(?:'([^']*)'|\"([^\"$`]*)\"|([^\\s;&|()<>'\"$`]+))" \
	"(?=$|[\\s;&|()<>])"

/*
 * A `>` inside quotes is text, not an operator, and neither is `\>`; `\\>`
 * is an escaped backslash followed by a real redirection.
 */

#define REDIRECTION "(?<![=])(?<!(?<!\\\\)\\\\)\\d*>{1,2}\\|?(&?)\\s*([^\\s;|&()<>]*)"

#define HEREDOC_RE "<<-?\\s*(['\"]?)([A-Za-z_][\\w-]*)\\1"
#define ASSIGNMENT "^[A-Za-z_][A-Za-z0-9_]*="
#define MAX_UNWRAP 4
#define DURATION "\\d+(?:\\.\\d+)?[smhd]?"
#define DUPLICATION "\\d*[<>]&(?:\\d+|-)"
#define BUILD_SCRIPT                                                                  \
	"(?:^|[-_])build(?:[-_][\\w-]*)?\\.sh$|^configure$|^autogen\\.sh$|^updiff\\.sh$"
#define OUTPUT_PATH "(?:^|/)(?:generated|build/tmp)(?:/|$)"

/* Interactive forms hand the change to an editor or a prompt. */

#define GIT_INTERACTIVE "^(?:-[a-zA-Z]*[pie][a-zA-Z]*|--(?:patch|interactive|edit)\\b.*)$"

/* Words that steer git, or a program it runs, from the environment. */

#define GIT_STEERING                                                                  \
	"GIT_|(?:^|[^\\w$])(?:HOME|PATH|XDG_\\w+|LD_\\w+|BASH_ENV|ENV|EDITOR|VISUAL|PAGER)="

#define NO_DELETE_HINT                                                                \
	" — no tool can delete or rename a file. Nothing here can do it: say which "  \
	"file should go and why, and leave it to the operator. Emptying it instead "  \
	"leaves a file behind."

#define SED_IN_PLACE_REFUSAL                                                          \
	"in-place sed edits outside the checkpoint, so it cannot be rolled back: use " \
	"edit_file. To insert a line, pass the existing surrounding line(s) as "      \
	"old_text and those same lines plus the new one as new_text."

#define SUBSTITUTED_PROGRAM                                                           \
	"name the program literally: a program named by a substitution runs what it " \
	"prints, which this cannot read."

/**
 * @brief The program sets and word lists the classifier judges against.
 */

static struct {
	Set *read_only_bins;
	Set *shell_editors;
	Set *git_read_only;
	Set *workspace_mutating_bins;
	Set *interpreter_bins;
	Set *interpreter_test_modules;
	Set *dangerous_bins;
	Set *code_runners;
	Set *deferred_runners;
	Set *unmodelled_launchers;
	Set *awk_bins;
	Set *find_runs;
	Set *find_writes;
	Set *shell_builtins;
	Set *network_bins;
	Set *ssh_bins;
	Set *container_bins;
	Set *gpu_bins;
	Set *git_network_write;
	Set *git_local_write;
	Set *git_network_only;
	Set *git_commit;
	Set *git_merge;
	Set *redirect_sinks;
	Set *sensitive_capabilities;
	Set *removers;
	Set *beside_cleanup;
	Set *find_valued;
	Set *heredoc_shells;
	Set *shell_openers;
	Set *shell_closers;
	Set *stage_keywords;
	Set *separators;
	Set *script_shells;
	Set *build_bins;
	Set *beside_a_build;
	Set *git_plain_options;
	Set *beside_git;
	Set *removal_bins;
} sets;

static pthread_once_t sets_once = PTHREAD_ONCE_INIT;

static void build_sets(void);

/**
 * @brief Gives the classifier's sets, built at the first use.
 *
 * @return The sets.
 */

static inline void need_sets(void)
{
	pthread_once(&sets_once, build_sets);
}

#define S(field) (need_sets(), (const Set *)sets.field)

/**
 * @brief Tells whether a pattern matches at the start of a string.
 *
 * @param pattern  Pattern.
 * @param s        Subject.
 * @return True on a match.
 */

static bool re_match(const char *pattern, const char *s)
{
	return Re::match_p(pattern, 0, s) != NULL;
}

/**
 * @brief Tells whether a pattern matches anywhere in a string.
 *
 * @param pattern  Pattern.
 * @param s        Subject.
 * @return True on a match.
 */

static bool re_search(const char *pattern, const char *s)
{
	return Re::search_p(pattern, 0, s) != NULL;
}

/**
 * @brief Tells whether a pattern matches a whole string.
 *
 * @param pattern  Pattern.
 * @param s        Subject.
 * @return True on a match.
 */

static bool re_full(const char *pattern, const char *s)
{
	return Re::fullmatch_p(pattern, 0, s) != NULL;
}

/**
 * @brief Tells whether a string is one of a NULL-terminated list.
 *
 * @param s      String.
 * @param words  The list.
 * @return True when it is.
 */

static bool among(const char *s, const char *const *words)
{
	for (; *words; words++) {
		if (sp_streq(s, *words))
			return true;
	}

	return false;
}

/**
 * @brief The words of a list from a position on.
 *
 * @param argv  List.
 * @param from  First position kept.
 * @return A new list.
 */

static Strv *from(const Strv *argv, size_t from_index)
{
	return Strv::slice(argv, (int64_t)from_index, SP_END);
}

/**
 * @brief Splits a stage into words as a POSIX shell quotes them.
 *
 * @param text  Stage.
 * @return The words; NULL, with no error pending, when the quoting does not close.
 */

static Strv *split_words(const char *text)
{
	Strv *argv = sp_shlex_split(text);

	if (!argv)
		sp_err_clear();

	return argv;
}

/**
 * @brief Lists the credential files and directories present on this machine.
 *
 * SPEAR's own under its state directory, the usual stores of a home
 * directory, and the operator-configured GitLab token file under both its
 * normalized and its resolved path.
 *
 * @return The paths, normalized, each once.
 */

Strv *CommandPolicy::credential_paths()
{
	const char *states[2] = { sp_env_get("SPEAR_STATE_DIR", ""),
				  sp_path_expanduser("~/.spear/state") };
	const char *homes[2] = { sp_path_expanduser("~"), sp_env_get("HOME", "") };
	Strv *found = Strv::create();
	const char *token_file;
	const char *paths[2];
	char *resolved;
	int i, j;

	/* A controller socket is a privileged channel, even with a read-only bind. */
	found->push("/run/spear-browser");

	for (i = 0; i < 4; i++) {
		const char *base = i < 2 ? states[i] : homes[i - 2];
		const char *const *names = i < 2 ? state_credentials : home_credentials;

		/* Each base is a set member: the same directory twice is read once. */

		if ((i == 1 && sp_streq(base, states[0])) || (i == 3 && sp_streq(base, homes[0])))
			continue;

		for (j = 0; base && *base && names[j]; j++) {
			char *path = sp_path_normpath(sp_path_join(base, names[j], NULL));

			if (sp_fs_lexists(path) && !found->contains(path))
				found->push(path);
		}
	}

	/*
	 * The operator-configured GitLab token file, wherever it is: both the
	 * normalized path and the resolved one, so that a symlink is no way
	 * round the check.
	 */

	token_file = sp_strip(sp_env_get("SPEAR_GITLAB_TOKEN_FILE", ""));

	if (*token_file) {
		resolved = sp_path_realpath(token_file);

		if (!resolved) {
			sp_err_clear();
			resolved = sp_path_normpath(token_file);
		}

		paths[0] = sp_path_normpath(token_file);
		paths[1] = sp_path_normpath(resolved);

		for (i = 0; i < 2; i++) {
			if (!found->contains(paths[i]))
				found->push(paths[i]);
		}
	}

	return found;
}

/**
 * @brief Tells whether a path is a credential path, or lies inside one.
 *
 * @param path  Path to judge; it is normalized first.
 * @return True for a credential path or a path under one.
 */

bool CommandPolicy::holds_credentials(const char *path)
{
	Strv *secrets = CommandPolicy::credential_paths();
	char *normal = sp_path_normpath(path);
	size_t i;

	for (i = 0; i < secrets->len; i++) {
		if (sp_streq(normal, secrets->items[i]) ||
		    sp_startswith(normal, sp_cat(secrets->items[i], "/", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief The command with the inside of every quoted string blanked out.
 *
 * Lengths are kept, so a match found in the result spans the same text in
 * the command.
 *
 * @param command  Command as written.
 * @return The masked copy.
 */

static char *mask_quoted(const char *command)
{
	size_t n = strlen(command), i;
	char *out = static_cast<char*>(sp_alloc_atomic(n + 1));
	bool escaped = false;
	char quote = 0;

	for (i = 0; i < n; i++) {
		char c = command[i];

		if (!quote) {
			out[i] = c;

			if ((c == '\'' || c == '"') && !escaped)
				quote = c;

			escaped = c == '\\' && !escaped;
		} else if (c == quote && !(quote == '"' && escaped)) {
			out[i] = c;
			quote = 0;
			escaped = false;
		} else {
			out[i] = ' ';
			escaped = quote == '"' && c == '\\' && !escaped;
		}
	}

	out[n] = '\0';

	return out;
}

/**
 * @brief Builds an assessment with its optional fields at their defaults.
 *
 * @param command         Command as written.
 * @param argv            Its words; NULL for none. The list is copied.
 * @param classification  What the command is.
 * @return The assessment: reason "", no capability, no host read path.
 */

CommandAssessment *CommandAssessment::create(const char *command,
						     const Strv *argv,
						     enum command_classification classification)
{
	CommandAssessment *self = SP_NEW(CommandAssessment);

	self->command = command;
	self->argv = argv ? argv->copy() : Strv::create();
	self->classification = classification;
	self->reason = "";
	self->required_capabilities = Set::create();
	self->host_read_paths = Strv::create();

	return self;
}

/**
 * @brief Builds an authorization outcome.
 *
 * @param result                Terminal result of a refusal; NULL when allowed.
 * @param granted_capabilities  Capability values granted; NULL for none.
 * @return The outcome.
 */

AuthorizationResult *AuthorizationResult::create(ToolResult *result,
							 Set *granted_capabilities)
{
	AuthorizationResult *self = SP_NEW(AuthorizationResult);

	self->result = result;
	self->granted_capabilities = granted_capabilities ? granted_capabilities : Set::create();

	return self;
}

/**
 * @brief Tells whether the command may run.
 *
 * @return True when no terminal result was set.
 */

bool AuthorizationResult::allowed() const
{
	return this->result == NULL;
}

/**
 * @brief Programs the deployment declares as observers, from the environment.
 *
 * An observer reads the workspace and writes only under $TMPDIR. Declared in
 * SPEAR_OBSERVE_COMMANDS (names separated by spaces or commas), it is
 * treated as read-only, so SAFE runs it like `grep`.
 *
 * @return The valid names declared.
 */

static Set *observe_commands(void)
{
	Strv *names = Re::split_p("[\\s,]+", 0,
					      sp_env_get("SPEAR_OBSERVE_COMMANDS", ""), 0);
	Set *found = Set::create();
	size_t i;

	for (i = 0; names && i < names->len; i++) {
		if (re_full("[A-Za-z0-9][A-Za-z0-9._+-]*", names->items[i]))
			Set::add(found, names->items[i]);
	}

	return found;
}

/**
 * @brief Builds every set of the classifier, once.
 */

static void build_sets(void)
{
	sets.read_only_bins = Set::of(
		"cat", "ls", "rg", "grep", "egrep", "fgrep", "find", "head", "tail", "wc", "stat",
		"file", "pwd", "tree", "du", "df", "which", "type", "readlink", "basename",
		"dirname", "md5sum", "sha256sum", "diff", "sort", "uniq", "cut", "sed", "tr",
		"printf", "nl", "tac", "rev", "column", "realpath", "nproc", "uname", "date", "id",
		"findmnt", NULL);
	sets.read_only_bins->update(observe_commands());
	sets.shell_editors = Set::of("ed", "red", "ex", "vi", "vim", "nvim", "view", "vimdiff",
				       "emacs", "nano", "pico", "joe", "mcedit", NULL);
	sets.git_read_only = Set::of("status", "log", "diff", "show", "branch", "ls-files",
				       "blame", "describe", "rev-parse", "reflog", NULL);

	/* `tee` writes a file with no redirection operator at all. */

	sets.workspace_mutating_bins = Set::of("make", "cmake", "ninja", "pytest", "tee", "cp",
						 "gcc", "cc", "g++", "c++", "clang", "clang++",
						 NULL);
	sets.interpreter_bins = Set::of("python", "python3", NULL);
	sets.interpreter_test_modules = Set::of("pytest", "unittest", NULL);
	sets.dangerous_bins = Set::of(
		"sudo", "su", "doas", "rm", "mv", "dd", "mkfs", "mount", "umount", "chmod", "chown",
		"kill", "pkill", "shutdown", "reboot", "rsync", "python", "python3", "bash", "sh",
		"zsh", "fish", "env", "dash", "ash", "ksh", "mksh", "csh", "tcsh", "busybox", "pypy",
		"pypy3", "perl", "ruby", "node", "nodejs", "php", "lua", "tclsh", "Rscript", NULL);

	/*
	 * What only runs code: the sandbox's mounts are its boundary, as they
	 * are for `make`. chmod, chown, kill and pkill are confined the same
	 * way: modes inside the mounts, the sandbox's own PID namespace.
	 */

	sets.code_runners = Set::of(
		"python", "python3", "pypy", "pypy3", "perl", "ruby", "node", "nodejs", "php", "lua",
		"tclsh", "Rscript", "env", "bash", "sh", "zsh", "fish", "dash", "ash", "ksh", "mksh",
		"csh", "tcsh", "chmod", "chown", "kill", "pkill", NULL);
	sets.deferred_runners = Set::of("eval", "coproc", "trap", NULL);
	sets.unmodelled_launchers = Set::of("unshare", "nsenter", "watch", "script", NULL);
	sets.awk_bins = Set::of("awk", "gawk", "mawk", "nawk", NULL);
	sets.find_runs = Set::of("-exec", "-execdir", "-ok", "-okdir", NULL);
	sets.find_writes = Set::of("-delete", "-fprint", "-fprint0", "-fprintf", "-fls", NULL);
	sets.shell_builtins = Set::of("cd", ".", "source", "export", "set", "unset", "echo",
					"true", "false", "test", "[", "read", "mapfile",
					"readarray", NULL);
	sets.network_bins = Set::of("curl", "wget", NULL);
	sets.ssh_bins = Set::of("ssh", "scp", "sftp", NULL);
	sets.container_bins = Set::of("docker", "podman", NULL);
	sets.gpu_bins = Set::of("nvidia-smi", NULL);
	sets.git_network_write = Set::of("clone", "fetch", "pull", NULL);
	sets.git_local_write = Set::of("add", "restore", "checkout", "switch", "stash", "clean",
					 NULL);
	sets.git_network_only = Set::of("push", NULL);
	sets.git_commit = Set::of("commit", NULL);
	sets.git_merge = Set::of("merge", NULL);
	sets.redirect_sinks = Set::of("/dev/null", "/dev/stdout", "/dev/stderr", NULL);

	/*
	 * Leaving the declared trees is confirmable in ASK for the same reason
	 * a network call is: it reaches something the user did not hand over.
	 */

	sets.sensitive_capabilities = Set::of(CAP(HOST_READ), CAP(NETWORK), CAP(REMOTE_WRITE),
						CAP(GIT_PUBLISH), CAP(GIT_FETCH_VERIFY), CAP(SSH),
						CAP(GPU), CAP(CONTAINER_RUNTIME), CAP(SECRETS), NULL);
	sets.removers = Set::of("rm", "rmdir", "unlink", NULL);
	sets.beside_cleanup = Set::of("ls", "echo", "true", "false", "test", "[", "pwd", "stat",
					"cat", "head", "tail", "wc", "du", NULL);
	sets.find_valued = Set::of("-name", "-iname", "-path", "-ipath", "-type", "-maxdepth",
				     "-mindepth", NULL);

	/*
	 * A here-document fed to a shell is commands and must still be
	 * scanned; one fed to another interpreter is that program's code.
	 */

	sets.heredoc_shells = Set::of("sh", "bash", "dash", "zsh", "ksh", "mksh", "ash", "eval",
					NULL);
	sets.shell_openers = Set::of("do", "then", "else", "elif", "if", "while", "until", "!",
				       NULL);
	sets.shell_closers = Set::of("done", "fi", NULL);
	sets.stage_keywords = Set::of("do", "then", "else", "elif", "!", "{", NULL);
	sets.separators = Set::of("|", "||", "&&", ";", "&", "(", ")", "<", ">", "<(", ">(",
				    ")<", NULL);
	sets.script_shells = Set::of("bash", "sh", "dash", "ash", "ksh", "mksh", "zsh", NULL);

	/*
	 * What builds or tests: the build tools and test runners the policy
	 * lets write, BitBake, and a project's own build drivers.
	 */

	sets.build_bins = sets.workspace_mutating_bins->copy();
	Set::del(sets.build_bins, "tee");
	sets.build_bins->update(
		      Set::of("gmake", "meson", "scons", "ctest", "bitbake", NULL));

	/* What may run beside a build without taking its authority: what writes no file. */

	sets.beside_a_build = sets.shell_builtins->union_(sets.read_only_bins);
	sets.beside_a_build->update(Set::of("printf", "nproc", "sleep", "wait", "date",
						     "uname", "exit", NULL));

	/* Global options that leave git where it is and reading what it reads. */

	sets.git_plain_options = Set::of(
		"--no-pager", "-P", "-p", "--paginate", "--no-optional-locks",
		"--literal-pathspecs", "--glob-pathspecs", "--noglob-pathspecs",
		"--icase-pathspecs", "--no-replace-objects", "--no-lazy-fetch", "--no-advice",
		NULL);

	/*
	 * What may run beside a git command that writes its records: what runs
	 * no program of the command's choosing and writes no file.
	 */

	sets.beside_git = sets.read_only_bins->copy();
	Set::del(sets.beside_git, "find");
	sets.beside_git->update(
		      Set::of("echo", "printf", "true", "false", "test", "[", "pwd", NULL));
	sets.removal_bins = Set::of("rm", "rmdir", "unlink", "shred", "mv", "rename", NULL);
}

/**
 * @brief Programs that only read: SAFE runs them.
 *
 * The deployment's observers, declared in SPEAR_OBSERVE_COMMANDS, are part of
 * it; the variable is read once, at the first call.
 *
 * @return The program names.
 */

const Set *CommandPolicy::read_only_bins()
{
	return S(read_only_bins);
}

/**
 * @brief git subcommands that only read.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_read_only()
{
	return S(git_read_only);
}

/**
 * @brief Programs that write the workspace: build tools, test runners, tee, cp.
 *
 * @return The program names.
 */

const Set *CommandPolicy::workspace_mutating_bins()
{
	return S(workspace_mutating_bins);
}

/**
 * @brief Programs judged by name: privilege, removal, shells and interpreters.
 *
 * @return The program names.
 */

const Set *CommandPolicy::dangerous_bins()
{
	return S(dangerous_bins);
}

/**
 * @brief Shell builtins, which carry no capability of their own.
 *
 * @return The builtin names.
 */

const Set *CommandPolicy::shell_builtins()
{
	return S(shell_builtins);
}

/**
 * @brief Programs that need the network.
 *
 * @return The program names.
 */

const Set *CommandPolicy::network_bins()
{
	return S(network_bins);
}

/**
 * @brief Programs that open an ssh connection.
 *
 * @return The program names.
 */

const Set *CommandPolicy::ssh_bins()
{
	return S(ssh_bins);
}

/**
 * @brief Container runtimes.
 *
 * @return The program names.
 */

const Set *CommandPolicy::container_bins()
{
	return S(container_bins);
}

/**
 * @brief Programs that query the GPU.
 *
 * @return The program names.
 */

const Set *CommandPolicy::gpu_bins()
{
	return S(gpu_bins);
}

/**
 * @brief git subcommands that read the network and write the workspace.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_network_write()
{
	return S(git_network_write);
}

/**
 * @brief git subcommands that keep their own repository's records as they work.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_local_write()
{
	return S(git_local_write);
}

/**
 * @brief git subcommands that write a remote only.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_network_only()
{
	return S(git_network_only);
}

/**
 * @brief git subcommands that record a commit.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_commit()
{
	return S(git_commit);
}

/**
 * @brief git subcommands that merge.
 *
 * @return The subcommand names.
 */

const Set *CommandPolicy::git_merge()
{
	return S(git_merge);
}

/**
 * @brief Gives the subcommand of a git argv, "" when git_command cannot read it.
 *
 * @param self  Classifier.
 * @param argv  Words of a git command.
 * @return The subcommand.
 */

static const char *git_subcommand(const CommandPolicy *self, const Strv *argv)
{
	const char *subcommand = "";

	if (!self->git_command(argv, &subcommand, NULL))
		return "";

	return subcommand;
}

/**
 * @brief Reads the subcommand of a readable git argv and everything after it.
 *
 * The subcommand is the first word that is not an option; -C takes the word
 * after it. A git argv that git_command cannot read is not one.
 *
 * @param self        Classifier.
 * @param argv        Words of the command.
 * @param subcommand  Receives the subcommand.
 * @param tail        Receives the words after it.
 * @return False when the argv is not such a git command.
 */

static bool git_subcommand_tail(const CommandPolicy *self, const Strv *argv,
				const char **subcommand, Strv **tail)
{
	size_t index = 1;

	if (!argv->len || !sp_streq(argv->items[0], "git") ||
	    !self->git_command(argv, NULL, NULL))
		return false;

	while (index < argv->len && sp_startswith(argv->items[index], "-")) {
		if (sp_streq(argv->items[index], "-C") && index + 1 < argv->len)
			index += 2;
		else if (Set::has(S(git_plain_options), argv->items[index]))
			index += 1;
		else
			return false;
	}

	if (index >= argv->len)
		return false;

	*subcommand = argv->items[index];
	*tail = from(argv, index + 1);

	return true;
}

/**
 * @brief Tells whether an argv publishes the current branch without force.
 *
 * `git push [--dry-run] [-o merge_request.OPTION]... origin
 * HEAD:refs/heads/fix/<name>`, also feature/ and feat/, with GitLab's three
 * fixed merge-request options each at most once in any order. Every other
 * form keeps the generic `git push` treatment.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return True for the one publication allowed.
 */

static bool validated_git_publish_form(const CommandPolicy *self,
				       const Strv *argv)
{
	Strv *tail, *seen = Strv::create();
	const char *subcommand;
	size_t i = 0;

	if (!git_subcommand_tail(self, argv, &subcommand, &tail) || !sp_streq(subcommand, "push"))
		return false;

	/*
	 * The natural form is checked first and stands alone: `origin
	 * <branch>`, optionally `-u origin <branch>`, and nothing else —
	 * not --dry-run, not an option, not another remote or refspec.
	 */

	if (tail->len == 2 && sp_streq(tail->items[0], "origin") &&
	    re_match(GIT_PUBLISH_BRANCH, tail->items[1]))
		return true;

	if (tail->len == 3 && sp_streq(tail->items[0], "-u") &&
	    sp_streq(tail->items[1], "origin") &&
	    re_match(GIT_PUBLISH_BRANCH, tail->items[2]))
		return true;

	/* --dry-run and the options may be interleaved: take them all out. */

	while (i < tail->len &&
	       (sp_streq(tail->items[i], "--dry-run") || sp_streq(tail->items[i], "-o"))) {
		const char *option;

		if (sp_streq(tail->items[i], "--dry-run")) {
			i++;
			continue;
		}

		if (tail->len - i < 2)
			return false;

		option = tail->items[i + 1];

		if (!among(sp_cat("-o ", option, NULL), git_merge_request_options) ||
		    seen->contains(option))
			return false;

		seen->push(option);
		i += 2;
	}

	return tail->len - i == 2 && sp_streq(tail->items[i], "origin") &&
	       re_match(GIT_PUBLISH_REF, tail->items[i + 1]);
}

/**
 * @brief Tells whether an argv is exactly `git fetch origin main`.
 *
 * The one fetch that may verify what origin's main holds after a merge.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return True for that fetch.
 */

static bool validated_git_fetch_form(const CommandPolicy *self,
				     const Strv *argv)
{
	Strv *tail;
	const char *subcommand;

	if (!git_subcommand_tail(self, argv, &subcommand, &tail) || !sp_streq(subcommand, "fetch"))
		return false;

	return tail->len == 2 && sp_streq(tail->items[0], "origin") &&
	       sp_streq(tail->items[1], "main");
}

/**
 * @brief Gives the tail of an allowed commit or merge.
 *
 * Only `commit -m MESSAGE` / `commit --message MESSAGE` with a nonempty
 * message and nothing else, and `merge --ff-only REF` with one plain ref.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return The words after the subcommand; NULL for any other form.
 */

static Strv *noninteractive_git_write_form(const CommandPolicy *self,
						     const Strv *argv)
{
	Strv *tail;
	const char *subcommand;

	if (!git_subcommand_tail(self, argv, &subcommand, &tail))
		return NULL;

	if (sp_streq(subcommand, "commit")) {
		if ((tail->len == 2 || tail->len == 3) &&
		    (sp_streq(tail->items[0], "-m") || sp_streq(tail->items[0], "--message")) &&
		    (tail->len == 2 || !sp_startswith(tail->items[1], "-")) &&
		    *sp_strip(tail->items[tail->len - 1]))
			return tail;

		return NULL;
	}

	if (sp_streq(subcommand, "merge")) {
		if (tail->len == 2 && sp_streq(tail->items[0], "--ff-only") &&
		    !sp_startswith(tail->items[1], "-") && re_match(GIT_SAFE_REF, tail->items[1]) &&
		    !sp_split(tail->items[1], "/")->contains(".."))
			return tail;

		return NULL;
	}

	return NULL;
}

/**
 * @brief Tells whether an argv is one of the narrow commit and merge forms allowed.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return True for such a form.
 */

static bool validated_git_write(const CommandPolicy *self, const Strv *argv)
{
	return noninteractive_git_write_form(self, argv) != NULL;
}

/**
 * @brief The deepest directory of a pattern that the shell will expand.
 *
 * The shell expands the pattern inside the sandbox, so what has to be
 * mounted is the directory holding the matches.
 *
 * @param value  Path, possibly a pattern.
 * @return The path itself when it holds no pattern; else its literal head, "/" at least.
 */

static const char *glob_base(const char *value)
{
	Strv *parts = sp_split(value, "/"), *kept = Strv::create();
	char *joined;
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (strpbrk(parts->items[i], "*?["))
			break;

		kept->push(parts->items[i]);
	}

	if (kept->len == parts->len)
		return value;

	joined = sp_join("/", kept);

	return *joined ? joined : "/";
}

/**
 * @brief Vets one absolute path that no declared root contains.
 *
 * A path that does not exist binds nothing and is not refused: the command
 * reports the missing file itself. The path is bound where the command spells
 * it, and both that spelling and what it resolves to are vetted, so a symlink
 * is no way round the checks.
 *
 * @param value    Absolute path, possibly a pattern the shell expands.
 * @param refusal  Receives why the path may not be read, or "".
 * @return The path to bind read-only; NULL when nothing is bound.
 */

const char *CommandPolicy::outside_read_target(const char *value, const char **refusal) const
{
	const char *literal = sp_path_normpath(glob_base(value));
	const char *resolved = sp_path_resolve(literal, false);
	SandboxSpec *spec;
	const char *mounts[10];
	const char *spellings[2];
	struct stat st;
	size_t count = 0;
	int i, j;

	*refusal = "";

	if (!resolved) {
		sp_err_clear();
		*refusal = "path cannot be resolved";

		return NULL;
	}

	spellings[0] = literal;
	spellings[1] = resolved;

	for (i = 0; i < 2; i++) {
		bool scratch;

		if (re_search(SECRET_PATHS, spellings[i]) ||
		    CommandPolicy::holds_credentials(spellings[i])) {
			*refusal = sp_fmt("%s holds credentials and is never read.", literal);

			return NULL;
		}

		scratch = session_scratch_foreign(spellings[i]);

		if (sp_err())
			return NULL;

		scratch = scratch || session_scratch_contains(spellings[i]);

		if (sp_err())
			return NULL;

		if (scratch) {
			*refusal = sp_fmt("%s is where sessions keep their /tmp: this session's own "
					  "is /tmp, and no other is read.", literal);

			return NULL;
		}
	}

	spec = SandboxSpec::create();

	for (i = 0; fixed_sandbox_mount_points[i]; i++)
		mounts[count++] = fixed_sandbox_mount_points[i];

	mounts[count++] = spec->home;
	mounts[count++] = spec->tmpdir;
	mounts[count++] = spec->workspace_mount;

	for (i = 0; i < (int)count; i++) {
		for (j = 0; j < 2; j++) {
			char *prefix = sp_cat(sp_rstrip_chars(spellings[j], "/"), "/", NULL);

			if (sp_streq(spellings[j], mounts[i]) || sp_startswith(mounts[i], prefix)) {
				*refusal = sp_fmt("%s contains the sandbox's own mounts and cannot be "
						  "exposed — name a subdirectory.", literal);

				return NULL;
			}
		}
	}

	/*
	 * A path the user may not even stat is refused with the reason, rather
	 * than failing the whole classification.
	 */

	if (stat(literal, &st) != 0) {
		int err = errno;

		if (err == ENOENT || err == ENOTDIR || err == EBADF || err == ELOOP)
			return NULL;

		*refusal = sp_fmt("%s cannot be read here (%s).", literal, strerror(err));

		return NULL;
	}

	return literal;
}

/**
 * @brief Splits path operands into outside reads to bind, and a first refusal.
 *
 * @param self      Classifier.
 * @param operands  Words that may name paths.
 * @param refusal   Receives the first refusal, or "".
 * @return The paths to bind; empty when something is refused.
 */

static Strv *outside_reads(const CommandPolicy *self,
				     const Strv *operands, const char **refusal)
{
	Strv *binds = Strv::create();
	size_t i;

	*refusal = "";

	for (i = 0; i < operands->len; i++) {
		const char *operand = operands->items[i], *target, *denied;

		if (!sp_startswith(operand, "/") || self->inside_sandbox(operand))
			continue;

		target = self->outside_read_target(operand, &denied);

		if (sp_err())
			return Strv::create();

		if (*denied) {
			*refusal = denied;

			return Strv::create();
		}

		/*
		 * `/root/../elsewhere` can land back inside a declared tree; that
		 * is an ordinary workspace path and must not be re-bound read-only.
		 */

		if (target && !binds->contains(target) &&
		    !self->inside_sandbox(target))
			binds->push(target);
	}

	return binds;
}

/**
 * @brief Tells whether a path lies under a workspace mount, primary or secondary.
 *
 * The /workspace literals, /dev, /proc and the session's own /tmp count as
 * inside. A path with a ".." component never does.
 *
 * @param value  Path as the command names it.
 * @return True when the path is provably inside the sandbox's own trees.
 */

bool CommandPolicy::inside_sandbox(const char *value) const
{
	const char *tmpdir;
	size_t i;

	/* /workspace/../etc is not a workspace path. */

	if (sp_split(value, "/")->contains(".."))
		return false;

	if (sp_streq(value, "/workspace") || sp_startswith(value, "/workspace/") ||
	    sp_startswith(value, "/workspaces/"))
		return true;

	/*
	 * /dev and /proc are the sandbox's own: a host /dev/null bound over its
	 * device node cannot be opened in the user namespace.
	 */

	if (sp_startswith(value, "/dev/") || sp_startswith(value, "/proc/"))
		return true;

	tmpdir = sp_rstrip_chars(SandboxSpec::create()->tmpdir, "/");

	if (sp_streq(value, tmpdir) || sp_startswith(value, sp_cat(tmpdir, "/", NULL)))
		return true;

	for (i = 0; i < this->mount_roots->len; i++) {
		const char *mount = this->mount_roots->items[i];

		if (sp_streq(value, mount) ||
		    sp_startswith(value, sp_cat(sp_rstrip_chars(mount, "/"), "/", NULL)))
			return true;
	}

	return false;
}

/**
 * @brief Capabilities ASK confirms even for a read-only command.
 *
 * @return The capability values.
 */

const Set *CommandPolicy::sensitive_capabilities()
{
	return S(sensitive_capabilities);
}

/**
 * @brief Creates a classifier bound to no workspace.
 *
 * @param capability_policy  Per-mode capability boundary; NULL for the default one.
 * @param mount_roots        Paths the sandbox exposes the workspace at; NULL for none.
 *                           The list is copied.
 * @return The classifier.
 */

CommandPolicy *CommandPolicy::create(const CapabilityPolicy *capability_policy,
					     const Strv *mount_roots)
{
	CommandPolicy *self = SP_NEW(CommandPolicy);

	self->capability_policy = capability_policy ? capability_policy
						    : tool_primitives_default_capability_policy();
	self->mount_roots = mount_roots ? mount_roots->copy() : Strv::create();
	self->workspace = NULL;

	return self;
}

/**
 * @brief Teaches the classifier where a workspace's trees are mounted.
 *
 * Called on every project switch: the acceptable absolute paths change with
 * the workspace.
 *
 * @param workspace  Workspace now open; NULL forgets the previous one.
 */

void CommandPolicy::bind_workspace(Workspace *workspace)
{
	Set *values = Set::create();
	const char *mount, *key;
	Map *mounts;
	void *value;

	if (!workspace) {
		this->mount_roots = Strv::create();
		this->workspace = NULL;

		return;
	}

	this->workspace = workspace;
	mount = Workspace::effective_mount_root(workspace->root, NULL);

	if (!mount)
		return;

	mounts = workspace->mount_map(mount,
				     !sp_streq(mount, SandboxSpec::create()->workspace_mount));

	if (!mounts)
		return;

	SP_MAP_FOREACH(mounts, key, value) {
		(void)key;
		Set::add(values, static_cast<const char*>(value));
	}

	this->mount_roots = values->sorted();
}

/**
 * @brief Names the trees a refused path could have been in.
 *
 * @return The workspace's own hint; before a workspace is bound, the first
 *         mount roots, or "" when there is none.
 */

const char *CommandPolicy::boundary_hint() const
{
	if (this->workspace)
		return this->workspace->boundary_hint(true);

	if (!this->mount_roots->len)
		return "";

	return sp_fmt(" Writable trees: %s.", sp_join(", ", Strv::slice(this->mount_roots, 0, 3)));
}

/**
 * @brief Names what would grant the missing capabilities, or says that nothing will.
 *
 * @param missing  Capability values the current mode does not grant.
 * @param mode     Current mode.
 * @return The hint, starting with a space, to append to a refusal.
 */

char *CommandPolicy::capability_hint(const Set *missing, enum execution_mode mode) const
{
	static const enum execution_mode candidates[] = {
		EXECUTION_MODE_ASK, EXECUTION_MODE_AUTO, EXECUTION_MODE_SAFE,
	};
	Strv *flags = Strv::create();
	char *hint;
	size_t i;

	for (i = 0; i < 3; i++) {
		if (candidates[i] != mode &&
		    missing->issubset(
				    this->available_capabilities(candidates[i])))
			flags->push(sp_cat("--", execution_mode_str(candidates[i]), NULL));
	}

	/*
	 * Nothing to point at: this is what `--no-network` looks like from
	 * here, and the web tools are gone in that session too.
	 */

	if (!flags->len)
		return sp_strdup(" No mode grants that combination here; say so rather than "
				 "trying another spelling of the same command.");

	hint = sp_fmt(" Granted in %s mode, which is the user's call at launch — say what you "
		      "need it for instead of retrying.", sp_join(" or ", flags));

	if (Set::has(missing, CAP(NETWORK)))
		hint = sp_cat(hint, " To READ a web page or a document, use the fetch_url tool "
			      "instead: it is a native tool, needs no shell capability, and works "
			      "in every mode.", NULL);

	return hint;
}

/**
 * @brief Builds an assessment from all its fields.
 *
 * @param command          Command as judged.
 * @param argv             Its words; NULL for none.
 * @param classification   What it is.
 * @param reason           Why it is refused, or how it was read.
 * @param capabilities     Capability values it needs; NULL for none.
 * @param host_read_paths  Outside paths to expose; NULL for none.
 * @return The assessment.
 */

static CommandAssessment *assessment(const char *command, const Strv *argv,
					     enum command_classification classification,
					     const char *reason, const Set *capabilities,
					     const Strv *host_read_paths)
{
	CommandAssessment *made = CommandAssessment::create(command, argv, classification);

	made->reason = reason ? reason : "";

	if (capabilities)
		made->required_capabilities = capabilities->copy();

	if (host_read_paths)
		made->host_read_paths = host_read_paths->copy();

	return made;
}

static Strv *program_reads(const CommandPolicy *self,
				     const Strv *argv);

/**
 * @brief The arguments that name files, for the escape check.
 *
 * Everything after the program is a path for most commands. sed is the
 * exception: its script is an argument too, and an address like
 * `/BEGIN/,/END/p` starts with a slash while naming no file at all.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return The path operands.
 */

static Strv *path_operands(const CommandPolicy *self,
				     const Strv *argv)
{
	Strv *operands;
	bool script_seen = false, expect_script = false;
	size_t i;

	if (!sp_streq(sp_path_name(argv->items[0]), "sed")) {
		operands = program_reads(self, argv);
		operands->extend(from(argv, 1));

		return operands;
	}

	operands = Strv::create();

	for (i = 1; i < argv->len; i++) {
		const char *arg = argv->items[i];

		if (expect_script) {
			expect_script = false;
			continue;
		}

		if (sp_streq(arg, "-e") || sp_streq(arg, "--expression")) {
			expect_script = script_seen = true;
			continue;
		}

		if (sp_startswith(arg, "--expression=")) {
			script_seen = true;
			continue;
		}

		/* -f takes a script file, which is a path: the next operand is checked. */

		if (sp_streq(arg, "-f") || sp_streq(arg, "--file")) {
			script_seen = true;
			continue;
		}

		if (sp_startswith(arg, "-") && !sp_streq(arg, "-"))
			continue;

		if (!script_seen) {
			script_seen = true;
			continue;
		}

		operands->push(arg);
	}

	return operands;
}

static bool curl_remote_write(const Strv *argv);
static bool is_module_test_run(const Strv *argv);

/**
 * @brief The capabilities one simple command needs, from the allowlists.
 *
 * @param self                 Classifier.
 * @param argv                 Words of the command.
 * @param stdin_from_pipeline  The command reads a pipe.
 * @return The capability values; empty for an unknown program.
 */

static Set *simple_capabilities(const CommandPolicy *self,
					  const Strv *argv, bool stdin_from_pipeline)
{
	const char *binary;

	if (!argv->len)
		return Set::create();

	binary = sp_path_name(argv->items[0]);

	/* A test suite reads the tree and writes what it builds and caches inside it. */

	if (is_module_test_run(argv))
		return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);

	/* wget writes its downloaded payload to the cwd by default. */

	if (sp_streq(binary, "wget"))
		return Set::of(CAP(NETWORK), CAP(WORKSPACE_WRITE), NULL);

	if (sp_streq(binary, "curl")) {
		static const char *const output_flags[] = { "-o", "--output", "-O", "--remote-name",
							    NULL };
		Set *capabilities = Set::of(CAP(NETWORK), NULL);
		bool writes_output = false;
		size_t i;

		for (i = 1; i < argv->len; i++) {
			if (among(argv->items[i], output_flags) ||
			    sp_startswith(argv->items[i], "--output="))
				writes_output = true;
		}

		if (writes_output)
			Set::add(capabilities, CAP(WORKSPACE_WRITE));

		if (curl_remote_write(argv))
			Set::add(capabilities, CAP(REMOTE_WRITE));

		return capabilities;
	}

	if (Set::has(S(network_bins), binary))
		return Set::of(CAP(NETWORK), NULL);

	if (sp_streq(binary, "scp")) {
		Strv *operands = Strv::create();
		size_t i;

		for (i = 1; i < argv->len; i++) {
			if (!sp_startswith(argv->items[i], "-"))
				operands->push(argv->items[i]);
		}

		/*
		 * Only the unambiguous common forms; options with operands or
		 * several remote endpoints fall back to the conservative result.
		 */

		if (operands->len >= 2) {
			const char *destination = operands->items[operands->len - 1];
			bool source_is_remote = false, destination_is_remote;
			Set *capabilities = Set::of(CAP(SSH), CAP(NETWORK), NULL);

			for (i = 0; i + 1 < operands->len; i++) {
				if (strchr(operands->items[i], ':'))
					source_is_remote = true;
			}

			destination_is_remote = strchr(destination, ':') != NULL;

			if (destination_is_remote && !source_is_remote) {
				Set::add(capabilities, CAP(FILESYSTEM_READ));
				Set::add(capabilities, CAP(REMOTE_WRITE));

				return capabilities;
			}

			if (source_is_remote && !destination_is_remote) {
				Set::add(capabilities, CAP(WORKSPACE_WRITE));

				return capabilities;
			}
		}

		return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), CAP(SSH), CAP(NETWORK),
				 CAP(REMOTE_WRITE), NULL);
	}

	if (Set::has(S(ssh_bins), binary))
		return Set::of(CAP(SSH), CAP(NETWORK), CAP(REMOTE_WRITE), NULL);

	if (Set::has(S(container_bins), binary))
		return Set::of(CAP(CONTAINER_RUNTIME), NULL);

	if (Set::has(S(gpu_bins), binary))
		return Set::of(CAP(GPU), NULL);

	if (Set::has(S(workspace_mutating_bins), binary))
		return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);

	if (sp_streq(binary, "git")) {
		const char *subcommand = git_subcommand(self, argv);

		/*
		 * Only the narrow commit and merge get the write granted for their
		 * own form; any other form keeps the conservative fallback below.
		 */

		if ((Set::has(S(git_commit), subcommand) || Set::has(S(git_merge), subcommand)) &&
		    validated_git_write(self, argv))
			return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);

		if (Set::has(S(git_local_write), subcommand))
			return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);

		if (Set::has(S(git_network_write), subcommand)) {
			/* The one verification fetch gets git:fetch-verify, not remote:write. */

			if (validated_git_fetch_form(self, argv))
				return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE),
						 CAP(NETWORK), CAP(GIT_FETCH_VERIFY), NULL);

			return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), CAP(NETWORK),
					 NULL);
		}

		if (Set::has(S(git_network_only), subcommand)) {
			/* The one publication allowed gets git:publish, not remote:write. */

			if (validated_git_publish_form(self, argv))
				return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE),
						 CAP(NETWORK), CAP(GIT_PUBLISH), NULL);

			return Set::of(CAP(FILESYSTEM_READ), CAP(NETWORK), CAP(REMOTE_WRITE), NULL);
		}

		if (Set::has(S(git_read_only), subcommand))
			return Set::of(CAP(FILESYSTEM_READ), NULL);

		/* Anything else changes the index, the history or the tree. */

		return Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);
	}

	if (Set::has(S(read_only_bins), binary)) {
		static const char *const filters[] = { "cat", "head", "tail", "wc", "sort", "uniq",
						       "cut", NULL };

		/* A bare filter in a pipeline consumes stdin rather than opening a path. */

		if (stdin_from_pipeline && argv->len == 1 && among(binary, filters))
			return Set::create();

		return Set::of(CAP(FILESYSTEM_READ), NULL);
	}

	return Set::create();
}

/**
 * @brief Recognizes common explicit curl request bodies and methods, not all syntax.
 *
 * @param argv  Words of a curl command.
 * @return True when the request writes to the remote.
 */

static bool curl_remote_write(const Strv *argv)
{
	static const char *const mutating_methods[] = { "POST", "PUT", "PATCH", "DELETE", NULL };
	static const char *const body_flags[] = { "-d", "--data", "--data-raw", "--data-binary",
						  "-F", "--form", NULL };
	size_t index;

	for (index = 1; index < argv->len; index++) {
		const char *arg = argv->items[index];

		if (among(arg, body_flags) || sp_startswith(arg, "--data=") ||
		    sp_startswith(arg, "--data-raw=") || sp_startswith(arg, "--data-binary=") ||
		    sp_startswith(arg, "--form="))
			return true;

		if (sp_startswith(arg, "-d") && !sp_streq(arg, "-d"))
			return true;

		if (sp_startswith(arg, "-F") && !sp_streq(arg, "-F"))
			return true;

		if ((sp_streq(arg, "-X") || sp_streq(arg, "--request")) && index + 1 < argv->len &&
		    among(sp_upper(argv->items[index + 1]), mutating_methods))
			return true;

		if (sp_startswith(arg, "-X") && among(sp_upper(arg + 2), mutating_methods))
			return true;

		if (sp_startswith(arg, "--request=") &&
		    among(sp_upper(strchr(arg, '=') + 1), mutating_methods))
			return true;
	}

	return false;
}

/**
 * @brief Tells an interpreter's `-m pytest` or `-m unittest` test run from anything else.
 *
 * Interpreter options are not parsed: -m must be the first argument.
 *
 * @param argv  Words of the command.
 * @return True for such a test run.
 */

static bool is_module_test_run(const Strv *argv)
{
	if (!argv->len || strchr(argv->items[0], '/') || !Set::has(S(interpreter_bins), argv->items[0]))
		return false;

	return argv->len > 2 && sp_streq(argv->items[1], "-m") &&
	       Set::has(S(interpreter_test_modules), argv->items[2]);
}

static bool runs_code(const char *binary);
static bool sandbox_runs_code(const char *binary);

/**
 * @brief Tells whether the allowlists say what a program does.
 *
 * Asked instead of testing for an empty capability set, which is also the
 * honest answer for a bare filter consuming stdin.
 *
 * @param binary  Program name.
 * @return True for a known program.
 */

static bool is_known_binary(const char *binary)
{
	return Set::has(S(read_only_bins), binary) ||
	       Set::has(S(workspace_mutating_bins), binary) ||
	       Set::has(S(network_bins), binary) || Set::has(S(ssh_bins), binary) ||
	       Set::has(S(container_bins), binary) || Set::has(S(gpu_bins), binary) ||
	       runs_code(binary) || Set::has(S(shell_builtins), binary) ||
	       sp_streq(binary, "git");
}

/**
 * @brief Tells a program refused as what it runs: a privileged or removing one.
 *
 * @param binary  Program name.
 * @return True for such a program.
 */

static bool runs_code(const char *binary)
{
	return Set::has(S(dangerous_bins), binary) && !sandbox_runs_code(binary);
}

/**
 * @brief Tells an interpreter or shell: it runs inside the sandbox like `make`.
 *
 * @param binary  Program name.
 * @return True for such a program.
 */

static bool sandbox_runs_code(const char *binary)
{
	return Set::has(S(code_runners), binary) || re_full(VERSIONED_INTERPRETER, binary);
}

/**
 * @brief What a program named by an outside path needs to be seen.
 *
 * Its virtual environment, or the program alone, is exposed read-only.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return The paths; empty for a program inside the sandbox or named by name.
 */

static Strv *program_reads(const CommandPolicy *self,
				     const Strv *argv)
{
	const char *program = argv->len ? argv->items[0] : "";
	Strv *parents;
	size_t i;

	if (!sp_startswith(program, "/") || self->inside_sandbox(program))
		return Strv::create();

	parents = sp_path_parents(program);

	for (i = 0; i < parents->len; i++) {
		if (sp_fs_is_file(sp_path_join(parents->items[i], "pyvenv.cfg", NULL)))
			return Strv::of(parents->items[i], NULL);
	}

	return Strv::of(program, NULL);
}

/**
 * @brief Tells `bash -n script`: the shell reads the script and runs none of it.
 *
 * @param argv  Words of the command.
 * @return True for such a syntax check.
 */

static bool syntax_check(const Strv *argv)
{
	size_t options = 0, operands = 0, i;
	bool all_inert = true, any_n = false;

	for (i = 1; i < argv->len; i++) {
		if (sp_startswith(argv->items[i], "-")) {
			options++;

			if (!re_full("-[eunx]+", argv->items[i]))
				all_inert = false;

			if (strchr(argv->items[i], 'n'))
				any_n = true;
		} else {
			operands++;
		}
	}

	return Set::has(S(script_shells), sp_path_name(argv->items[0])) && operands == 1 &&
	       sp_startswith(argv->items[1], "-") && options == argv->len - 2 && all_inert &&
	       any_n;
}

/**
 * @brief Tells an ordinary cp from one with explicit unlink or backup options.
 *
 * GNU getopt accepts abbreviated long options, so those are checked too. A
 * word after -- is never an option.
 *
 * @param argv  Words of a cp command.
 * @return The refusal, or "".
 */

static const char *copy_refusal(const Strv *argv)
{
	static const char *const destructive[] = { "--remove-destination", "--force", "--backup",
						   NULL };
	static const char *const valued[] = { "-t", "--target-directory", "-S", "--suffix", NULL };
	static const char *const refusal =
		"cp: explicit removal/backup options are not permitted; use an ordinary copy.";
	bool skip_value = false;
	size_t i, j;

	for (i = 1; i < argv->len; i++) {
		const char *arg = argv->items[i];

		if (skip_value) {
			skip_value = false;
			continue;
		}

		if (sp_streq(arg, "--"))
			break;

		if (among(arg, valued)) {
			skip_value = true;
			continue;
		}

		if (sp_startswith(arg, "--")) {
			const char *eq = strchr(arg, '=');
			char *name = eq ? sp_strndup(arg, (size_t)(eq - arg)) : sp_strdup(arg);

			for (j = 0; strlen(name) > 2 && destructive[j]; j++) {
				if (sp_startswith(destructive[j], name))
					return refusal;
			}
		} else if (sp_startswith(arg, "-") && !sp_streq(arg, "-")) {
			/* -t and -S take the rest of their word as a value. */

			for (j = 1; arg[j]; j++) {
				if (arg[j] == 't' || arg[j] == 'S')
					break;

				if (arg[j] == 'f' || arg[j] == 'b')
					return refusal;
			}
		}
	}

	return "";
}

/**
 * @brief Says why one stage may not run whatever wraps it.
 *
 * Privilege, deletion, and a command handed over where it cannot be read.
 * The same answer for a command alone and inside a script.
 *
 * @param self   Classifier.
 * @param argv   Words of the stage.
 * @param depth  Nesting already unwrapped.
 * @return The refusal, or "".
 */

static const char *stage_danger(const CommandPolicy *self, const Strv *argv,
				int64_t depth)
{
	const char *binary = sp_path_name(argv->items[0]);
	bool hit = false;
	size_t i, j;

	if (syntax_check(argv))
		return "";

	if (sp_streq(binary, "cp")) {
		const char *refusal = copy_refusal(argv);

		if (*refusal)
			return refusal;
	}

	if (Set::has(S(deferred_runners), binary))
		return sp_fmt(DEFERRED_HINT_FMT, binary);

	if (Set::has(S(unmodelled_launchers), binary))
		return sp_fmt("run the command itself: '%s' runs it under conditions this does not "
			      "model, so it is refused", binary);

	/* mapfile's -C names a callback run every -c lines; the rest of it only reads. */

	if (sp_streq(binary, "mapfile") || sp_streq(binary, "readarray")) {
		for (i = 1; i < argv->len; i++) {
			if (re_match("-[^-]*C", argv->items[i]))
				return sp_fmt("read the lines with '%s' alone and run the command as "
					      "its own stage: -C runs a callback this cannot read",
					      binary);
		}
	}

	/* With expand_aliases, an alias is a command named by another word. */

	if (sp_streq(binary, "shopt")) {
		Strv *args = from(argv, 1);

		if (args->contains("expand_aliases") && !args->contains("-u"))
			return "write the command itself instead of an alias: expanded aliases run "
			       "bodies this cannot read";
	}

	if (sp_streq(binary, "tar")) {
		for (i = 1; i < argv->len && !hit; i++) {
			const char *arg = argv->items[i];

			hit = re_match(TAR_RUNS, arg) ||
			      (re_match("-[^-]", arg) && re_search("[IF]", arg)) ||
			      (i == 1 && !sp_startswith(arg, "-") && re_search("[IF]", arg));
		}

		if (hit)
			return "decompress with tar's own -z, -j or -J and run any other command as "
			       "its own stage: this option makes tar run a program this cannot read";
	}

	/*
	 * A program file is to awk what a script file is to bash: what it runs
	 * is not in the command.
	 */

	if (Set::has(S(awk_bins), binary)) {
		static const char *const file_options[] = { "-f", "--file", "-E", "--exec", "-i",
							    "--include", NULL };

		for (i = 1; i < argv->len; i++) {
			const char *arg = argv->items[i];

			if (among(arg, file_options) || re_match("--(?:file|exec|include)=", arg) ||
			    re_match("-[fEi].", arg))
				return "pass the awk program inline (awk '...'), where it is read: a "
				       "program file runs what this cannot read";
		}
	}

	if (Set::has(S(dangerous_bins), binary) && !sandbox_runs_code(binary))
		return sp_fmt("'%s' is not allowlisted, so the pipeline that contains it cannot run.",
			      argv->items[0]);

	if (Set::has(S(awk_bins), binary)) {
		for (i = 1; i < argv->len; i++) {
			if (re_search(AWK_RUNS, argv->items[i]))
				return "an awk program that starts a command runs what this cannot "
				       "read.";
		}
	}

	if (sp_streq(binary, "find")) {
		for (i = 1; i < argv->len; i++) {
			if (Set::has(S(find_writes), argv->items[i]))
				return "mutating find action";
		}

		for (i = 0; i < argv->len; i++) {
			Strv *inner;
			const char *found;

			if (!Set::has(S(find_runs), argv->items[i]))
				continue;

			inner = Strv::create();

			for (j = i + 1; j < argv->len; j++) {
				if (sp_streq(argv->items[j], ";") || sp_streq(argv->items[j], "+"))
					break;

				if (!sp_streq(argv->items[j], "{}"))
					inner->push(argv->items[j]);
			}

			if (!inner->len)
				return sp_fmt("find %s without a command", argv->items[i]);

			if (depth >= MAX_UNWRAP)
				return "commands nested this deep cannot be read.";

			found = stage_danger(self, inner, depth + 1);

			if (*found)
				return found;
		}
	}

	return "";
}

static Strv *find_removal(const Strv *argv);

/**
 * @brief Makes one step of a cleanup plan.
 *
 * @param kind       "cd" or "remove".
 * @param words      The directory, or the objects.
 * @param recursive  The objects are removed in full.
 * @return The step.
 */

static struct command_policy_cleanup_step *cleanup_step(const char *kind, Strv *words,
							bool recursive)
{
	struct command_policy_cleanup_step *step = SP_NEW(struct command_policy_cleanup_step);

	step->kind = kind;
	step->words = words;
	step->recursive = recursive;

	return step;
}

/*
 * Session cleanup: a command that only removes named objects may run when
 * every one of them was created in this session. The shape is read here,
 * the objects are judged where the command's directory is known.
 */

/**
 * @brief Reads a command that only removes named objects.
 *
 * Anything that cannot be read literally (a variable, a glob, a substitution,
 * another program) makes the command not such a command.
 *
 * @param command  Command as written; NULL reads as "".
 * @return The steps, as struct command_policy_cleanup_step, with at least one
 *         "remove"; NULL for any other command.
 */

Vec *CommandPolicy::cleanup_plan(const char *command) const
{
	Vec *plan = Vec::create(), *argvs;
	bool removes = false;
	size_t i, j;

	command = Re::sub_p("(?:^|\\s)\\d*(?:>>?\\s*/dev/null|>&\\d)(?=\\s|$|[;&|])", 0, " ",
			      command ? command : "", 0);

	if (!*sp_strip(command) || re_search("[$`<>]", command))
		return NULL;

	argvs = this->stage_argvs(command, 0);

	for (i = 0; i < argvs->len; i++) {
		Strv *argv = static_cast<Strv*>(argvs->items[i]);
		const char *name = argv->items[0];

		if (sp_streq(name, "cd") && argv->len == 2 && !re_search(UNREAD, argv->items[1])) {
			plan->push(cleanup_step("cd", Strv::of(argv->items[1], NULL), false));
		} else if (Set::has(S(removers), name)) {
			Strv *operands = Strv::create();
			bool recursive = false;

			for (j = 1; j < argv->len; j++) {
				const char *arg = argv->items[j];

				if (sp_startswith(arg, "-") && !sp_streq(arg, "--")) {
					if (!re_full(REMOVE_OPTION, arg))
						return NULL;

					if (re_search("[rR]|recursive", arg))
						recursive = true;
				} else if (!sp_startswith(arg, "-")) {
					if (re_search(UNREAD, arg))
						return NULL;

					operands->push(arg);
				}
			}

			if (!operands->len)
				return NULL;

			plan->push(cleanup_step("remove", operands, recursive));
		} else if (sp_streq(name, "find")) {
			Strv *found = find_removal(argv);

			if (!found)
				return NULL;

			if (found->len)
				plan->push(cleanup_step("remove", found, true));
		} else if (!Set::has(S(beside_cleanup), name)) {
			return NULL;
		}
	}

	for (i = 0; i < plan->len; i++) {
		struct command_policy_cleanup_step *step = static_cast<struct command_policy_cleanup_step*>(plan->items[i]);

		if (sp_streq(step->kind, "remove"))
			removes = true;
	}

	return removes ? plan : NULL;
}

/**
 * @brief find's start points when it deletes.
 *
 * @param argv  Words of a find command.
 * @return The start points when it deletes, an empty list when it only
 *         lists, NULL when its expression is not one read here.
 */

static Strv *find_removal(const Strv *argv)
{
	Strv *starts, *expression;
	bool removes = false;
	size_t index = 1, e = 0, i;

	while (index < argv->len && !sp_startswith(argv->items[index], "-") &&
	       !sp_startswith(argv->items[index], "(") && !sp_startswith(argv->items[index], "!"))
		index++;

	starts = Strv::slice(argv, 1, (int64_t)index);
	expression = from(argv, index);

	for (i = 0; i < starts->len; i++) {
		if (re_search(UNREAD, starts->items[i]))
			return NULL;
	}

	while (e < expression->len) {
		const char *word = expression->items[e++];

		if (Set::has(S(find_valued), word) && e < expression->len) {
			e++;
		} else if (sp_streq(word, "-delete")) {
			removes = true;
		} else if (sp_streq(word, "-print") || sp_streq(word, "-depth") ||
			   sp_streq(word, "-xdev")) {
			continue;
		} else if (sp_streq(word, "-exec") && e < expression->len &&
			   Set::has(S(removers), expression->items[e])) {
			size_t first = e;

			while (e < expression->len && !sp_streq(expression->items[e], ";") &&
			       !sp_streq(expression->items[e], "+"))
				e++;

			if (e >= expression->len)
				return NULL;

			for (i = first + 1; i < e; i++) {
				if (!re_full(REMOVE_OPTION, expression->items[i]) &&
				    !sp_streq(expression->items[i], "{}"))
					return NULL;
			}

			e++;
			removes = true;
		} else {
			return NULL;
		}
	}

	if (removes && !starts->len)
		return NULL;

	return removes ? starts : Strv::create();
}

/**
 * @brief Classifies a network, ssh, container or GPU command.
 *
 * @param self  Classifier.
 * @param argv  Words of the command.
 * @return WORKSPACE_MUTATING when it downloads into the tree, else READ_ONLY.
 */

static enum command_classification sensitive_classification(const CommandPolicy *self,
							    const Strv *argv)
{
	const char *binary = sp_path_name(argv->items[0]);

	if (sp_streq(binary, "wget"))
		return COMMAND_CLASSIFICATION_WORKSPACE_MUTATING;

	if ((sp_streq(binary, "curl") || sp_streq(binary, "scp")) &&
	    Set::has(simple_capabilities(self, argv, false), CAP(WORKSPACE_WRITE)))
		return COMMAND_CLASSIFICATION_WORKSPACE_MUTATING;

	return COMMAND_CLASSIFICATION_READ_ONLY;
}

static Strv *redirect_targets(const char *command);

/**
 * @brief Tells whether a redirection actually creates or extends a file.
 *
 * Sinks and descriptor duplications write nothing. A destination held in a
 * variable with no literal value earns no write: the tree stays read-only
 * and the write fails there.
 *
 * @param command  Command as written.
 * @return True when a redirection writes a file.
 */

static bool writes_via_redirection(const char *command)
{
	Strv *targets = redirect_targets(command);
	size_t i;

	for (i = 0; i < targets->len; i++) {
		if (!sp_startswith(targets->items[i], "$"))
			return true;
	}

	return false;
}

/**
 * @brief The literal values a command assigns its variables, the last one winning.
 *
 * @param command  Command as written.
 * @return Map of variable name to value (const char *).
 */

static Map *literal_values(const char *command)
{
	Vec *matches = Re::finditer(Re::compile(LITERAL_ASSIGNMENT, 0), command);
	Map *values = Map::create();
	size_t i, g;

	for (i = 0; matches && i < matches->len; i++) {
		const Match *m = static_cast<const Match*>(matches->items[i]);

		for (g = 2; g <= 4; g++) {
			if (Match::group(m, g)) {
				values->set(Match::group(m, 1), (void *)Match::group(m, g));
				break;
			}
		}
	}

	return values;
}

/**
 * @brief The program `$NAME` names when the command assigns NAME a literal value.
 *
 * @param word     Program word.
 * @param command  Command as written.
 * @return The program, or "".
 */

static const char *literal_program(const char *word, const char *command)
{
	Match *variable = Re::fullmatch_p("\\$(?:\\{(\\w+)\\}|(\\w+))", 0, word);
	const char *name, *value;

	if (!variable)
		return "";

	name = Match::group(variable, 1) ? Match::group(variable, 1)
					   : Match::group(variable, 2);
	value = static_cast<const char*>(literal_values(command)->get(name));

	return value ? value : "";
}

/**
 * @brief The files the redirections of a command write, sinks set aside.
 *
 * A variable destination is its literal value; one with no literal value is
 * returned as written, starting with `$`.
 *
 * @param command  Command as written.
 * @return The targets in order.
 */

static Strv *redirect_targets(const char *command)
{
	Map *values = literal_values(command);
	Vec *matches = Re::finditer(Re::compile(REDIRECTION, 0), mask_quoted(command));
	Strv *found = Strv::create();
	size_t i, length = strlen(command);

	for (i = 0; matches && i < matches->len; i++) {
		const Match *m = static_cast<const Match*>(matches->items[i]);
		const char *duplicate = Match::group(m, 1);
		size_t start = (size_t)Match::start(m, 2), end = (size_t)Match::end(m, 2);
		Match *variable;
		char *target;

		if (start < length && (command[start] == '\'' || command[start] == '"')) {
			const char *close = strchr(command + start + 1, command[start]);

			end = close ? (size_t)(close - command) + 1 : length;
		}

		target = sp_strip_chars(sp_strndup(command + start, end - start), "'\"");

		if (*duplicate && re_full("\\d+|-", target))
			continue;

		/*
		 * An empty value leaves the destination unknown: bash refuses the
		 * redirection as ambiguous and writes nothing.
		 */

		variable = Re::match_p("\\$(?:\\{(\\w+)\\}|(\\w+))", 0, target);

		if (variable) {
			const char *name = Match::group(variable, 1) ? Match::group(variable, 1)
								       : Match::group(variable, 2);
			const char *value = static_cast<const char*>(values->get(name));

			if (value && *value)
				target = sp_cat(value, target + Match::end(variable, 0), NULL);
		}

		if (!Set::has(S(redirect_sinks), target))
			found->push(target);
	}

	return found;
}

static bool feeds_a_shell(const char *line);

/**
 * @brief Drops here-document bodies before any stage or path analysis.
 *
 * A body is input data, not arguments. One fed to a shell is kept, because
 * there it is commands; a dropped body takes its closing delimiter with it.
 *
 * @param command  Command as written.
 * @return The command without the dropped bodies.
 */

char *CommandPolicy::strip_heredoc_bodies(const char *command)
{
	Strv *lines = sp_split(command, "\n"), *kept = Strv::create();
	size_t index = 0;

	while (index < lines->len) {
		const char *line = lines->items[index];
		Vec *matches;
		size_t i;

		kept->push(line);
		index++;
		matches = Re::finditer(Re::compile(HEREDOC_RE, 0), line);

		if (!matches || !matches->len || feeds_a_shell(line))
			continue;

		for (i = 0; i < matches->len; i++) {
			const char *delimiter = Match::group(static_cast<const Match*>(matches->items[i]), 2);

			while (index < lines->len &&
			       !sp_streq(sp_strip(lines->items[index]), delimiter))
				index++;

			index++;
		}
	}

	return sp_join("\n", kept);
}

/**
 * @brief Tells whether a line hands its here-document to a shell.
 *
 * @param line  Line holding a here-document operator.
 * @return True when a word of it names a shell, or when its quoting does not close.
 */

static bool feeds_a_shell(const char *line)
{
	Strv *tokens = split_words(line);
	size_t i;

	if (!tokens)
		return true;

	for (i = 0; i < tokens->len; i++) {
		if (Set::has(S(heredoc_shells), sp_path_name(tokens->items[i])))
			return true;
	}

	return false;
}

/**
 * @brief Splits on shell operators, but not inside quotes.
 *
 * A process substitution `<(cmd)` is a stage of its own, opened by "<(" and
 * closed by ")<": what follows it is more of the command around it.
 *
 * @param command  Command as written.
 * @return Text and separators interleaved.
 */

static Strv *shell_stages(const char *command)
{
	Strv *parts = Strv::create();
	Buf *current = Buf::create(), *opened = Buf::create();
	const Re *duplicate_re = Re::compile(FD_DUPLICATE, 0);
	size_t index = 0, length = strlen(command);
	char quote = 0;

	while (index < length) {
		char c = command[index];
		Match *duplicate;

		/* Inside double quotes a backslash still escapes: `"a \" ; b"` is one word. */

		if (quote) {
			current->addc(c);

			if (quote == '"' && c == '\\' && index + 1 < length) {
				current->addc(command[index + 1]);
				index += 2;
				continue;
			}

			if (c == quote)
				quote = 0;

			index++;
			continue;
		}

		/* A `#` that starts a word starts a comment, to the end of the line. */

		if (c == '#' && (!current->len || current->data[current->len - 1] == ' ' ||
				 current->data[current->len - 1] == '\t')) {
			const char *end = strchr(command + index, '\n');

			index = end ? (size_t)(end - command) : length;
			continue;
		}

		if (c == '\'' || c == '"') {
			quote = c;
			current->addc(c);
			index++;
			continue;
		}

		if (c == '\\' && index + 1 < length) {
			current->addc(c);
			current->addc(command[index + 1]);
			index += 2;
			continue;
		}

		if (sp_startswith(command + index, "||") || sp_startswith(command + index, "&&")) {
			parts->push(current->str());
			parts->push(sp_strndup(command + index, 2));
			current = Buf::create();
			index += 2;
			continue;
		}

		/* `2>&1` and `>&2` name no file: they stay inside the word. */

		duplicate = duplicate_re->match_at(command, index);

		if (duplicate) {
			current->add(Match::group(duplicate, 0));
			index = (size_t)Match::end(duplicate, 0);
			continue;
		}

		if ((c == '<' || c == '>') && command[index + 1] == '(') {
			parts->push(current->str());
			parts->push(sp_strndup(command + index, 2));
			opened->addc(1);
			current = Buf::create();
			index += 2;
			continue;
		}

		if (c == '(' || c == ')') {
			bool substitution = false;

			if (c == ')' && opened->len) {
				substitution = opened->data[--opened->len] == 1;
				opened->data[opened->len] = '\0';
			}

			if (c == '(')
				opened->addc(2);

			parts->push(current->str());
			parts->push(substitution ? ")<" : (c == '(' ? "(" : ")"));
			current = Buf::create();
			index++;
			continue;
		}

		/* A newline ends a command as `;` does. */

		if (strchr("|;&<>\n", c)) {
			parts->push(current->str());
			parts->push(sp_strndup(command + index, 1));
			current = Buf::create();
			index++;
			continue;
		}

		current->addc(c);
		index++;
	}

	parts->push(current->str());

	return parts;
}

/**
 * @brief The token with each backquoted substitution replaced by one word.
 *
 * Their bodies are judged on their own; left in the stage, they would be
 * split at their spaces into words that are not the command's.
 *
 * @param token  Stage as written.
 * @return The rewritten stage.
 */

static char *without_backquotes(const char *token)
{
	Buf *out = Buf::create();
	size_t index = 0, length = strlen(token);
	char quote = 0;

	while (index < length) {
		char c = token[index];

		if (c == '\\' && quote != '\'') {
			out->addn(token + index, index + 1 < length ? 2 : 1);
			index += 2;
			continue;
		}

		if ((c == '\'' || c == '"') && (!quote || quote == c)) {
			quote = quote ? 0 : c;
		} else if (c == '`' && quote != '\'') {
			size_t end = index + 1;

			while (end < length && token[end] != '`')
				end += token[end] == '\\' ? 2 : 1;

			out->addc('_');
			index = end + 1;
			continue;
		}

		out->addc(c);
		index++;
	}

	return out->str();
}

/**
 * @brief The commands substituted where the stages cannot see them.
 *
 * A `$(...)` inside double quotes, and any backquoted one, is not split
 * into stages of its own.
 *
 * @param command  Command as written.
 * @return Their bodies; NULL when one is not closed.
 */

static Strv *substitutions(const char *command)
{
	Strv *bodies = Strv::create();
	size_t index = 0, length = strlen(command);
	char quote = 0;

	while (index < length) {
		char c = command[index];

		if (quote == '\'') {
			if (c == '\'')
				quote = 0;

			index++;
			continue;
		}

		if (c == '\\') {
			index += 2;
			continue;
		}

		if (c == '`') {
			size_t end = index + 1;

			while (end < length && command[end] != '`')
				end += command[end] == '\\' ? 2 : 1;

			if (end >= length)
				return NULL;

			bodies->push(sp_replace(sp_strndup(command + index + 1,
								   end - index - 1),
							"\\`", "`"));
			index = end + 1;
			continue;
		}

		if (quote == '"' && sp_startswith(command + index, "$(") &&
		    !sp_startswith(command + index, "$((")) {
			size_t end = index + 2;
			int depth = 1;
			char inner = 0;

			while (end < length && depth) {
				char d = command[end];

				if (inner)
					inner = d == inner ? 0 : inner;
				else if (d == '\\')
					end++;
				else if (d == '\'' || d == '"')
					inner = d;
				else if (d == '(')
					depth++;
				else if (d == ')')
					depth--;

				end++;
			}

			if (depth)
				return NULL;

			bodies->push(sp_strndup(command + index + 2, end - 1 - (index + 2)));
			index = end;
			continue;
		}

		if ((c == '\'' || c == '"') && !(quote == '"' && c == '\''))
			quote = quote == c ? 0 : c;

		index++;
	}

	return bodies;
}

/**
 * @brief The program a stage really runs, past reserved words and assignments.
 *
 * A loop is exactly as privileged as its body. `for NAME in WORDS` runs
 * nothing itself; `command -v` only looks a name up, and `command X` runs X.
 *
 * @param argv  Words of the stage.
 * @return The words from the program on; empty when the stage runs none.
 */

static Strv *past_shell_keywords(const Strv *argv)
{
	size_t start = 0;

	while (start < argv->len) {
		const char *head = argv->items[start];

		if (sp_streq(head, "for") || Set::has(S(shell_closers), head))
			return Strv::create();

		if (sp_streq(head, "command")) {
			if (start + 1 < argv->len && (sp_streq(argv->items[start + 1], "-v") ||
						      sp_streq(argv->items[start + 1], "-V")))
				return Strv::create();

			start++;
		} else if (Set::has(S(shell_openers), head) || re_match(ASSIGNMENT, head)) {
			start++;
		} else {
			break;
		}
	}

	return from(argv, start);
}

/**
 * @brief What a shell analysis found.
 */

struct shell_scan {
	Set *capabilities; /**< Capability values. */
	const char *danger;          /**< Why a stage may not run, or "". */
	Strv *outside;     /**< Outside paths to expose read-only. */
	const char *refusal;         /**< Why an outside path may not be read, or "". */
};

static void peeled(const CommandPolicy *self, const Strv *argv,
		   const char *raw, Strv **out, const char **script,
		   const char **unreadable);

/**
 * @brief Adds the paths of one list to another, each once.
 *
 * @param into   List extended.
 * @param paths  Paths to add.
 */

static void add_paths(Strv *into, const Strv *paths)
{
	size_t i;

	for (i = 0; i < paths->len; i++) {
		if (!into->contains(paths->items[i]))
			into->push(paths->items[i]);
	}
}

/**
 * @brief Best-effort stage analysis; this intentionally is not a shell parser.
 *
 * filesystem:read is unconditional: a pipeline exists to act on the
 * workspace, and without it the sandbox mounts an empty directory instead.
 *
 * @param self     Classifier.
 * @param command  Command, here-document bodies already dropped.
 * @param depth    Nesting already unwrapped.
 * @return The capabilities, the first danger, the outside paths and the
 *         first refusal. With an error pending, the scan stops early.
 */

static struct shell_scan shell_capabilities(const CommandPolicy *self,
					    const char *command, int64_t depth)
{
	struct shell_scan scan = {
		.capabilities = Set::of(CAP(SHELL_COMPLEX), CAP(FILESYSTEM_READ), NULL),
		.danger = "",
		.outside = Strv::create(),
		.refusal = "",
	};
	bool stdin_from_pipeline = false, redirect_target = false, redirect_reads = false;
	bool operands_only = false;
	Strv *substituted, *stages;
	const char *previous = "";
	size_t i;

	/*
	 * An output redirection mutates the cwd even when its producer is
	 * unknown to the allowlist: a false positive merely asks for write.
	 */

	if (writes_via_redirection(command)) {
		Set::add(scan.capabilities, CAP(FILESYSTEM_READ));
		Set::add(scan.capabilities, CAP(WORKSPACE_WRITE));
	}

	substituted = substitutions(command);

	if (!substituted) {
		scan.danger = "a command substitution is not closed, so what it runs cannot be read.";
		substituted = Strv::create();
	}

	for (i = 0; i < substituted->len; i++) {
		struct shell_scan inner;

		if (depth >= MAX_UNWRAP) {
			if (!*scan.danger)
				scan.danger = "substitutions nested this deep cannot be read.";

			break;
		}

		inner = shell_capabilities(self, CommandPolicy::strip_heredoc_bodies(
						   substituted->items[i]), depth + 1);
		scan.capabilities->update(inner.capabilities);

		if (!*scan.danger)
			scan.danger = inner.danger;

		if (!*scan.refusal)
			scan.refusal = inner.refusal;

		add_paths(scan.outside, inner.outside);

		if (sp_err())
			return scan;
	}

	/* `2>&1` names no file and no program: its `1` must not read as a command. */

	stages = shell_stages(Re::sub_p("\\d*>&(\\d+|-)", 0, " ", command, 0));

	for (i = 0; i < stages->len; i++) {
		const char *token = sp_strip(stages->items[i]);
		const char *binary, *script, *unreadable, *denied;
		Strv *argv, *found;
		Set *stage_caps;

		if (!*token)
			continue;

		/*
		 * A program named by `$(...)` runs what the substitution prints.
		 * The splitter leaves the `$` as a stage of its own, so it is seen
		 * at the `(`.
		 */

		if (sp_streq(token, "(") && re_full("(?:[A-Za-z_]\\w*=\\S*\\s+)*\\$", previous) &&
		    !*scan.danger)
			scan.danger = SUBSTITUTED_PROGRAM;

		previous = token;

		if (Set::has(S(separators), token)) {
			stdin_from_pipeline = sp_streq(token, "|");
			operands_only = sp_streq(token, ")<");

			/* `<` and `>` introduce a file, not a command: it is checked as a path. */

			redirect_target = sp_streq(token, "<") || sp_streq(token, ">");
			redirect_reads = sp_streq(token, "<");
			continue;
		}

		if (redirect_target) {
			const char *target = sp_split(token, NULL)->items[0];
			bool escapes;

			redirect_target = false;

			/*
			 * An output redirection may not escape the workspace; the /dev
			 * sinks discard. `<` reads, and is treated like any other
			 * outside read.
			 */

			escapes = !Set::has(S(redirect_sinks), target) &&
				  !self->inside_sandbox(target) &&
				  (sp_startswith(target, "/") || sp_startswith(target, "../") ||
				   sp_contains(target, "/../") || sp_streq(target, ".."));

			if (escapes) {
				if (redirect_reads && sp_startswith(target, "/")) {
					found = outside_reads(self, Strv::of(target, NULL), &denied);

					if (sp_err())
						return scan;

					if (!*scan.refusal)
						scan.refusal = denied;

					add_paths(scan.outside, found);
				} else if (!sp_startswith(target, "/")) {
					if (!*scan.danger)
						scan.danger = sp_fmt("relative path leaves the workspace: "
								     "'%s' — name it by absolute path "
								     "instead.", target);
				} else if (!*scan.danger) {
					scan.danger = sp_fmt("a redirection would write outside the "
							     "workspace: '%s'.", target);
				}
			}

			/* What follows the target on the same fragment is a real command. */

			token = sp_strip(token + strlen(target));

			if (!*token)
				continue;
		}

		/* A program named by a backquoted substitution runs what it prints. */

		if (re_match("(?:[A-Za-z_]\\w*=\\S*\\s+)*`", token) && !*scan.danger)
			scan.danger = SUBSTITUTED_PROGRAM;

		/* A stage whose quoting does not close cannot be read, and does not run. */

		argv = split_words(without_backquotes(token));

		if (!argv) {
			if (!*scan.danger)
				scan.danger = sp_fmt("its quoting cannot be read (%s): close every "
						     "quote, or write the text with write_file.",
						     sp_repr(sp_cpslice(token, 0, 40)));

			continue;
		}

		/* After a process substitution, the words are operands: checked, never run. */

		if (operands_only) {
			operands_only = false;
			found = outside_reads(self, argv, &denied);

			if (sp_err())
				return scan;

			if (!*scan.refusal)
				scan.refusal = denied;

			add_paths(scan.outside, found);
			continue;
		}

		/* `VAR=value cmd` runs cmd: the assignments are its environment. */

		argv = past_shell_keywords(argv);

		if (!argv->len)
			continue;

		peeled(self, argv, token, &argv, &script, &unreadable);

		if (*unreadable) {
			if (!*scan.danger)
				scan.danger = sp_fmt("%s: what it would run cannot be read here, so "
						     "the pipeline that contains it cannot run.",
						     unreadable);

			continue;
		}

		if (script) {
			struct shell_scan inner;

			if (depth >= MAX_UNWRAP) {
				if (!*scan.danger)
					scan.danger = "shells nested this deep cannot be read.";

				continue;
			}

			inner = shell_capabilities(self, CommandPolicy::strip_heredoc_bodies(script),
						   depth + 1);
			scan.capabilities->update(inner.capabilities);

			if (!*scan.danger)
				scan.danger = inner.danger;

			if (!*scan.refusal)
				scan.refusal = inner.refusal;

			add_paths(scan.outside, inner.outside);

			if (sp_err())
				return scan;

			stdin_from_pipeline = false;
			continue;
		}

		if (!argv->len)
			continue;

		/*
		 * A program that is an expansion runs what it expands to, unseen.
		 * A variable the command assigned a literal value names that
		 * program, and is judged as it.
		 */

		if (argv->len == 1 && sp_streq(argv->items[0], "$"))
			continue;

		if (sp_startswith(argv->items[0], "$")) {
			const char *program = depth ? "" : literal_program(argv->items[0], command);

			if (!*program) {
				if (!*scan.danger)
					scan.danger = sp_fmt("name the program literally: '%s' runs a "
							     "program this cannot read, so the pipeline "
							     "that contains it cannot run.",
							     argv->items[0]);

				continue;
			}

			argv = argv->copy();
			argv->items[0] = program;
		}

		binary = sp_path_name(argv->items[0]);

		/* The in-place sed rule holds on both paths, alone and in a script. */

		if (sp_streq(binary, "sed") && !*scan.danger) {
			size_t j;

			for (j = 1; j < argv->len; j++) {
				if (re_match(SED_IN_PLACE, argv->items[j])) {
					scan.danger = SED_IN_PLACE_REFUSAL;
					break;
				}
			}
		}

		/* An editor run from the shell edits in place as `sed -i` does. */

		if (Set::has(S(shell_editors), binary) && !*scan.danger)
			scan.danger = sp_fmt("'%s' edits files in place, outside the checkpoint, so "
					     "its change cannot be rolled back: use edit_file.",
					     binary);

		if (!*scan.danger)
			scan.danger = stage_danger(self, argv, depth);

		stage_caps = simple_capabilities(self, argv, stdin_from_pipeline);

		/* An unrecognised program is assumed to write: a false positive only asks. */

		if (!is_known_binary(binary))
			stage_caps = Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL);

		scan.capabilities->update(stage_caps);

		/* A tree the workspace does not contain is exposed, read-only. */

		found = outside_reads(self, path_operands(self, argv), &denied);

		if (sp_err())
			return scan;

		if (!*scan.refusal)
			scan.refusal = denied;

		add_paths(scan.outside, found);
		stdin_from_pipeline = false;
	}

	if (scan.outside->len)
		Set::add(scan.capabilities, CAP(HOST_READ));

	return scan;
}

/**
 * @brief Options of one launcher, and how it is read.
 */

struct launcher {
	const char *name;
	const char *const *flags;   /**< Options that take no value. */
	const char *const *valued;  /**< Options that take one. */
	const char *const *refused; /**< Options that act on something else; NULL for none. */
	int operands;               /**< Words taken before the command it runs. */
	bool attached_only;         /**< A valued option sets only in its attached form. */
};

/*
 * Launchers run the command they are handed, and that command is what is
 * judged: wrapped, it keeps the authority it has alone and gains none. A
 * launcher whose options are not read here runs something unseen.
 */

static const char *const none[] = { NULL };

static const struct launcher launchers[] = {
	{ "timeout", (const char *const[]){ "--preserve-status", "--foreground", "-v", "--verbose",
					    NULL },
	  (const char *const[]){ "-s", "--signal", "-k", "--kill-after", NULL }, NULL, 0, false },
	{ "nice", none, (const char *const[]){ "-n", "--adjustment", NULL }, NULL, 0, false },
	{ "env", (const char *const[]){ "-i", "--ignore-environment", NULL },
	  (const char *const[]){ "-u", "--unset", NULL }, NULL, 0, false },
	{ "nohup", none, none, NULL, 0, false },
	{ "exec", (const char *const[]){ "-c", "-l", "-cl", "-lc", NULL },
	  (const char *const[]){ "-a", NULL }, NULL, 0, false },
	{ "command", (const char *const[]){ "-p", NULL }, none, NULL, 0, false },
	{ "time", (const char *const[]){ "-p", NULL }, none, NULL, 0, false },
	{ "builtin", none, none, NULL, 0, false },
	{ "stdbuf", none,
	  (const char *const[]){ "-i", "--input", "-o", "--output", "-e", "--error", NULL }, NULL, 0,
	  false },
	{ "setsid", (const char *const[]){ "-c", "--ctty", "-f", "--fork", "-w", "--wait", NULL },
	  none, NULL, 0, false },
	{ "taskset", (const char *const[]){ "-a", "--all-tasks", "-c", "--cpu-list", NULL }, none,
	  (const char *const[]){ "-p", "--pid", NULL }, 1, false },
	{ "ionice", (const char *const[]){ "-t", "--ignore", NULL },
	  (const char *const[]){ "-c", "--class", "-n", "--classdata", NULL },
	  (const char *const[]){ "-p", "--pid", "-P", "--pgid", "-u", "--uid", NULL }, 0, false },
	{ "chrt",
	  (const char *const[]){ "-a", "--all-tasks", "-b", "--batch", "-d", "--deadline", "-f",
				 "--fifo", "-i", "--idle", "-o", "--other", "-r", "--rr", "-R",
				 "--reset-on-fork", "-v", "--verbose", NULL },
	  (const char *const[]){ "-T", "--sched-runtime", "-P", "--sched-period", "-D",
				 "--sched-deadline", NULL },
	  (const char *const[]){ "-p", "--pid", "-m", "--max", NULL }, 1, false },
	{ "flock",
	  (const char *const[]){ "-s", "--shared", "-x", "-e", "--exclusive", "-n", "--nb",
				 "--nonblock", "-o", "--close", "-F", "--no-fork", "--verbose",
				 NULL },
	  (const char *const[]){ "-w", "--wait", "--timeout", "-E", "--conflict-exit-code", NULL },
	  (const char *const[]){ "-u", "--unlock", "-c", "--command", NULL }, 1, false },

	/*
	 * prlimit's resource options print the limit when given no value, so
	 * only the attached form (`--nofile=1024`) sets one.
	 */

	{ "prlimit", (const char *const[]){ "--noheadings", "--raw", "--verbose", NULL },
	  (const char *const[]){ "--as", "--core", "--cpu", "--data", "--fsize", "--locks",
				 "--memlock", "--msgqueue", "--nice", "--nofile", "--nproc",
				 "--rss", "--rtprio", "--rttime", "--sigpending", "--stack", NULL },
	  (const char *const[]){ "-p", "--pid", "-o", "--output", NULL }, 0, true },
	{ "xargs",
	  (const char *const[]){ "-0", "--null", "-r", "--no-run-if-empty", "-t", "--verbose", "-x",
				 "--exit", "-o", "--open-tty", NULL },
	  (const char *const[]){ "-n", "--max-args", "-L", "--max-lines", "-P", "--max-procs",
				 "-s", "--max-chars", "-d", "--delimiter", "-E", "-a",
				 "--arg-file", "-I", "--replace", NULL },
	  NULL, 0, false },
};

/**
 * @brief Finds a launcher by name.
 *
 * @param name  Program name.
 * @return The launcher; NULL when the program launches nothing.
 */

static const struct launcher *find_launcher(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(launchers) / sizeof(launchers[0]); i++) {
		if (sp_streq(launchers[i].name, name))
			return &launchers[i];
	}

	return NULL;
}

/**
 * @brief What one stage launches.
 */

enum launch_kind {
	LAUNCH_UNREADABLE, /**< What it runs cannot be read: why is in text. */
	LAUNCH_ARGV,       /**< It runs argv. */
	LAUNCH_SCRIPT,     /**< It runs the shell script in text. */
};

/**
 * @brief The outcome of reading one launcher.
 */

struct launch {
	enum launch_kind kind;
	Strv *argv;
	const char *text;
};

/**
 * @brief Makes a launch outcome.
 *
 * @param kind  What the stage launches.
 * @param argv  What it runs, for LAUNCH_ARGV.
 * @param text  The script, or why it cannot be read.
 * @return The outcome.
 */

static struct launch launch(enum launch_kind kind, Strv *argv, const char *text)
{
	struct launch made = { kind, argv, text };

	return made;
}

static struct launch shell_script(const Strv *argv, const char *raw);

/**
 * @brief Says what one stage runs.
 *
 * A stage that launches nothing comes back unchanged, as does a launcher
 * given nothing to run (`env` alone prints the environment).
 *
 * @param self  Classifier.
 * @param argv  Words of the stage.
 * @param raw   The stage as written.
 * @return The argv it runs, the script it runs, or why it cannot be read.
 */

static struct launch launched(const CommandPolicy *self, const Strv *argv,
			      const char *raw)
{
	const char *name = argv->items[0];
	const struct launcher *launcher;
	size_t rest = 1, j;

	if (Set::has(S(script_shells), name))
		return shell_script(argv, raw);

	launcher = find_launcher(name);

	if (!launcher)
		return launch(LAUNCH_ARGV, argv->copy(), NULL);

	while (rest < argv->len && sp_startswith(argv->items[rest], "-") &&
	       !sp_streq(argv->items[rest], "-")) {
		const char *option = argv->items[rest++];
		bool valued = among(option, launcher->valued), known = among(option, launcher->flags);

		if (sp_streq(option, "--"))
			break;

		if (sp_streq(name, "command") && (sp_streq(option, "-v") || sp_streq(option, "-V")))
			return launch(LAUNCH_ARGV, argv->copy(), NULL);

		if (launcher->refused && among(option, launcher->refused))
			return launch(LAUNCH_UNREADABLE, NULL, sp_fmt("%s %s", name, option));

		if (valued && launcher->attached_only)
			return launch(LAUNCH_UNREADABLE, NULL,
				      sp_fmt("%s %s without a value", name, option));

		if (valued && rest < argv->len) {
			rest++;
			continue;
		}

		for (j = 0; !known && launcher->valued[j]; j++) {
			const char *candidate = launcher->valued[j];

			if (candidate[1] == '-')
				known = sp_startswith(option, sp_cat(candidate, "=", NULL));
			else
				known = sp_startswith(option, candidate);
		}

		if (!known && sp_streq(name, "nice") && re_full("-\\d+", option))
			known = true;

		if (!known)
			return launch(LAUNCH_UNREADABLE, NULL, sp_fmt("%s %s", name, option));
	}

	if (sp_streq(name, "timeout")) {
		if (rest >= argv->len || !re_full(DURATION, argv->items[rest]))
			return launch(LAUNCH_UNREADABLE, NULL, "timeout without a duration");

		rest++;
	}

	while (sp_streq(name, "env") && rest < argv->len && re_match(ASSIGNMENT, argv->items[rest]))
		rest++;

	if (argv->len - rest <= (size_t)launcher->operands)
		return launch(LAUNCH_ARGV, argv->copy(), NULL);

	return launch(LAUNCH_ARGV, from(argv, rest + (size_t)launcher->operands), NULL);
}

/**
 * @brief The script of `bash -c SCRIPT`; any other use of the shell unchanged.
 *
 * Options are the inert ones only: -e, -u, -x, -o pipefail. Words after the
 * script would become its positional parameters, which it then runs unseen,
 * so they are refused. So is an expansion the outer shell makes inside the
 * script, unless single quotes in the stage as written pass it as it reads.
 *
 * @param argv  Words of a shell command.
 * @param raw   The stage as written.
 * @return The script, the argv unchanged, or why it cannot be read.
 */

static struct launch shell_script(const Strv *argv, const char *raw)
{
	static const char *const inert[] = { "pipefail", "errexit", "nounset", "xtrace", NULL };
	const char *script = NULL;
	size_t rest = 1;

	while (rest < argv->len) {
		const char *option = argv->items[rest++];

		if ((sp_streq(option, "-o") || sp_streq(option, "+o")) && rest < argv->len &&
		    among(argv->items[rest], inert)) {
			rest++;
			continue;
		}

		if (!re_full("-[euxc]+", option))
			return launch(LAUNCH_ARGV, argv->copy(), NULL);

		if (strchr(option, 'c')) {
			if (rest >= argv->len)
				return launch(LAUNCH_UNREADABLE, NULL,
					      sp_fmt("%s -c without a script", argv->items[0]));

			script = argv->items[rest++];
			break;
		}
	}

	if (!script)
		return launch(LAUNCH_ARGV, argv->copy(), NULL);

	if (rest < argv->len)
		return launch(LAUNCH_UNREADABLE, NULL,
			      sp_fmt("%s -c with arguments for its script", argv->items[0]));

	if (re_search("[$`]", script) && !sp_contains(raw, sp_fmt("'%s'", script)))
		return launch(LAUNCH_UNREADABLE, NULL,
			      sp_fmt("%s -c with a script the outer shell expands (single quotes "
				     "pass it as written)", argv->items[0]));

	return launch(LAUNCH_SCRIPT, NULL, script);
}

/**
 * @brief Takes the launchers off one stage.
 *
 * A descriptor duplication (`2>&1`) stays in its stage's words and is no
 * argument of the command.
 *
 * @param self        Classifier.
 * @param argv        Words of the stage.
 * @param raw         The stage as written.
 * @param out         Receives the argv it runs.
 * @param script      Receives the script it runs, or NULL.
 * @param unreadable  Receives why what it runs cannot be read, or "".
 */

static void peeled(const CommandPolicy *self, const Strv *argv,
		   const char *raw, Strv **out, const char **script,
		   const char **unreadable)
{
	Strv *words = Strv::create();
	size_t i;
	int round;

	for (i = 0; i < argv->len; i++) {
		if (i == 0 || !re_full(DUPLICATION, argv->items[i]))
			words->push(argv->items[i]);
	}

	*script = NULL;
	*unreadable = "";

	for (round = 0; round < MAX_UNWRAP; round++) {
		struct launch found = launched(self, words, raw);
		size_t start = 0;

		if (found.kind == LAUNCH_UNREADABLE) {
			*out = words;
			*unreadable = found.text;

			return;
		}

		if (found.kind == LAUNCH_SCRIPT) {
			*out = words;
			*script = found.text;

			return;
		}

		if (Strv::eq(found.argv, words))
			break;

		while (start < found.argv->len && re_match(ASSIGNMENT, found.argv->items[start]))
			start++;

		words = from(found.argv, start);

		if (!words->len)
			break;
	}

	*out = words;
}

/**
 * @brief Gives the argvs one stage really runs, its launchers taken off.
 *
 * An unreadable launcher is kept as it is, so that whatever asks about builds
 * or git finds no build and no git in it.
 *
 * @param argv   Words of the stage.
 * @param depth  Nesting already unwrapped; 0 for a command as written.
 * @param raw    The stage as written, which shows its quoting; "" when unknown.
 * @return The argvs, each a Strv.
 */

Vec *CommandPolicy::unwrapped(const Strv *argv, int64_t depth,
					const char *raw) const
{
	Vec *found = Vec::create();
	const char *script, *unreadable;
	Strv *peeled_argv;

	peeled(this, argv, raw ? raw : "", &peeled_argv, &script, &unreadable);

	if (*unreadable) {
		found->push(argv->copy());

		return found;
	}

	if (script) {
		if (depth < MAX_UNWRAP)
			return this->stage_argvs(script, depth + 1);

		found->push(argv->copy());

		return found;
	}

	if (peeled_argv->len)
		found->push(peeled_argv);

	return found;
}

/**
 * @brief Gives the argv each stage of a command runs.
 *
 * Environment prefixes, reserved words and launchers are set aside; a stage
 * whose quoting does not close is skipped.
 *
 * @param command  Command as written; NULL reads as "".
 * @param depth    Nesting already unwrapped; 0 for a command as written.
 * @return The argvs in order, each a non-empty Strv.
 */

Vec *CommandPolicy::stage_argvs(const char *command, int64_t depth) const
{
	Strv *parts = shell_stages(CommandPolicy::strip_heredoc_bodies(command ? command
											 : ""));
	Vec *found = Vec::create();
	bool redirect_target = false, operands_only = false;
	size_t i, start;

	for (i = 0; i < parts->len; i++) {
		const char *part = parts->items[i], *stripped = sp_strip(part);
		Strv *argv;

		if (Set::has(S(separators), stripped)) {
			redirect_target = sp_streq(stripped, "<") || sp_streq(stripped, ">");
			operands_only = sp_streq(stripped, ")<");
			continue;
		}

		if (operands_only) {
			operands_only = false;
			continue;
		}

		argv = split_words(part);

		if (!argv)
			continue;

		/* What follows `>` or `<` is its file; the rest is the command that continues. */

		start = 0;

		if (redirect_target && argv->len) {
			start = 1;
			redirect_target = false;
		}

		/* A descriptor duplication left after a `$(...)` is no program. */

		while (start < argv->len && (re_match(ASSIGNMENT, argv->items[start]) ||
					     Set::has(S(stage_keywords), argv->items[start]) ||
					     re_full(DUPLICATION, argv->items[start])))
			start++;

		if (start < argv->len)
			found->extend(this->unwrapped(from(argv, start), depth,
								      part));
	}

	return found;
}

/**
 * @brief Programs that build or test: their output is the build's to write.
 *
 * @return The program names.
 */

const Set *CommandPolicy::build_bins()
{
	return S(build_bins);
}

/**
 * @brief Tells whether a path written beside a build lands in its output.
 *
 * @param path  Path written.
 * @return True for a variable, a generated tree or a snapshot.
 */

static bool writes_output(const char *path)
{
	return sp_startswith(path, "$") || re_search(OUTPUT_PATH, path) ||
	       target_policy_is_snapshot(path);
}

/**
 * @brief Tells whether a command builds or tests.
 *
 * The authority is the build's alone: every other stage must write nothing,
 * and no redirection may write into a generated tree.
 *
 * @param command  Command as written.
 * @return True when the command's output is the build's to write.
 */

bool CommandPolicy::builds(const char *command) const
{
	Vec *argvs = this->stage_argvs(command, 0);
	Strv *targets;
	bool found = false;
	size_t i, j;

	for (i = 0; i < argvs->len; i++) {
		Strv *argv = static_cast<Strv*>(argvs->items[i]);
		const char *name = sp_path_name(argv->items[0]);

		if (Set::has(S(build_bins), name) || is_module_test_run(argv) ||
		    re_search(BUILD_SCRIPT, name)) {
			found = true;
		} else if (sp_streq(argv->items[0], "tee")) {
			for (j = 1; j < argv->len; j++) {
				if (!sp_startswith(argv->items[j], "-") && writes_output(argv->items[j]))
					return false;
			}
		} else if (!Set::has(S(beside_a_build), argv->items[0])) {
			return false;
		}
	}

	if (!found)
		return false;

	targets = redirect_targets(command);

	for (i = 0; i < targets->len; i++) {
		if (writes_output(targets->items[i]))
			return false;
	}

	return true;
}

/**
 * @brief Reads the subcommand and the -C directories of a git argv.
 *
 * @param argv         Words of a git command, "git" first.
 * @param subcommand   Receives the subcommand, "" when there is none; may be NULL.
 * @param directories  Receives the -C directories in order; may be NULL.
 * @return False, the outputs untouched, when a global option sends git
 *         somewhere else or runs something of its own (-c, --git-dir,
 *         --work-tree...).
 */

bool CommandPolicy::git_command(const Strv *argv, const char **subcommand,
				Strv **directories) const
{
	Strv *found = Strv::create();
	size_t index = 1;

	while (index < argv->len && sp_startswith(argv->items[index], "-")) {
		const char *option = argv->items[index];

		if (sp_streq(option, "-C") && index + 1 < argv->len) {
			found->push(argv->items[index + 1]);
			index += 2;
		} else if (Set::has(S(git_plain_options), option)) {
			index += 1;
		} else {
			return false;
		}
	}

	if (subcommand)
		*subcommand = index < argv->len ? argv->items[index] : "";

	if (directories)
		*directories = found;

	return true;
}

/**
 * @brief Tells whether a command runs a git command that writes a repository's records.
 *
 * @param command  Command as written.
 * @return True when one of its stages is such a git command.
 */

bool CommandPolicy::writes_git(const char *command) const
{
	Vec *argvs = this->stage_argvs(command, 0);
	size_t i;

	for (i = 0; i < argvs->len; i++) {
		Strv *argv = static_cast<Strv*>(argvs->items[i]);
		const char *subcommand;

		if (!sp_streq(argv->items[0], "git"))
			continue;

		subcommand = git_subcommand(this, argv);

		if (Set::has(S(git_network_write), subcommand) ||
		    Set::has(S(git_local_write), subcommand) || validated_git_write(this, argv) ||
		    validated_git_publish_form(this, argv))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether a command steers git, or a program it runs, from the environment.
 *
 * @param command  Command as written.
 * @return True when it sets a GIT_ variable, HOME, PATH, an editor or the like.
 */

bool CommandPolicy::steers_git(const char *command) const
{
	return re_search(GIT_STEERING, command);
}

/**
 * @brief Makes one step of a git plan.
 *
 * @param kind   "cd" or "git".
 * @param words  The directory, or the -C directories.
 * @return The step.
 */

static struct command_policy_git_step *git_step(const char *kind, Strv *words)
{
	struct command_policy_git_step *step = SP_NEW(struct command_policy_git_step);

	step->kind = kind;
	step->words = words;

	return step;
}

/**
 * @brief Says where the git commands that write their repository's records run.
 *
 * Only a command that is git's alone qualifies: every other stage reads, and
 * nothing writes a file, substitutes, defines a function, sources a script or
 * steers git. A clone writes no repository that exists, and adds no step.
 *
 * @param command  Command as written.
 * @return The steps in order, as struct command_policy_git_step, possibly
 *         none; NULL when the command does not qualify.
 */

Vec *CommandPolicy::git_writes(const char *command) const
{
	Vec *steps = Vec::create(), *argvs;
	size_t i, j;

	if (re_search(GIT_STEERING, command) ||
	    re_search("[`]|\\$\\(|<<|\\(\\s*\\)|\\bfunction\\b", command) ||
	    writes_via_redirection(command))
		return NULL;

	argvs = this->stage_argvs(command, 0);

	for (i = 0; i < argvs->len; i++) {
		Strv *argv = static_cast<Strv*>(argvs->items[i]), *directories;
		const char *subcommand;

		if (sp_streq(argv->items[0], "cd")) {
			Strv *operands = Strv::create();

			for (j = 1; j < argv->len; j++) {
				if (!sp_streq(argv->items[j], "-P") && !sp_streq(argv->items[j], "-L") &&
				    !sp_streq(argv->items[j], "--"))
					operands->push(argv->items[j]);
			}

			steps->push(git_step("cd", operands->len == 1 ? operands
									      : Strv::of("", NULL)));
			continue;
		}

		if (!sp_streq(argv->items[0], "git")) {
			bool in_place = false;

			for (j = 1; sp_streq(argv->items[0], "sed") && j < argv->len; j++) {
				if (re_match(SED_IN_PLACE, argv->items[j]))
					in_place = true;
			}

			if (Set::has(S(beside_git), argv->items[0]) && !in_place)
				continue;

			return NULL;
		}

		if (!this->git_command(argv, &subcommand, &directories))
			return NULL;

		if (Set::has(S(git_local_write), subcommand) || sp_streq(subcommand, "fetch") ||
		    sp_streq(subcommand, "pull")) {
			for (j = (size_t)Strv::index(argv, subcommand) + 1; j < argv->len; j++) {
				if (re_match(GIT_INTERACTIVE, argv->items[j]))
					return NULL;
			}

			steps->push(git_step("git", directories));
		} else if (Set::has(S(git_commit), subcommand) ||
			   Set::has(S(git_merge), subcommand)) {
			/* Only the narrow -m/--message commit and --ff-only merge. */

			if (!validated_git_write(this, argv))
				return NULL;

			steps->push(git_step("git", directories));
		} else if (Set::has(S(git_network_only), subcommand)) {
			/* The one publication allowed keeps its repository readable. */

			if (!validated_git_publish_form(this, argv))
				return NULL;

			steps->push(git_step("git", directories));
		} else if (!Set::has(S(git_read_only), subcommand) &&
			   !sp_streq(subcommand, "clone")) {
			return NULL;
		}
	}

	return steps;
}

static CommandAssessment *classify_argv(const CommandPolicy *self,
						const char *command, const Strv *argv);

/**
 * @brief Appends the boundary hint to a refusal.
 *
 * @param self    Classifier.
 * @param reason  Refusal.
 * @return The refusal and the hint.
 */

static const char *with_hint(const CommandPolicy *self, const char *reason)
{
	return sp_cat(reason, self->boundary_hint(), NULL);
}

/**
 * @brief Classifies a command and lists the capabilities it needs.
 *
 * A command without shell syntax is judged as the argv it is, against the
 * allowlists; one with shell syntax is judged stage by stage.
 *
 * @param command  Command as written; NULL or blank is refused as empty.
 * @return The assessment; a refused command is DANGEROUS with its reason.
 */

CommandAssessment *CommandPolicy::classify(const char *command) const
{
	Strv *argv, *operands, *host_reads;
	const char *override, *refusal, *traversal = NULL;
	size_t i;

	if (!command || !*sp_strip(command))
		return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS, "empty command",
				  NULL, NULL);

	/* Read before the heredoc bodies go: a line written into a script throws the same switch. */

	override = control_overrides_command_refusal(command);

	if (sp_err())
		return NULL;

	if (override && *override)
		return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS, override, NULL,
				  NULL);

	command = CommandPolicy::strip_heredoc_bodies(command);

	if (re_search(SHELL_SYNTAX, command)) {
		struct shell_scan scan = shell_capabilities(this, command, 0);

		if (sp_err())
			return NULL;

		if (*scan.danger)
			return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS,
					  with_hint(this, scan.danger), NULL, NULL);

		if (*scan.refusal)
			return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS,
					  with_hint(this, scan.refusal), NULL, NULL);

		return assessment(command, NULL, COMMAND_CLASSIFICATION_SHELL_COMPLEX,
				  "shell syntax", scan.capabilities, scan.outside);
	}

	argv = sp_shlex_split(command);

	if (!argv) {
		const char *message = sp_err_msg();

		sp_err_clear();

		return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS,
				  sp_fmt("its quoting cannot be read (%s): close every quote, or "
					 "write the text with write_file.", message), NULL, NULL);
	}

	if (!argv->len)
		return assessment(command, NULL, COMMAND_CLASSIFICATION_DANGEROUS, "empty argv",
				  NULL, NULL);

	operands = path_operands(this, argv);

	/*
	 * A relative `..` escapes with no way to check it: the cwd a shell stage
	 * may have moved to is not known. An absolute path is checkable.
	 */

	for (i = 0; i < operands->len && !traversal; i++) {
		const char *arg = operands->items[i];

		if (!sp_startswith(arg, "/") && (sp_streq(arg, "..") || sp_contains(arg, "/../") ||
						 sp_startswith(arg, "../")))
			traversal = arg;
	}

	if (traversal)
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  with_hint(this, sp_fmt("relative path leaves the workspace: '%s' "
							 "— name it by absolute path instead.",
							 traversal)),
				  NULL, NULL);

	host_reads = outside_reads(this, operands, &refusal);

	if (sp_err())
		return NULL;

	if (*refusal)
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  with_hint(this, refusal), NULL, NULL);

	return this->with_host_reads(classify_argv(this, command, argv), host_reads);
}

/**
 * @brief Classifies a command the session terminal runs, always as a shell script.
 *
 * A simple command the argv allowlist refuses is judged again as the script
 * it is. What the shell analysis itself refuses stays refused, with its own
 * reason.
 *
 * @param command  Command as written.
 * @return The assessment.
 */

CommandAssessment *CommandPolicy::classify_script(const char *command) const
{
	CommandAssessment *assessed = this->classify(command);
	struct shell_scan scan;
	const char *override;

	if (!assessed)
		return NULL;

	override = control_overrides_command_refusal(command ? command : "");

	if (sp_err())
		return NULL;

	if (override && *override)
		return assessed;

	if (assessed->classification != COMMAND_CLASSIFICATION_DANGEROUS || !command ||
	    !*sp_strip(command) ||
	    re_search(SHELL_SYNTAX, CommandPolicy::strip_heredoc_bodies(command)))
		return assessed;

	scan = shell_capabilities(this, CommandPolicy::strip_heredoc_bodies(command), 0);

	if (sp_err())
		return NULL;

	if (*scan.danger || *scan.refusal)
		return assessed;

	return assessment(command, NULL, COMMAND_CLASSIFICATION_SHELL_COMPLEX, "session script",
			  scan.capabilities, scan.outside);
}

/**
 * @brief Attaches vetted outside paths to an assessment that may run.
 *
 * No classification is changed: the paths are exposed read-only, and the
 * mount stays the write boundary.
 *
 * @param assessment  Assessment to extend; it is not modified.
 * @param host_reads  Paths to expose; NULL for none. The list is copied.
 * @return The assessment itself when there is nothing to attach or it is
 *         DANGEROUS; otherwise a copy that requires host:read and holds
 *         exactly these paths.
 */

CommandAssessment *CommandPolicy::with_host_reads(CommandAssessment *assessment_in,
							  const Strv *host_reads) const
{
	CommandAssessment *copy;

	if (!host_reads || !host_reads->len ||
	    assessment_in->classification == COMMAND_CLASSIFICATION_DANGEROUS)
		return assessment_in;

	copy = SP_NEW(CommandAssessment);
	*copy = *assessment_in;
	copy->required_capabilities = assessment_in->required_capabilities->copy();
	Set::add(copy->required_capabilities, CAP(HOST_READ));
	copy->host_read_paths = host_reads->copy();

	return copy;
}

/**
 * @brief Classifies a command without shell syntax, as the argv it is.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @param argv     Its words, at least one.
 * @return The assessment.
 */

static CommandAssessment *classify_argv(const CommandPolicy *self,
						const char *command, const Strv *argv)
{
	const char *binary = sp_path_name(argv->items[0]);

	if (is_module_test_run(argv))
		return assessment(command, argv, COMMAND_CLASSIFICATION_WORKSPACE_MUTATING, "",
				  simple_capabilities(self, argv, false), NULL);

	if (syntax_check(argv))
		return assessment(command, argv, COMMAND_CLASSIFICATION_READ_ONLY, "",
				  Set::of(CAP(FILESYSTEM_READ), NULL), NULL);

	if (Set::has(S(deferred_runners), binary) || Set::has(S(unmodelled_launchers), binary))
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  stage_danger(self, argv, 0), NULL, NULL);

	if (Set::has(S(awk_bins), binary) && *stage_danger(self, argv, 0))
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  stage_danger(self, argv, 0), NULL, NULL);

	if (sandbox_runs_code(binary) ||
	    (strchr(argv->items[0], '/') && !Set::has(S(dangerous_bins), binary))) {
		/* What a launcher is handed (`bash -c 'rm -rf src'`) is judged as the command it is. */

		struct shell_scan scan = shell_capabilities(
			self, CommandPolicy::strip_heredoc_bodies(command), 0);

		if (sp_err())
			return NULL;

		if (*scan.danger || *scan.refusal)
			return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
					  *scan.danger ? scan.danger : scan.refusal, NULL, NULL);

		return assessment(command, argv, COMMAND_CLASSIFICATION_WORKSPACE_MUTATING, "",
				  Set::of(CAP(FILESYSTEM_READ), CAP(WORKSPACE_WRITE), NULL), NULL);
	}

	if (runs_code(binary))
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  sp_fmt("unapproved executable: '%s'%s", argv->items[0],
					 Set::has(S(removal_bins), binary)
						 ? NO_DELETE_HINT
						 : " — use edit_file/write_file to change files, "
						   "and make/pytest to build and test"),
				  NULL, NULL);

	if (sp_streq(binary, "git")) {
		const char *subcommand = git_subcommand(self, argv);

		if (Set::has(S(git_read_only), subcommand) ||
		    Set::has(S(git_network_only), subcommand))
			return assessment(command, argv, COMMAND_CLASSIFICATION_READ_ONLY, "",
					  simple_capabilities(self, argv, false), NULL);

		if (Set::has(S(git_local_write), subcommand) ||
		    Set::has(S(git_network_write), subcommand))
			return assessment(command, argv, COMMAND_CLASSIFICATION_WORKSPACE_MUTATING, "",
					  simple_capabilities(self, argv, false), NULL);

		/*
		 * The narrow noninteractive forms only; every other commit or merge
		 * keeps the refusal below.
		 */

		if ((Set::has(S(git_commit), subcommand) || Set::has(S(git_merge), subcommand)) &&
		    validated_git_write(self, argv))
			return assessment(command, argv, COMMAND_CLASSIFICATION_WORKSPACE_MUTATING, "",
					  simple_capabilities(self, argv, false), NULL);

		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  "non-read-only git command", NULL, NULL);
	}

	if (Set::has(S(network_bins), binary) || Set::has(S(ssh_bins), binary) ||
	    Set::has(S(container_bins), binary) || Set::has(S(gpu_bins), binary))
		return assessment(command, argv, sensitive_classification(self, argv), "",
				  simple_capabilities(self, argv, false), NULL);

	if (Set::has(S(read_only_bins), binary)) {
		static const char *const find_actions[] = { "-exec", "-execdir", "-delete", "-fprint",
							    "-fprintf", NULL };
		size_t i;

		for (i = 0; sp_streq(binary, "find") && find_actions[i]; i++) {
			if (argv->contains(find_actions[i]))
				return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
						  "mutating find action", NULL, NULL);
		}

		/* Naming the alternative is not enough: say how. */

		for (i = 1; sp_streq(binary, "sed") && i < argv->len; i++) {
			if (re_match(SED_IN_PLACE, argv->items[i]))
				return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
						  SED_IN_PLACE_REFUSAL, NULL, NULL);
		}

		return assessment(command, argv, COMMAND_CLASSIFICATION_READ_ONLY, "",
				  simple_capabilities(self, argv, false), NULL);
	}

	if (Set::has(S(workspace_mutating_bins), binary)) {
		if (sp_streq(binary, "cp")) {
			const char *refusal = copy_refusal(argv);

			if (*refusal)
				return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
						  refusal, NULL, NULL);
		}

		return assessment(command, argv, COMMAND_CLASSIFICATION_WORKSPACE_MUTATING, "",
				  simple_capabilities(self, argv, false), NULL);
	}

	/*
	 * No tool can remove or rename a file, and pointing at edit_file for
	 * these misleads: say what is actually true.
	 */

	if (Set::has(S(removal_bins), binary))
		return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
				  sp_fmt("'%s' is not allowlisted" NO_DELETE_HINT, binary), NULL, NULL);

	return assessment(command, argv, COMMAND_CLASSIFICATION_DANGEROUS,
			  sp_fmt("build and test with make, cmake, ninja, gcc, pytest or "
				 "`python3 -m unittest discover -s tests`; read with cat, ls, grep, "
				 "find, sed -n, head, tail, wc, stat, diff and read-only git; copy "
				 "files with cp; change files with edit_file/write_file. '%s' is none "
				 "of those, so it is not allowlisted.", binary),
			  NULL, NULL);
}

/**
 * @brief Gives the capabilities a mode grants.
 *
 * @param mode  Execution mode.
 * @return The capability values of that mode.
 */

Set *CommandPolicy::available_capabilities(enum execution_mode mode) const
{
	return this->capability_policy->for_mode(mode);
}

/**
 * @brief Grants a classified command its capabilities, or refuses it.
 *
 * ASK confirms whatever is not read-only or needs a sensitive capability.
 *
 * @param assessment   Command as classified.
 * @param mode         Execution mode.
 * @param approve      Confirmation prompt; NULL when nothing can be confirmed.
 * @param approve_ctx  Context of approve.
 * @return The outcome: the granted capabilities, or a "denied" or "cancelled"
 *         result; NULL with a pending error when the prompt was interrupted.
 */

AuthorizationResult *CommandPolicy::authorize(const CommandAssessment *assessment_in,
						      enum execution_mode mode,
						      command_policy_approve_fn approve,
						      void *approve_ctx) const
{
	enum command_classification kind = assessment_in->classification;
	Set *unavailable;
	bool requires_confirmation;

	if (kind == COMMAND_CLASSIFICATION_DANGEROUS)
		return AuthorizationResult::create(
			ToolResult::create("denied", sp_fmt("command denied: %s", assessment_in->reason)),
			NULL);

	/*
	 * Kept only for the class that exists to mutate: a read-only pipeline
	 * needs no write capability, and SAFE mounts every root read-only.
	 */

	if (mode == EXECUTION_MODE_SAFE && kind == COMMAND_CLASSIFICATION_WORKSPACE_MUTATING)
		return AuthorizationResult::create(
			ToolResult::create("denied", sp_fmt("%s commands are disabled in safe mode",
							 command_classification_str(kind))),
			NULL);

	unavailable = assessment_in->required_capabilities->difference(
					this->available_capabilities(mode));

	if (Set::len(unavailable)) {
		const char *names = sp_join(", ", unavailable->sorted());
		const char *hint = "";
		Strv *argv = assessment_in->argv;

		if (Set::has(unavailable, CAP(HOST_READ)))
			hint = this->boundary_hint();

		/*
		 * A denied `git push` gets the forms this allows, so the
		 * refusal names the narrow publication rather than only the
		 * capability that was missing; any other command keeps the
		 * generic hint.
		 */

		if (argv && argv->len > 1 && sp_streq(argv->items[0], "git") &&
		    sp_streq(argv->items[1], "push"))
			hint = sp_cat(hint, " The narrow git:publish forms are "
						    "git push origin "
					    "HEAD:refs/heads/{fix,feature,feat}/<name> and git "
					    "push [-u] origin {fix,feature,feat}/<name>; no "
					    "other flag, refspec or remote is a way around the "
					    "mode.", NULL);

		hint = sp_cat(hint, this->capability_hint(unavailable, mode), NULL);

		return AuthorizationResult::create(
			ToolResult::create("denied", sp_fmt("required capabilities are not allowed: %s%s",
							 names, hint)),
			NULL);
	}

	/* SAFE grants neither write nor network: nothing sensitive is left to confirm. */

	if (mode == EXECUTION_MODE_SAFE)
		return AuthorizationResult::create(NULL, assessment_in->required_capabilities);

	if (mode == EXECUTION_MODE_AUTO &&
	    (kind == COMMAND_CLASSIFICATION_READ_ONLY ||
	     kind == COMMAND_CLASSIFICATION_WORKSPACE_MUTATING ||
	     kind == COMMAND_CLASSIFICATION_SHELL_COMPLEX))
		return AuthorizationResult::create(NULL, assessment_in->required_capabilities);

	/* ASK: a sensitive capability is confirmable even for a read-only command. */

	requires_confirmation =
		kind != COMMAND_CLASSIFICATION_READ_ONLY ||
		!assessment_in->required_capabilities->isdisjoint(S(sensitive_capabilities));

	if (!requires_confirmation)
		return AuthorizationResult::create(NULL, assessment_in->required_capabilities);

	if (approve) {
		bool approved = approve(approve_ctx, sp_fmt("Run: %s ?", assessment_in->command));

		if (sp_err())
			return NULL;

		if (approved)
			return AuthorizationResult::create(NULL, assessment_in->required_capabilities);
	}

	return AuthorizationResult::create(ToolResult::create("cancelled", "command was not approved"),
					NULL);
}

/**
 * @brief Creates a mutation policy.
 *
 * @param mode         Execution mode.
 * @param approve      Confirmation prompt; NULL when nothing can be confirmed.
 * @param approve_ctx  Context of approve.
 * @return The policy.
 */

ToolPolicy *ToolPolicy::create(enum execution_mode mode, command_policy_approve_fn approve,
				       void *approve_ctx)
{
	ToolPolicy *self = SP_NEW(ToolPolicy);

	self->mode = mode;
	self->approve = approve;
	self->approve_ctx = approve_ctx;

	return self;
}

/**
 * @brief Authorizes one filesystem or persistence mutation.
 *
 * @param description  Prompt shown when the mode asks.
 * @return NULL when the mutation may run; otherwise a "denied" or "cancelled"
 *         result. NULL is also returned, with a pending error, when the
 *         prompt was interrupted.
 */

ToolResult *ToolPolicy::authorize_mutation(const char *description) const
{
	if (this->mode == EXECUTION_MODE_SAFE)
		return ToolResult::create("denied", "mutations are disabled in safe mode");

	if (this->mode == EXECUTION_MODE_AUTO)
		return NULL;

	if (this->approve) {
		bool approved = this->approve(this->approve_ctx, description);

		if (sp_err())
			return NULL;

		if (approved)
			return NULL;
	}

	return ToolResult::create("cancelled", "mutation was not approved");
}
