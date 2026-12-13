/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Command classification and authorization.
 *
 * struct command_policy decides what a shell command needs and whether the
 * current mode grants it; struct tool_policy does the same for filesystem and
 * persistence mutations. Neither runs anything.
 *
 * A set of capabilities is a struct sp_set of capability values
 * ("filesystem:read", "network"...), the strings
 * tool_primitives_capability_str() gives. Such a set is shared: never modify
 * one, build another.
 *
 * Nothing here raises an error of its own. An error a collaborator leaves
 * pending (the workspace, the session scratch, the control overrides, an
 * approval callback) is propagated: where NULL or false is also a valid
 * answer, test sp_err() after the call.
 */

#ifndef HARNESS_SAFEGUARDS_COMMAND_POLICY_H
#define HARNESS_SAFEGUARDS_COMMAND_POLICY_H

#include <common/sp.h>

#include <client/harness/tool_primitives.h>

struct capability_policy;
struct tool_result;
struct workspace;

/**
 * @brief Asks the user to approve one action.
 *
 * @param ctx     Context given along with the callback.
 * @param prompt  Question to put to the user.
 * @return True when the user approves; false with a pending error when the
 *         prompt was interrupted.
 */

typedef bool (*command_policy_approve_fn)(void *ctx, const char *prompt);

/**
 * @brief What one command is and what it needs in order to run.
 */

struct command_assessment {
	const char *command;
	struct sp_strv *argv; /**< Empty for a command run as a shell script. */
	enum command_classification classification;
	const char *reason; /**< Why it is refused, or how it was read; "" by default. */
	struct sp_set *required_capabilities; /**< Capability values. */

	/**
	 * Existing host paths the command names that no declared root contains.
	 * The sandbox exposes exactly these, read-only, at their own paths; the
	 * list is what the audit trail records, so an outside read is never
	 * silent.
	 */

	struct sp_strv *host_read_paths;
};

/**
 * @brief Authorization outcome and the capabilities actually granted.
 */

struct authorization_result {
	struct tool_result *result; /**< Terminal result of a refusal; NULL when allowed. */
	struct sp_set *granted_capabilities; /**< Capability values. */
};

/**
 * @brief Conservative command classifier used before execution.
 *
 * It does not claim to sandbox programs: it says what a command needs, and
 * the sandbox's mounts are the boundary.
 */

struct command_policy {
	const struct capability_policy *capability_policy;

	/**
	 * Paths the sandbox exposes the workspace at, when they are not the
	 * /workspace literals. Set by command_policy_bind_workspace().
	 */

	struct sp_strv *mount_roots;
	struct workspace *workspace; /**< Kept so a refusal can name its roots; NULL unbound. */
};

/**
 * @brief One step of a command that only removes named objects.
 */

struct command_policy_cleanup_step {
	const char *kind; /**< "cd" (words: the directory) or "remove" (words: the objects). */
	struct sp_strv *words;
	bool recursive; /**< The objects are removed in full. */
};

/**
 * @brief One step of a command whose git commands write their repository's records.
 */

struct command_policy_git_step {
	const char *kind; /**< "cd" (words: the directory) or "git" (words: its -C directories). */
	struct sp_strv *words;
};

/**
 * @brief Authorization policy for filesystem and persistence mutations.
 */

struct tool_policy {
	enum execution_mode mode;
	command_policy_approve_fn approve; /**< NULL: nothing can be approved. */
	void *approve_ctx;
};

/**
 * @brief Lists the credential files and directories present on this machine.
 *
 * SPEAR's own under its state directory, the usual stores of a home
 * directory, and the operator-configured GitLab token file under both its
 * normalized and its resolved path.
 *
 * @return The paths, normalized, each once.
 */

struct sp_strv *command_policy_credential_paths(void);

/**
 * @brief Tells whether a path is a credential path, or lies inside one.
 *
 * @param path  Path to judge; it is normalized first.
 * @return True for a credential path or a path under one.
 */

bool command_policy_holds_credentials(const char *path);

/**
 * @brief Builds an assessment with its optional fields at their defaults.
 *
 * @param command         Command as written.
 * @param argv            Its words; NULL for none. The list is copied.
 * @param classification  What the command is.
 * @return The assessment: reason "", no capability, no host read path.
 */

struct command_assessment *command_assessment_new(const char *command,
						  const struct sp_strv *argv,
						  enum command_classification classification);

/**
 * @brief Builds an authorization outcome.
 *
 * @param result                Terminal result of a refusal; NULL when allowed.
 * @param granted_capabilities  Capability values granted; NULL for none.
 * @return The outcome.
 */

struct authorization_result *authorization_result_new(struct tool_result *result,
						      struct sp_set *granted_capabilities);

/**
 * @brief Tells whether the command may run.
 *
 * @param self  Outcome to read.
 * @return True when no terminal result was set.
 */

bool authorization_result_allowed(const struct authorization_result *self);

/**
 * @brief Programs that only read: SAFE runs them.
 *
 * The deployment's observers, declared in SPEAR_OBSERVE_COMMANDS, are part of
 * it; the variable is read once, at the first call.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_read_only_bins(void);

/**
 * @brief git subcommands that only read.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_read_only(void);

/**
 * @brief Programs that write the workspace: build tools, test runners, tee, cp.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_workspace_mutating_bins(void);

/**
 * @brief Programs judged by name: privilege, removal, shells and interpreters.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_dangerous_bins(void);

/**
 * @brief Shell builtins, which carry no capability of their own.
 *
 * @return The builtin names.
 */

const struct sp_set *command_policy_shell_builtins(void);

/**
 * @brief Programs that need the network.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_network_bins(void);

/**
 * @brief Programs that open an ssh connection.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_ssh_bins(void);

/**
 * @brief Container runtimes.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_container_bins(void);

/**
 * @brief Programs that query the GPU.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_gpu_bins(void);

/**
 * @brief git subcommands that read the network and write the workspace.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_network_write(void);

/**
 * @brief git subcommands that keep their own repository's records as they work.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_local_write(void);

/**
 * @brief git subcommands that write a remote only.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_network_only(void);

/**
 * @brief git subcommands that record a commit.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_commit(void);

/**
 * @brief git subcommands that merge.
 *
 * @return The subcommand names.
 */

const struct sp_set *command_policy_git_merge(void);

/**
 * @brief Capabilities ASK confirms even for a read-only command.
 *
 * @return The capability values.
 */

const struct sp_set *command_policy_sensitive_capabilities(void);

/**
 * @brief Programs that build or test: their output is the build's to write.
 *
 * @return The program names.
 */

const struct sp_set *command_policy_build_bins(void);

/**
 * @brief Creates a classifier bound to no workspace.
 *
 * @param capability_policy  Per-mode capability boundary; NULL for the default one.
 * @param mount_roots        Paths the sandbox exposes the workspace at; NULL for none.
 *                           The list is copied.
 * @return The classifier.
 */

struct command_policy *command_policy_new(const struct capability_policy *capability_policy,
					  const struct sp_strv *mount_roots);

/**
 * @brief Vets one absolute path that no declared root contains.
 *
 * A path that does not exist binds nothing and is not refused: the command
 * reports the missing file itself. The path is bound where the command spells
 * it, and both that spelling and what it resolves to are vetted, so a symlink
 * is no way round the checks.
 *
 * @param self     Classifier.
 * @param value    Absolute path, possibly a pattern the shell expands.
 * @param refusal  Receives why the path may not be read, or "".
 * @return The path to bind read-only; NULL when nothing is bound.
 */

const char *command_policy_outside_read_target(const struct command_policy *self,
					       const char *value, const char **refusal);

/**
 * @brief Tells whether a path lies under a workspace mount, primary or secondary.
 *
 * The /workspace literals, /dev, /proc and the session's own /tmp count as
 * inside. A path with a ".." component never does.
 *
 * @param self   Classifier.
 * @param value  Path as the command names it.
 * @return True when the path is provably inside the sandbox's own trees.
 */

bool command_policy_inside_sandbox(const struct command_policy *self, const char *value);

/**
 * @brief Teaches the classifier where a workspace's trees are mounted.
 *
 * Called on every project switch: the acceptable absolute paths change with
 * the workspace.
 *
 * @param self       Classifier.
 * @param workspace  Workspace now open; NULL forgets the previous one.
 */

void command_policy_bind_workspace(struct command_policy *self, struct workspace *workspace);

/**
 * @brief Names the trees a refused path could have been in.
 *
 * @param self  Classifier.
 * @return The workspace's own hint; before a workspace is bound, the first
 *         mount roots, or "" when there is none.
 */

const char *command_policy_boundary_hint(const struct command_policy *self);

/**
 * @brief Names what would grant the missing capabilities, or says that nothing will.
 *
 * @param self     Classifier.
 * @param missing  Capability values the current mode does not grant.
 * @param mode     Current mode.
 * @return The hint, starting with a space, to append to a refusal.
 */

char *command_policy_capability_hint(const struct command_policy *self,
				     const struct sp_set *missing, enum execution_mode mode);

/**
 * @brief Reads a command that only removes named objects.
 *
 * Anything that cannot be read literally (a variable, a glob, a substitution,
 * another program) makes the command not such a command.
 *
 * @param self     Classifier.
 * @param command  Command as written; NULL reads as "".
 * @return The steps, as struct command_policy_cleanup_step, with at least one
 *         "remove"; NULL for any other command.
 */

struct sp_vec *command_policy_cleanup_plan(const struct command_policy *self,
					   const char *command);

/**
 * @brief Drops here-document bodies before any stage or path analysis.
 *
 * A body is input data, not arguments. One fed to a shell is kept, because
 * there it is commands; a dropped body takes its closing delimiter with it.
 *
 * @param command  Command as written.
 * @return The command without the dropped bodies.
 */

char *command_policy_strip_heredoc_bodies(const char *command);

/**
 * @brief Gives the argvs one stage really runs, its launchers taken off.
 *
 * An unreadable launcher is kept as it is, so that whatever asks about builds
 * or git finds no build and no git in it.
 *
 * @param self   Classifier.
 * @param argv   Words of the stage.
 * @param depth  Nesting already unwrapped; 0 for a command as written.
 * @param raw    The stage as written, which shows its quoting; "" when unknown.
 * @return The argvs, each a struct sp_strv.
 */

struct sp_vec *command_policy_unwrapped(const struct command_policy *self,
					const struct sp_strv *argv, int64_t depth,
					const char *raw);

/**
 * @brief Gives the argv each stage of a command runs.
 *
 * Environment prefixes, reserved words and launchers are set aside; a stage
 * whose quoting does not close is skipped.
 *
 * @param self     Classifier.
 * @param command  Command as written; NULL reads as "".
 * @param depth    Nesting already unwrapped; 0 for a command as written.
 * @return The argvs in order, each a non-empty struct sp_strv.
 */

struct sp_vec *command_policy_stage_argvs(const struct command_policy *self,
					  const char *command, int64_t depth);

/**
 * @brief Tells whether a command builds or tests.
 *
 * The authority is the build's alone: every other stage must write nothing,
 * and no redirection may write into a generated tree.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @return True when the command's output is the build's to write.
 */

bool command_policy_builds(const struct command_policy *self, const char *command);

/**
 * @brief Reads the subcommand and the -C directories of a git argv.
 *
 * @param self         Classifier.
 * @param argv         Words of a git command, "git" first.
 * @param subcommand   Receives the subcommand, "" when there is none; may be NULL.
 * @param directories  Receives the -C directories in order; may be NULL.
 * @return False, the outputs untouched, when a global option sends git
 *         somewhere else or runs something of its own (-c, --git-dir,
 *         --work-tree...).
 */

bool command_policy_git_command(const struct command_policy *self, const struct sp_strv *argv,
				const char **subcommand, struct sp_strv **directories);

/**
 * @brief Tells whether a command runs a git command that writes a repository's records.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @return True when one of its stages is such a git command.
 */

bool command_policy_writes_git(const struct command_policy *self, const char *command);

/**
 * @brief Tells whether a command steers git, or a program it runs, from the environment.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @return True when it sets a GIT_ variable, HOME, PATH, an editor or the like.
 */

bool command_policy_steers_git(const struct command_policy *self, const char *command);

/**
 * @brief Says where the git commands that write their repository's records run.
 *
 * Only a command that is git's alone qualifies: every other stage reads, and
 * nothing writes a file, substitutes, defines a function, sources a script or
 * steers git. A clone writes no repository that exists, and adds no step.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @return The steps in order, as struct command_policy_git_step, possibly
 *         none; NULL when the command does not qualify.
 */

struct sp_vec *command_policy_git_writes(const struct command_policy *self,
					 const char *command);

/**
 * @brief Classifies a command and lists the capabilities it needs.
 *
 * A command without shell syntax is judged as the argv it is, against the
 * allowlists; one with shell syntax is judged stage by stage.
 *
 * @param self     Classifier.
 * @param command  Command as written; NULL or blank is refused as empty.
 * @return The assessment; a refused command is DANGEROUS with its reason.
 */

struct command_assessment *command_policy_classify(const struct command_policy *self,
						   const char *command);

/**
 * @brief Classifies a command the session terminal runs, always as a shell script.
 *
 * A simple command the argv allowlist refuses is judged again as the script
 * it is. What the shell analysis itself refuses stays refused, with its own
 * reason.
 *
 * @param self     Classifier.
 * @param command  Command as written.
 * @return The assessment.
 */

struct command_assessment *command_policy_classify_script(const struct command_policy *self,
							  const char *command);

/**
 * @brief Attaches vetted outside paths to an assessment that may run.
 *
 * No classification is changed: the paths are exposed read-only, and the
 * mount stays the write boundary.
 *
 * @param self        Classifier.
 * @param assessment  Assessment to extend; it is not modified.
 * @param host_reads  Paths to expose; NULL for none. The list is copied.
 * @return The assessment itself when there is nothing to attach or it is
 *         DANGEROUS; otherwise a copy that requires host:read and holds
 *         exactly these paths.
 */

struct command_assessment *command_policy_with_host_reads(
	const struct command_policy *self, struct command_assessment *assessment,
	const struct sp_strv *host_reads);

/**
 * @brief Gives the capabilities a mode grants.
 *
 * @param self  Classifier.
 * @param mode  Execution mode.
 * @return The capability values of that mode.
 */

struct sp_set *command_policy_available_capabilities(const struct command_policy *self,
						     enum execution_mode mode);

/**
 * @brief Grants a classified command its capabilities, or refuses it.
 *
 * ASK confirms whatever is not read-only or needs a sensitive capability.
 *
 * @param self         Classifier.
 * @param assessment   Command as classified.
 * @param mode         Execution mode.
 * @param approve      Confirmation prompt; NULL when nothing can be confirmed.
 * @param approve_ctx  Context of approve.
 * @return The outcome: the granted capabilities, or a "denied" or "cancelled"
 *         result; NULL with a pending error when the prompt was interrupted.
 */

struct authorization_result *command_policy_authorize(
	const struct command_policy *self, const struct command_assessment *assessment,
	enum execution_mode mode, command_policy_approve_fn approve, void *approve_ctx);

/**
 * @brief Creates a mutation policy.
 *
 * @param mode         Execution mode.
 * @param approve      Confirmation prompt; NULL when nothing can be confirmed.
 * @param approve_ctx  Context of approve.
 * @return The policy.
 */

struct tool_policy *tool_policy_new(enum execution_mode mode, command_policy_approve_fn approve,
				    void *approve_ctx);

/**
 * @brief Authorizes one filesystem or persistence mutation.
 *
 * @param self         Policy.
 * @param description  Prompt shown when the mode asks.
 * @return NULL when the mutation may run; otherwise a "denied" or "cancelled"
 *         result. NULL is also returned, with a pending error, when the
 *         prompt was interrupted.
 */

struct tool_result *tool_policy_authorize_mutation(const struct tool_policy *self,
						   const char *description);

#endif
