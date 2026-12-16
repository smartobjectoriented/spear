/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Command classification and authorization.
 *
 * CommandPolicy decides what a shell command needs and whether the
 * current mode grants it; ToolPolicy does the same for filesystem and
 * persistence mutations. Neither runs anything.
 *
 * A set of capabilities is a Set of capability values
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

class AuthorizationResult;
class CapabilityPolicy;
class CommandAssessment;
class CommandPolicy;
class ToolPolicy;
class ToolResult;
class Workspace;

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

class CommandAssessment {
public:
	const char *command;
	Strv *argv; /**< Empty for a command run as a shell script. */
	enum command_classification classification;
	const char *reason; /**< Why it is refused, or how it was read; "" by default. */
	Set *required_capabilities; /**< Capability values. */

	/**
	 * Existing host paths the command names that no declared root contains.
	 * The sandbox exposes exactly these, read-only, at their own paths; the
	 * list is what the audit trail records, so an outside read is never
	 * silent.
	 */

	Strv *host_read_paths;

	/**
	 * @brief Builds an assessment with its optional fields at their defaults.
	 *
	 * @param command         Command as written.
	 * @param argv            Its words; NULL for none. The list is copied.
	 * @param classification  What the command is.
	 * @return The assessment: reason "", no capability, no host read path.
	 */

	static CommandAssessment *create(const char *command, const Strv *argv,
						 enum command_classification classification);
};

/**
 * @brief Authorization outcome and the capabilities actually granted.
 */

class AuthorizationResult {
public:
	ToolResult *result; /**< Terminal result of a refusal; NULL when allowed. */
	Set *granted_capabilities; /**< Capability values. */

	/**
	 * @brief Builds an authorization outcome.
	 *
	 * @param result                Terminal result of a refusal; NULL when allowed.
	 * @param granted_capabilities  Capability values granted; NULL for none.
	 * @return The outcome.
	 */

	static AuthorizationResult *create(ToolResult *result,
						   Set *granted_capabilities);

	/**
	 * @brief Tells whether the command may run.
	 *
	 * @return True when no terminal result was set.
	 */

	bool allowed() const;
};

/**
 * @brief Conservative command classifier used before execution.
 *
 * It does not claim to sandbox programs: it says what a command needs, and
 * the sandbox's mounts are the boundary.
 */

class CommandPolicy {
public:
	const CapabilityPolicy *capability_policy;

	/**
	 * Paths the sandbox exposes the workspace at, when they are not the
	 * /workspace literals. Set by CommandPolicy::bind_workspace().
	 */

	Strv *mount_roots;
	Workspace *workspace; /**< Kept so a refusal can name its roots; NULL unbound. */

	/**
	 * @brief Lists the credential files and directories present on this machine.
	 *
	 * SPEAR's own under its state directory, the usual stores of a home
	 * directory, and the operator-configured GitLab token file under both its
	 * normalized and its resolved path.
	 *
	 * @return The paths, normalized, each once.
	 */

	static Strv *credential_paths();

	/**
	 * @brief Tells whether a path is a credential path, or lies inside one.
	 *
	 * @param path  Path to judge; it is normalized first.
	 * @return True for a credential path or a path under one.
	 */

	static bool holds_credentials(const char *path);

	/**
	 * @brief Programs that only read: SAFE runs them.
	 *
	 * The deployment's observers, declared in SPEAR_OBSERVE_COMMANDS, are part of
	 * it; the variable is read once, at the first call.
	 *
	 * @return The program names.
	 */

	static const Set *read_only_bins();

	/**
	 * @brief git subcommands that only read.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_read_only();

	/**
	 * @brief Programs that write the workspace: build tools, test runners, tee, cp.
	 *
	 * @return The program names.
	 */

	static const Set *workspace_mutating_bins();

	/**
	 * @brief Programs judged by name: privilege, removal, shells and interpreters.
	 *
	 * @return The program names.
	 */

	static const Set *dangerous_bins();

	/**
	 * @brief Shell builtins, which carry no capability of their own.
	 *
	 * @return The builtin names.
	 */

	static const Set *shell_builtins();

	/**
	 * @brief Programs that need the network.
	 *
	 * @return The program names.
	 */

	static const Set *network_bins();

	/**
	 * @brief Programs that open an ssh connection.
	 *
	 * @return The program names.
	 */

	static const Set *ssh_bins();

	/**
	 * @brief Container runtimes.
	 *
	 * @return The program names.
	 */

	static const Set *container_bins();

	/**
	 * @brief Programs that query the GPU.
	 *
	 * @return The program names.
	 */

	static const Set *gpu_bins();

	/**
	 * @brief git subcommands that read the network and write the workspace.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_network_write();

	/**
	 * @brief git subcommands that keep their own repository's records as they work.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_local_write();

	/**
	 * @brief git subcommands that write a remote only.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_network_only();

	/**
	 * @brief git subcommands that record a commit.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_commit();

	/**
	 * @brief git subcommands that merge.
	 *
	 * @return The subcommand names.
	 */

	static const Set *git_merge();

	/**
	 * @brief Capabilities ASK confirms even for a read-only command.
	 *
	 * @return The capability values.
	 */

	static const Set *sensitive_capabilities();

	/**
	 * @brief Programs that build or test: their output is the build's to write.
	 *
	 * @return The program names.
	 */

	static const Set *build_bins();

	/**
	 * @brief Creates a classifier bound to no workspace.
	 *
	 * @param capability_policy  Per-mode capability boundary; NULL for the default one.
	 * @param mount_roots        Paths the sandbox exposes the workspace at; NULL for none.
	 *                           The list is copied.
	 * @return The classifier.
	 */

	static CommandPolicy *create(const CapabilityPolicy *capability_policy,
					     const Strv *mount_roots);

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

	const char *outside_read_target(const char *value, const char **refusal) const;

	/**
	 * @brief Tells whether a path lies under a workspace mount, primary or secondary.
	 *
	 * The /workspace literals, /dev, /proc and the session's own /tmp count as
	 * inside. A path with a ".." component never does.
	 *
	 * @param value  Path as the command names it.
	 * @return True when the path is provably inside the sandbox's own trees.
	 */

	bool inside_sandbox(const char *value) const;

	/**
	 * @brief Teaches the classifier where a workspace's trees are mounted.
	 *
	 * Called on every project switch: the acceptable absolute paths change with
	 * the workspace.
	 *
	 * @param workspace  Workspace now open; NULL forgets the previous one.
	 */

	void bind_workspace(Workspace *workspace);

	/**
	 * @brief Names the trees a refused path could have been in.
	 *
	 * @return The workspace's own hint; before a workspace is bound, the first
	 *         mount roots, or "" when there is none.
	 */

	const char *boundary_hint() const;

	/**
	 * @brief Names what would grant the missing capabilities, or says that nothing will.
	 *
	 * @param missing  Capability values the current mode does not grant.
	 * @param mode     Current mode.
	 * @return The hint, starting with a space, to append to a refusal.
	 */

	char *capability_hint(const Set *missing, enum execution_mode mode) const;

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

	Vec *cleanup_plan(const char *command) const;

	/**
	 * @brief Drops here-document bodies before any stage or path analysis.
	 *
	 * A body is input data, not arguments. One fed to a shell is kept, because
	 * there it is commands; a dropped body takes its closing delimiter with it.
	 *
	 * @param command  Command as written.
	 * @return The command without the dropped bodies.
	 */

	static char *strip_heredoc_bodies(const char *command);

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

	Vec *unwrapped(const Strv *argv, int64_t depth, const char *raw) const;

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

	Vec *stage_argvs(const char *command, int64_t depth) const;

	/**
	 * @brief Tells whether a command builds or tests.
	 *
	 * The authority is the build's alone: every other stage must write nothing,
	 * and no redirection may write into a generated tree.
	 *
	 * @param command  Command as written.
	 * @return True when the command's output is the build's to write.
	 */

	bool builds(const char *command) const;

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

	bool git_command(const Strv *argv, const char **subcommand,
			 Strv **directories) const;

	/**
	 * @brief Tells whether a command runs a git command that writes a repository's records.
	 *
	 * @param command  Command as written.
	 * @return True when one of its stages is such a git command.
	 */

	bool writes_git(const char *command) const;

	/**
	 * @brief Tells whether a command steers git, or a program it runs, from the environment.
	 *
	 * @param command  Command as written.
	 * @return True when it sets a GIT_ variable, HOME, PATH, an editor or the like.
	 */

	bool steers_git(const char *command) const;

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

	Vec *git_writes(const char *command) const;

	/**
	 * @brief Classifies a command and lists the capabilities it needs.
	 *
	 * A command without shell syntax is judged as the argv it is, against the
	 * allowlists; one with shell syntax is judged stage by stage.
	 *
	 * @param command  Command as written; NULL or blank is refused as empty.
	 * @return The assessment; a refused command is DANGEROUS with its reason.
	 */

	CommandAssessment *classify(const char *command) const;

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

	CommandAssessment *classify_script(const char *command) const;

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

	CommandAssessment *with_host_reads(CommandAssessment *assessment,
						   const Strv *host_reads) const;

	/**
	 * @brief Gives the capabilities a mode grants.
	 *
	 * @param mode  Execution mode.
	 * @return The capability values of that mode.
	 */

	Set *available_capabilities(enum execution_mode mode) const;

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

	AuthorizationResult *authorize(const CommandAssessment *assessment,
					       enum execution_mode mode,
					       command_policy_approve_fn approve,
					       void *approve_ctx) const;
};

/**
 * @brief One step of a command that only removes named objects.
 */

struct command_policy_cleanup_step {
	const char *kind; /**< "cd" (words: the directory) or "remove" (words: the objects). */
	Strv *words;
	bool recursive; /**< The objects are removed in full. */
};

/**
 * @brief One step of a command whose git commands write their repository's records.
 */

struct command_policy_git_step {
	const char *kind; /**< "cd" (words: the directory) or "git" (words: its -C directories). */
	Strv *words;
};

/**
 * @brief Authorization policy for filesystem and persistence mutations.
 */

class ToolPolicy {
public:
	enum execution_mode mode;
	command_policy_approve_fn approve; /**< NULL: nothing can be approved. */
	void *approve_ctx;

	/**
	 * @brief Creates a mutation policy.
	 *
	 * @param mode         Execution mode.
	 * @param approve      Confirmation prompt; NULL when nothing can be confirmed.
	 * @param approve_ctx  Context of approve.
	 * @return The policy.
	 */

	static ToolPolicy *create(enum execution_mode mode,
					  command_policy_approve_fn approve, void *approve_ctx);

	/**
	 * @brief Authorizes one filesystem or persistence mutation.
	 *
	 * @param description  Prompt shown when the mode asks.
	 * @return NULL when the mutation may run; otherwise a "denied" or "cancelled"
	 *         result. NULL is also returned, with a pending error, when the
	 *         prompt was interrupted.
	 */

	ToolResult *authorize_mutation(const char *description) const;
};

#endif
