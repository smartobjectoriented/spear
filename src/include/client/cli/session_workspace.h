/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The session's workspace: bound project, mode, policy, file primitives.
 *
 * The module holds the state of the one session a process runs: which project
 * is bound, where the tools run, under which execution mode. That state is
 * read through accessors, which bind it on first use.
 */

#ifndef CLI_SESSION_WORKSPACE_H
#define CLI_SESSION_WORKSPACE_H

#include <common/sp.h>

#include <client/harness/tool_primitives.h>

struct agent_context;
struct cancellation_token;
struct capability_policy;
struct command_policy;
struct mutation_outcome;
struct tool_execution_context;
struct tool_result;
struct tool_result_envelope;
struct tool_runtime_command_runner;
struct workspace;

/**
 * @brief Binds the state of the session, once.
 *
 * Validates SPEAR_SESSION, binds the current directory as an ad hoc project,
 * derives the execution mode and the capability policy from the program's
 * arguments, and creates the command policy and the command runner. Every
 * function of the module calls it on first use; a program calls it at start
 * to fail before anything else runs.
 *
 * @return 0, or -1 with a pending error.
 * @exception SystemExit when SPEAR_SESSION does not name a conversation.
 */

int session_workspace_init(void);

/**
 * @brief Where the sandbox shows the current workspace to a shell command.
 *
 * Asked of the sandbox rather than assumed, so what the prompt tells the
 * model and what a command sees cannot disagree.
 *
 * @return The mount path.
 */

const char *session_workspace_sandbox_mount(void);

/**
 * @brief The boundary every filesystem tool path must stay within.
 *
 * @return The workspace; NULL before a project is bound.
 */

struct workspace *session_workspace_workspace(void);

/**
 * @brief Replaces the session's workspace.
 *
 * @param workspace  New workspace; may be NULL.
 */

void session_workspace_set_workspace(struct workspace *workspace);

/**
 * @brief Names the other writable trees and the one way to address them.
 *
 * @return A sentence for the prompt, with its leading space; "" when the
 *         workspace has a single root.
 */

char *session_workspace_extra_roots_note(void);

/**
 * @brief Finds the build tree a directory sits in.
 *
 * A component is not buildable on its own: its build entry points live in the
 * umbrella above it. The tree is recognised by those entry points, not by its
 * name.
 *
 * @param start  Directory to walk up from.
 * @return The tree's root, or NULL when there is none up to the home directory.
 */

const char *session_workspace_enclosing_build_tree(const char *start);

/**
 * @brief The registered corpora, as additional writable roots.
 *
 * @return Their paths, in registry order.
 */

struct sp_strv *session_workspace_corpus_roots(void);

/**
 * @brief Binds everything that depends on the project.
 *
 * Two roots are kept apart: the corpus root is the registered tree the index,
 * the history and the memories belong to, while the tools always run in the
 * current directory, so an edit can never touch another checkout.
 *
 * @param spec  The project, a dict with "name", "path" and "kind", and the
 *              optional keys of a registry entry.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when a required key is missing.
 */

int session_workspace_set_project(const sp_val *spec);

/**
 * @brief The specification the bound project was resolved to.
 *
 * Kept because it is not always in the registry: an umbrella session is
 * synthesised from what sits under the current directory.
 *
 * @return A dict; empty before a project is bound.
 */

sp_val *session_workspace_project_spec(void);

/**
 * @brief Replaces the bound project's specification.
 *
 * @param spec  New specification, a dict.
 */

void session_workspace_set_project_spec(sp_val *spec);

/**
 * @brief Name of the bound project.
 *
 * @return The name.
 */

const char *session_workspace_project(void);

/**
 * @brief Replaces the name of the bound project, and nothing derived from it.
 *
 * @param name  New name.
 */

void session_workspace_set_project_name(const char *name);

/**
 * @brief Where the tools run: the directory the session was launched in.
 *
 * @return Its real path.
 */

const char *session_workspace_project_root(void);

/**
 * @brief Replaces the directory the tools run in.
 *
 * @param path  New root.
 */

void session_workspace_set_project_root(const char *path);

/**
 * @brief The registered tree the index, the history and the memories belong to.
 *
 * @return Its real path.
 */

const char *session_workspace_corpus_root(void);

/**
 * @brief Kind of the bound project, as its specification states it.
 *
 * @return The kind.
 */

const char *session_workspace_project_kind(void);

/**
 * @brief Name of the retrieval collection of the bound corpus.
 *
 * @return The name the specification gives, else one derived from the corpus root.
 */

const char *session_workspace_collection_name(void);

/**
 * @brief File the current conversation keeps its history in.
 *
 * @return Its path.
 */

const char *session_workspace_history_file(void);

/**
 * @brief Replaces the history file, when the session changes conversation.
 *
 * @param path  New path.
 */

void session_workspace_set_history_file(const char *path);

/**
 * @brief History file of the corpus's default conversation.
 *
 * @return Its path.
 */

const char *session_workspace_default_history_file(void);

/**
 * @brief File the bound corpus keeps its memories in.
 *
 * @return Its path; the one SPEAR_MEMORIES_FILE names when it is set.
 */

const char *session_workspace_memories_file(void);

/**
 * @brief Replaces the memories file.
 *
 * @param path  New path.
 */

void session_workspace_set_memories_file(const char *path);

/**
 * @brief The conversation this process holds.
 *
 * @return Its name; NULL for the corpus's default one.
 */

const char *session_workspace_conversation(void);

/**
 * @brief Replaces the conversation this process holds.
 *
 * @param name  New name; NULL for the default one.
 */

void session_workspace_set_conversation(const char *name);

/**
 * @brief Maps the permission flags onto the execution modes.
 *
 * The last flag wins; safe without any.
 *
 * @param argv  Program arguments.
 * @return The mode.
 */

enum execution_mode session_workspace_execution_mode_from_argv(const struct sp_strv *argv);

/**
 * @brief Applies the capability restriction flag, `--no-network`.
 *
 * @param argv  Program arguments.
 * @return The default capability policy, without the network when asked.
 */

struct capability_policy *session_workspace_capability_policy_from_argv(const struct sp_strv *argv);

/**
 * @brief Execution mode of the session.
 *
 * @return The mode.
 */

enum execution_mode session_workspace_execution_mode(void);

/**
 * @brief Replaces the execution mode of the session.
 *
 * @param mode  New mode.
 */

void session_workspace_set_execution_mode(enum execution_mode mode);

/**
 * @brief Capability policy of the session.
 *
 * @return The policy.
 */

struct capability_policy *session_workspace_capability_policy(void);

/**
 * @brief Whether the session was launched in auto mode.
 *
 * A display flag only: decisions read the execution mode.
 *
 * @return True when it was.
 */

bool session_workspace_bypass_permissions(void);

/**
 * @brief Resolves a filesystem tool path inside the workspace.
 *
 * @param path  Path as the tool received it; surrounding blanks and quotes are dropped.
 * @return The resolved path; NULL with a pending error.
 * @exception PathPolicyError when the path leaves the workspace.
 */

const char *session_workspace_resolve_path(const char *path);

/**
 * @brief Vets a read beyond the declared trees.
 *
 * Such a read happens on this side of the sandbox, where no mask hides a
 * credential, so a directory holding one is refused whole.
 *
 * @param path  Path as the tool received it.
 * @return The path the read reaches; NULL when the path is not absolute, or
 *         with a pending error.
 * @exception PathPolicyError when the read is refused.
 */

const char *session_workspace_outside_read(const char *path);

/**
 * @brief Asks the operator to approve an action, as the execution mode allows.
 *
 * Auto mode accepts and says so, safe mode refuses without asking. The answer
 * typed is kept out of the input history.
 *
 * @param prompt  The question.
 * @return True when approved.
 */

bool session_workspace_confirm(const char *prompt);

/**
 * @brief The categorical refusal of safe mode, before any check on the content.
 *
 * In safe mode no approval is coming, so a refusal about the content would
 * answer a question nobody can reach.
 *
 * @param action  Name of the action, as the refusal words it.
 * @return The refusal; NULL when the mode permits mutation at all.
 */

char *session_workspace_safe_mode_refusal(const char *action);

/**
 * @brief Tells whether this turn may change the tree at all.
 *
 * Asked before anything is proposed: a turn told not to modify anything, or a
 * session in safe mode, must not turn model output into a mutation attempt.
 *
 * @param agent_context  Context of the turn; may be NULL.
 * @return False for a read-only turn and in safe mode.
 */

bool session_workspace_mutation_permitted(const struct agent_context *agent_context);

/**
 * @brief Authorises a mutation and audits every rejected or cancelled attempt.
 *
 * @param prompt   The question put to the operator in ask mode.
 * @param action   Name of the action, for the audit trail.
 * @param paths    Paths it would change; may be NULL.
 * @param command  Command it would run, or NULL.
 * @return The refusal; NULL when the mutation may proceed.
 */

struct tool_result *session_workspace_authorize_mutation(const char *prompt, const char *action,
							 const struct sp_strv *paths,
							 const char *command);

/**
 * @brief Records the outcome of an authorised mutation attempt, metadata only.
 *
 * @param action       Name of the action.
 * @param result_text  What the tool answered; its prefix gives the status.
 * @param paths        Paths concerned; may be NULL.
 * @param command      Command concerned, or NULL.
 */

void session_workspace_audit_mutation_result(const char *action, const char *result_text,
					     const struct sp_strv *paths, const char *command);

/**
 * @brief Records a mutation rejected before authorisation, such as a bad path.
 *
 * @param action   Name of the action.
 * @param summary  Why; cut to 500 characters.
 * @param paths    Paths concerned; may be NULL.
 */

void session_workspace_audit_rejected_mutation(const char *action, const char *summary,
					       const struct sp_strv *paths);

/**
 * @brief Router refusals that are mutation denials and belong in the mutation trail.
 *
 * Named rather than inferred from the status: a denied envelope may be a role
 * refusal or a repeat suppression, which are not mutations.
 *
 * @return The error categories.
 */

const struct sp_set *session_workspace_router_mutation_denials(void);

/**
 * @brief Prints one line for a call the router refused before any handler saw it.
 *
 * Such a refusal happens before dispatch, so nothing else shows it to the
 * operator.
 *
 * @param name      Name of the tool.
 * @param envelope  The router's answer.
 * @return True when something was printed.
 */

bool session_workspace_announce_router_refusal(const char *name,
					       const struct tool_result_envelope *envelope);

/**
 * @brief Records a mutation the policy refused before it was ever proposed.
 *
 * Kept apart from a malformed request: the two call for different responses
 * from whoever reads the trail.
 *
 * @param action   Name of the action.
 * @param summary  Why; cut to 500 characters.
 * @param paths    Paths concerned; may be NULL.
 */

void session_workspace_audit_denied_mutation(const char *action, const char *summary,
					     const struct sp_strv *paths);

/**
 * @brief Resolves a file name or a partial path to a file of the workspace.
 *
 * Falls back to a walk of the primary root, where the candidate whose path
 * contains the name wins.
 *
 * @param name  Name or partial path.
 * @return The file's path; NULL when there is none.
 */

const char *session_workspace_find_file(const char *name);

/**
 * @brief Reads a file of the workspace for the model.
 *
 * @param path  Name or partial path.
 * @return The content under a header naming the file, truncated past 15000
 *         characters, or a text starting with "ERROR:"; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *session_workspace_read_file(const char *path);

/**
 * @brief Exit status of a pipeline whose reader closed the pipe early.
 *
 * `find . | head -5` ends that way by design, so this status is not reported
 * as a failure.
 */

#define SESSION_WORKSPACE_SIGPIPE_EXIT 141

/**
 * @brief Decides where a terminal command starts.
 *
 * The session's directory is carried from one command to the next, but the
 * sandbox is built anew for each. A directory outside the trees is bound
 * read-only; one that is gone, or that no read may reach, gives way to the
 * workspace root.
 *
 * @param cwd    Directory the session is in; may be NULL or "".
 * @param bind   Receives a path to bind for the command, or NULL.
 * @param moved  Receives why the start differs from `cwd`; "" when it does not.
 * @return Where the command starts.
 */

const char *session_workspace_session_start(const char *cwd, const char **bind,
					    const char **moved);

/**
 * @brief Optional arguments of session_workspace_run_cmd_result().
 */

struct session_workspace_run_cmd_result_opts {
	bool need_confirm;                         /**< Stated by callers; the policy decides. */
	struct cancellation_token *cancellation;   /**< NULL: cannot be cancelled. */
	const enum execution_mode *execution_mode; /**< NULL: the session's mode. */
	const char *exec_cmd;           /**< Script run in place of the command, or NULL. */
	int64_t timeout;                /**< Seconds; 0 for the sandbox's default. */
	int64_t output_chars;           /**< Output to keep; 0 for the sandbox's default. */
	const char *cwd;                /**< Where the command starts, or NULL. */
	const char *restriction_kind;   /**< The turn's own limit: "request", "gate" or "role". */
	const char *restriction_reason; /**< Why the turn set it. */
	sp_val *effects;                /**< A dict that receives "written", or NULL. */
};

/**
 * @brief Runs a shell command through classification, authorisation and the sandbox.
 *
 * The command is what is classified and authorised. `exec_cmd`, when given,
 * runs in its place: the same command inside a script the harness built,
 * judged as the script it runs in. `effects` receives under "written" a list
 * of [stage, file] pairs for the files the command names as written and did
 * change, when they could all be named and looked at.
 *
 * @param cmd   The command.
 * @param opts  Optional arguments; NULL for the defaults.
 * @return The structured result, a refusal included; NULL with a pending error.
 */

struct tool_result *
session_workspace_run_cmd_result(const char *cmd,
				 const struct session_workspace_run_cmd_result_opts *opts);

/**
 * @brief Renders a command result as the text the model and the operator read.
 *
 * @param result  The result.
 * @return Output, then error output, then the exit status when it is a failure.
 */

char *session_workspace_command_result_text(const struct tool_result *result);

/**
 * @brief Runs a shell command and renders its result as text.
 *
 * @param cmd           The command.
 * @param need_confirm  Stated by callers; the policy decides.
 * @return The text; NULL with a pending error.
 */

char *session_workspace_run_cmd(const char *cmd, bool need_confirm);

/**
 * @brief Replaces one occurrence of a text in a file of the workspace.
 *
 * An exact match is tried first, then one that ignores indentation, so a
 * model that writes spaces can edit a file indented with tabs. Success rests
 * on reading the file back, not on the write call.
 *
 * @param path               Name or partial path of the file.
 * @param old_text           Existing text, which must identify one place.
 * @param new_text           Its replacement.
 * @param execution_context  Context of the tool call, for the checkpoint; may be NULL.
 * @return A text starting with "OK:", "ERROR:" or "CANCELLED"; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *session_workspace_edit_file(const char *path, const char *old_text, const char *new_text,
				  struct tool_execution_context *execution_context);

/**
 * @brief Whose copyright headers this deployment may rewrite.
 *
 * @return Names and mail domains from SPEAR_COPYRIGHT_OWNERS, lower case;
 *         empty when unset, which treats every existing header as third-party.
 */

const struct sp_strv *session_workspace_copyright_owners(void);

/**
 * @brief Puts a third-party copyright header back after a full rewrite.
 *
 * Only a header that belongs to this deployment may be rewritten.
 *
 * @param old   Content of the file before.
 * @param new_  Content proposed.
 * @return `new_`, or `new_` under the original header.
 */

const char *session_workspace_preserve_third_party_header(const char *old, const char *new_);

/**
 * @brief Programs that only read.
 *
 * @return Their names.
 */

const struct sp_set *session_workspace_readonly_bins(void);

/**
 * @brief Subcommands of git that only read.
 *
 * @return Their names.
 */

const struct sp_set *session_workspace_git_readonly(void);

/**
 * @brief Command policy of the session.
 *
 * @return The policy, bound to the workspace.
 */

struct command_policy *session_workspace_command_policy(void);

/**
 * @brief Command runner of the session, with its sandbox.
 *
 * @return The runner.
 */

struct tool_runtime_command_runner *session_workspace_command_runner(void);

/**
 * @brief Replaces the command runner of the session.
 *
 * @param runner  New runner; may be NULL.
 */

void session_workspace_set_command_runner(struct tool_runtime_command_runner *runner);

/**
 * @brief Tells whether every stage of a pipeline is a known read-only command.
 *
 * Any redirection or substitution makes it false.
 *
 * @param cmd  The command.
 * @return True when it only reads.
 */

bool session_workspace_is_readonly_cmd(const char *cmd);

/**
 * @brief Applies a unified diff to a file of the workspace.
 *
 * Tolerant: removes the indentation of a wrapped diff, tries `patch` with
 * fuzz, then `git apply --recount`, which repairs wrong hunk line numbers.
 *
 * @param fpath      The file.
 * @param diff_text  The diff.
 * @return A text starting with "OK:" or "ERROR:".
 */

char *session_workspace_apply_unified_diff(const char *fpath, const char *diff_text);

/**
 * @brief Tells whether a path lies in a snapshot copy, never to be written into.
 *
 * @param p  Path.
 * @return True when it does.
 */

bool session_workspace_is_excluded_path(const char *p);

/**
 * @brief Captures a file in the turn's checkpoint, right before it is changed.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param path     The file.
 * @return False when the capture failed: the caller must not mutate, because
 *         the change could not be undone. True without a checkpoint.
 */

bool session_workspace_capture_checkpoint_path(struct tool_execution_context *context,
					       const char *path);

/**
 * @brief Drops this turn's cached command output after something wrote a file.
 *
 * After a mutation a cached read is a lie the model cannot detect. Only the
 * command results go; the sentinels stay.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param keep     Key of a result to keep, or NULL.
 */

void session_workspace_forget_cached_reads(struct tool_execution_context *context,
					   const char *keep);

/**
 * @brief Records that a file just changed: checkpoint it, forget stale reads.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param path     The file.
 * @return False when the checkpoint refused to record the observed effect,
 *         which the caller must surface as a recovery failure.
 */

bool session_workspace_record_mutation(struct tool_execution_context *context, const char *path);

/**
 * @brief What the model reads when the filesystem did not do what was asked.
 *
 * `{verb}` and `{detail}` stand for the action and for what was observed.
 */

#define SESSION_WORKSPACE_VERIFICATION_REFUSAL                                 \
	"ERROR: {verb} could not be verified on disk ({detail}). "             \
	"Nothing may be reported as changed that was not observed."

/**
 * @brief Records and audits an observed effect of an action on a path.
 *
 * The checkpoint and the read caches follow the observation, not the verdict:
 * a partial or unverified mutation that was seen to change the file still
 * invalidates the turn's reads and still lands in the checkpoint.
 *
 * @param context          Context of the tool call; may be NULL.
 * @param action           Name of the action.
 * @param path             Path it acted on.
 * @param outcome          What was observed.
 * @param invalidate_only  The checkpoint does not hold the target: only empty
 *                         the stale reads.
 * @return The outcome, marked as a recovery failure when the checkpoint
 *         could not record an observed change.
 */

struct mutation_outcome *session_workspace_record_effect(struct tool_execution_context *context,
							 const char *action, const char *path,
							 struct mutation_outcome *outcome,
							 bool invalidate_only);

/**
 * @brief What the model reads when a change landed and the checkpoint could not record it.
 *
 * `{verb}` and `{detail}` stand for the action and for what was observed.
 */

#define SESSION_WORKSPACE_RECOVERY_REFUSAL                                             \
	"ERROR: {verb} landed on disk ({detail}), but the checkpoint could not "       \
	"record it: /undo does NOT hold the file's previous content. The change "      \
	"cannot be reported as a verified completion."

/**
 * @brief Words one outcome for the model.
 *
 * @param outcome  What was observed.
 * @param verb     The action, as the text names it.
 * @param success  The line for a change that was observed and recorded.
 * @param ok       Receives whether the outcome counts as a success.
 * @return The text.
 */

char *session_workspace_mutation_text(const struct mutation_outcome *outcome, const char *verb,
				      const char *success, bool *ok);

/**
 * @brief Performs the real I/O of a write or of a deletion.
 *
 * @param ctx  The caller's state.
 * @return 0, or -1 with a pending error.
 */

typedef int (*session_workspace_raw_fn)(void *ctx);

/**
 * @brief Applies a change whose resulting bytes are not known in advance.
 *
 * @param ctx  The caller's state.
 * @return The applier's own failure text; NULL or "" when it has none.
 */

typedef const char *(*session_workspace_raw_change_fn)(void *ctx);

/**
 * @brief The boundary for one file write: verify on disk, then record and audit.
 *
 * @param context    Context of the tool call; may be NULL.
 * @param action     Name of the action.
 * @param path       The file.
 * @param intended   The exact text the file must hold; NULL when only
 *                   observation counts.
 * @param raw_write  Performs the write.
 * @param ctx        Passed to `raw_write`.
 * @param verb       The action, as the text names it; NULL for "write".
 * @param success    The line for a verified write; NULL for the usual one.
 * @param ok         Receives whether the write counts as a success.
 * @param outcome    Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_write(struct tool_execution_context *context, const char *action,
				     const char *path, const char *intended,
				     session_workspace_raw_fn raw_write, void *ctx,
				     const char *verb, const char *success, bool *ok,
				     struct mutation_outcome **outcome);

/**
 * @brief The same for intended content given as exact bytes.
 *
 * @param context    Context of the tool call; may be NULL.
 * @param action     Name of the action.
 * @param path       The file.
 * @param intended   The exact bytes the file must hold; NULL when only
 *                   observation counts.
 * @param raw_write  Performs the write.
 * @param ctx        Passed to `raw_write`.
 * @param verb       The action, as the text names it; NULL for "write".
 * @param success    The line for a verified write; NULL for the usual one.
 * @param ok         Receives whether the write counts as a success.
 * @param outcome    Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_write_bytes(struct tool_execution_context *context,
					   const char *action, const char *path,
					   const struct sp_bytes *intended,
					   session_workspace_raw_fn raw_write, void *ctx,
					   const char *verb, const char *success, bool *ok,
					   struct mutation_outcome **outcome);

/**
 * @brief The boundary for one deletion: verify the absence, then record and audit.
 *
 * @param context          Context of the tool call; may be NULL.
 * @param action           Name of the action.
 * @param path             The path to delete.
 * @param raw_delete       Performs the deletion.
 * @param ctx              Passed to `raw_delete`.
 * @param verb             The action, as the text names it; NULL for "delete".
 * @param tree             A recursive removal, whose failure can be partial.
 * @param invalidate_only  The checkpoint does not hold the target.
 * @param ok               Receives whether the deletion counts as a success.
 * @param outcome          Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_delete(struct tool_execution_context *context, const char *action,
				      const char *path, session_workspace_raw_fn raw_delete,
				      void *ctx, const char *verb, bool tree,
				      bool invalidate_only, bool *ok,
				      struct mutation_outcome **outcome);

/**
 * @brief The boundary for a mutation whose intended bytes are unknown.
 *
 * The observed change is the only claim success may rest on.
 *
 * @param context  Context of the tool call; may be NULL.
 * @param action   Name of the action.
 * @param path     The file.
 * @param raw      Applies the change.
 * @param ctx      Passed to `raw`.
 * @param verb     The action, as the text names it; NULL for "apply".
 * @param success  The line for an observed change; NULL for the usual one.
 * @param ok       Receives whether the change counts as a success.
 * @param outcome  Receives what was observed.
 * @return The text for the model; NULL with a pending error.
 */

char *session_workspace_verify_change(struct tool_execution_context *context, const char *action,
				      const char *path, session_workspace_raw_change_fn raw,
				      void *ctx, const char *verb, const char *success, bool *ok,
				      struct mutation_outcome **outcome);

#endif
