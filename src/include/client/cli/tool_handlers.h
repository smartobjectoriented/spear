/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The concrete tool handlers the registry routes to, and their bookkeeping.
 *
 * Every handler takes the execution context of the call and the call's
 * arguments (a dict), shows what it does on the terminal, and returns the
 * result in the router's shape. A handler returns NULL only with a pending
 * error, when something outside its own refusals failed.
 */

#ifndef CLI_TOOL_HANDLERS_H
#define CLI_TOOL_HANDLERS_H

#include <common/sp.h>

#include <client/harness/tool_router.h>

class ToolExecutionContext;
class ToolHandlerResult;
class MutationOutcome;
class GitlabMrClient;
class GithubMrClient;

/**
 * @brief Searches the web through the harness provider and formats the hits.
 *
 * The layout is a contract with the terminal's source list, which parses the
 * numbered lines.
 *
 * @param query        What to search for.
 * @param max_results  Upper bound on the hits; 6 unless the caller needs another.
 * @return The formatted results, "(no results)", or "ERROR web search: ..."
 *         when the provider failed; NULL with a pending error otherwise.
 */

char *tool_handlers_web_search(const char *query, int64_t max_results);

/*
 * Reserved keys of the per-turn cache. Every other key of that dict is a
 * command string, so each reserved key starts with the byte 0x01, which no
 * command starts with. Clearing the cached command results must leave the keys
 * that start with that byte in place.
 */

/**
 * @brief Cache key of the files whose content the model has seen this turn.
 *
 * The value is a SPV_PTR tagged "sp_set" holding the real paths.
 */

#define TOOL_HANDLERS_READ_PATHS "\001tool_handlers.READ_PATHS"

/**
 * @brief Cache key of the commands the policy refused this turn.
 *
 * Kept apart from the result cache because a refusal never ran. The value is
 * a SPV_PTR tagged "sp_set" holding the command strings.
 */

#define TOOL_HANDLERS_DENIED_COMMANDS "\001tool_handlers.DENIED_COMMANDS"

/**
 * @brief Cache key of the blocks of source this turn has already been shown.
 *
 * The value is a dict from block to a two-item list: the mutation generation
 * the block was read at, and the tool call id that showed it (or None).
 */

#define TOOL_HANDLERS_REGIONS_READ "\001tool_handlers.REGIONS_READ"

/**
 * @brief The commands that put a file's content in front of the model.
 *
 * `ls` and `stat` are deliberately absent: knowing a file exists is not
 * knowing what is in it.
 *
 * @return The set of program names; shared, not to be modified.
 */

const Set *tool_handlers_content_reading_bins(void);

/**
 * @brief Gives the observed effect of one mutation as structured metadata.
 *
 * The keys are mutation_effect, mutation_path, mutation_observed,
 * mutation_recovery_failed and, when there is one, mutation_detail (its first
 * 240 characters).
 *
 * @param outcome  What the mutation boundary observed.
 * @return A new dict.
 */

sp_val *tool_handlers_effect_metadata(const MutationOutcome *outcome);

/**
 * @brief Optional arguments of tool_handlers_classified_handler_result().
 */

struct tool_handlers_classified_opts {
	bool mutation;				/**< The call changed something. */
	const Strv *affected_paths;	/**< NULL: none. */
	const Strv *read_paths;	/**< NULL: none. */
	sp_val *metadata;			/**< A dict; NULL: empty. */
	bool has_status;			/**< false: the status is read from the text. */
	enum tool_result_status status;		/**< Used when has_status is set. */
	sp_val *exit_code;			/**< An int or NULL; used when has_status is set. */
};

/**
 * @brief Builds a handler result from the text a handler produced.
 *
 * With a stated status the caller's verdict stands. Without one the status and
 * the exit code are read from the text: a leading CANCELLED or ERROR, an
 * "(exit N)" marker, a leading "(ALREADY EXECUTED". A result that is neither
 * ok nor cached carries no mutation and no paths, and its first line becomes
 * the error summary.
 *
 * @param text  What the model is to read.
 * @param opts  NULL for the defaults (no mutation, no paths, no metadata, no status).
 * @return The result.
 */

ToolHandlerResult *
tool_handlers_classified_handler_result(const char *text,
					const struct tool_handlers_classified_opts *opts);

/**
 * @brief Names a path the way results and audit records show it.
 *
 * @param path  An absolute or workspace-relative path.
 * @return The path relative to the workspace, the path itself when the session
 *         has no workspace, or "[workspace-path]" when it cannot be expressed.
 */

char *tool_handlers_workspace_label(const char *path);

/**
 * @brief Runs one shell command for the model: the only registered command boundary.
 *
 * Answers from the turn's cache when the command already ran or was already
 * refused, answers with a note when the lines it would read are already in
 * evidence, and otherwise runs it under the turn's restriction, records what
 * it read and wrote, and forgets the cached reads a write made stale.
 *
 * @param context  Execution context of the call.
 * @param command  The command line.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_command(ToolExecutionContext *context,
							     const char *command);

/**
 * @brief Handles edit_file: a targeted replacement, or a unified diff to apply.
 *
 * @param context  Execution context of the call.
 * @param args     path, old_text, new_text, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_edit_file(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles append_file: adds lines at the end of an existing file.
 *
 * @param context  Execution context of the call.
 * @param args     path, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_append_file(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Finds the symbolic link a path names, inside the workspace.
 *
 * Resolving a path follows its links, so deleting through the resolved path
 * would remove what the link points to. The directory holding the link is what
 * the workspace policy judges; the link itself is what goes.
 *
 * @param path  The path as the model wrote it; surrounding blanks and quotes are dropped.
 * @return The link's own path, or NULL when the path is empty or names no
 *         link: test sp_err() to tell that from a failure.
 * @exception PathPolicyError when the directory holding it is outside the workspace.
 */

char *tool_handlers_named_link(const char *path);

/**
 * @brief Handles delete_file: removes a file, a link, or a tree the session created.
 *
 * The file is captured by the checkpoint first, so the deletion can be undone;
 * success is the path's observed absence.
 *
 * @param context  Execution context of the call.
 * @param args     path, reason.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_delete_file(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles write_file: creates a file or replaces one read this turn.
 *
 * Content that is a unified diff for an existing file is applied as a patch.
 * Success is the intended bytes read back from disk.
 *
 * @param context  Execution context of the call.
 * @param args     path, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_write_file(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles remember: proposes a note as workspace knowledge.
 *
 * @param context  Execution context of the call.
 * @param args     note.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_remember(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles save_skill: stores a reusable procedure in the library.
 *
 * @param context  Execution context of the call.
 * @param args     name, content, description.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_save_skill(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles search_history: searches the archived conversations.
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_history(ToolExecutionContext *context,
					const sp_val *args);

/**
 * @brief Cache key of the turn's lifecycle ledger.
 *
 * A reserved key because writing does not make the phase a turn has reached
 * stale. The value is a SPV_PTR tagged "work_phase_ledger".
 */

#define TOOL_HANDLERS_WORK_PHASE "\001tool_handlers.WORK_PHASE"

/**
 * @brief Says why this turn's commands run without workspace write.
 *
 * The reason is what a refusal quotes, so that it never blames the launch
 * mode for a turn's own limit.
 *
 * @param context  Execution context of the turn.
 * @param kind     Receives "role", "request" or "gate", or "" when nothing
 *                 restricts the turn and the session's mode decides.
 * @param reason   Receives the sentence a refusal quotes, "" with an empty kind.
 * @return 0, or -1 with a pending error when the write gate raised.
 */

int tool_handlers_turn_restriction(ToolExecutionContext *context, const char **kind,
				   const char **reason);

/**
 * @brief Tells whether the turn's lifecycle is still holding the writes back.
 *
 * Asks the gate the general question, with no path: is any planned change
 * ready to be made?
 *
 * @param context  Execution context of the turn.
 * @return false when the turn has no gate or the gate allows writing; false
 *         with a pending error when the gate raised.
 */

bool tool_handlers_write_gate_closed(ToolExecutionContext *context);

/**
 * @brief Handles plan_change: records one planned change and reports the verdict.
 *
 * The ledger judges the entry against what the turn retrieved and read, and
 * that verdict is the tool result.
 *
 * @param context  Execution context of the call.
 * @param args     The gap item's fields, disposition, supersedes, reason, new_evidence.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_plan_change(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Handles search_corpus, answering a repeated query from the turn's cache.
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_corpus(ToolExecutionContext *context,
				       const sp_val *args);

/**
 * @brief Handles gitlab_mr_status: reads one merge request's state.
 *
 * The model names an iid and nothing else; the project, the endpoint and the
 * token come from operator configuration only.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     iid.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_status(ToolExecutionContext *context,
					  const sp_val *args);

/**
 * @brief Reads one merge request's checks, for the operator command.
 *
 * @param iid  The merge request's number in its project.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_operator_gitlab_checks(int64_t iid);

/**
 * @brief Handles gitlab_mr_merge: merges a merge request at an exact commit.
 *
 * Refused on a restricted turn and without the merge capability; confirmed by
 * the operator in ask mode; every attempt that got that far is audited.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     iid, expected_sha.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_merge(ToolExecutionContext *context,
					 const sp_val *args);

/**
 * @brief Merges with the pipeline requirement waived: the operator-only CI exception.
 *
 * A separate entry and never an argument the model's registry could carry.
 * Everything else is the ordinary merge: same capability check, same
 * confirmation, same audit.
 *
 * @param context                     Execution context; NULL for the operator command.
 * @param args                        iid, expected_sha.
 * @param cancel_pending_pipeline_id  An int naming the exact pending pipeline
 *                                    to cancel, or NULL for none.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_merge_skip_ci(ToolExecutionContext *context,
						 const sp_val *args,
						 sp_val *cancel_pending_pipeline_id);

/**
 * @brief Handles gitlab_api: one REST call to any path of the GitLab API.
 *
 * A GET reads under the session's web policy. A write is asked of the
 * operator once in safe and ask mode and accepted in auto mode. Every call is
 * audited without its token.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     method, path, body, max_pages.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_api(ToolExecutionContext *context,
						       const sp_val *args);

/**
 * @brief Handles gitlab_graphql: one GraphQL document; a mutation is a write.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     query, variables.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_graphql(ToolExecutionContext *context,
							   const sp_val *args);

/**
 * @brief Handles gitlab_pipeline_status: the latest pipeline of a ref and its jobs.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     ref, optional.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_pipeline_status(ToolExecutionContext *context,
						const sp_val *args);

/**
 * @brief Handles gitlab_job_log: the cleaned end of one job's log.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     job_id, tail_bytes.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_gitlab_job_log(ToolExecutionContext *context,
							   const sp_val *args);

/**
 * @brief Handles gitlab_pages_status: the project's Pages and its latest pages job.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     None used.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_pages_status(ToolExecutionContext *context,
					     const sp_val *args);

/**
 * @brief Replaces the client the general GitLab tools use, for tests.
 *
 * @param client  The client; NULL goes back to operator configuration.
 */

void tool_handlers_set_gitlab_api_client(GitlabMrClient *client);

/**
 * @brief Handles github_mr_status: reads one pull request's state.
 *
 * The model names a number and nothing else; the repository, the endpoint and
 * the token come from operator configuration only.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     number.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_github_mr_status(ToolExecutionContext *context,
					  const sp_val *args);

/**
 * @brief Reads one pull request's CI checks, for the operator command.
 *
 * @param number  The pull request's number in its repository.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_operator_github_checks(int64_t number);

/**
 * @brief Handles browser_list: the browser tools this session admits.
 *
 * The names and schemas come from the trusted relay's own declaration,
 * filtered to what the session's mode and the controller's socket allow;
 * nothing is declared in SPEARKA that the relay does not list.
 *
 * @param context  Execution context of the call; NULL outside a turn.
 * @param args     An empty object.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_browser_list(ToolExecutionContext *context,
							 const sp_val *args);

/**
 * @brief Tells whether a browser call runs under a turn that must change nothing.
 *
 * Opening a page is how the model shows one, so it passes like a read; unlike
 * a read, it is still confirmed in ASK and audited.
 *
 * @param name       The browser tool.
 * @param arguments  Its arguments.
 * @return true when the turn's restriction does not apply to the call.
 */

bool tool_handlers_browser_allowed_read_only(const char *name, const sp_val *arguments);

/**
 * @brief Gives the harness's note for a browser answer that is an HTTP error.
 *
 * Only the page header is read, not the snapshot: the page writes the latter.
 *
 * @param text  The browser's answer.
 * @return The note, or "" when the page answered without an error.
 */

const char *tool_handlers_browser_error_note(const char *text);

/**
 * @brief Handles browser_call: one admitted browser tool, with its arguments.
 *
 * The name must be one the listing admits, the arguments are checked against
 * that declaration, the call crosses the session's capability gate, and the
 * answer comes back framed as untrusted external content.
 *
 * @param context  Execution context of the call; NULL outside a turn.
 * @param args     name, arguments.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_browser_call(ToolExecutionContext *context,
							 const sp_val *args);

/**
 * @brief Handles github_mr_merge: merges a pull request at an exact commit.
 *
 * Refused on a restricted turn and without the merge capability; confirmed by
 * the operator in ask mode; every attempt that got that far is audited.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     number, expected_sha.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_github_mr_merge(ToolExecutionContext *context,
					 const sp_val *args);

/**
 * @brief Handles search_internet (and its web_search alias).
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result, a refusal when the session is offline; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_internet(ToolExecutionContext *context,
					 const sp_val *args);

/**
 * @brief Handles fetch_url: reads a page, or downloads a document to disk.
 *
 * A URL that names the bound standard is refused with the tools that serve
 * it. With save_as the download is a mutation: authorised, captured by the
 * checkpoint, and verified on disk.
 *
 * @param context  Execution context of the call.
 * @param args     url, save_as, pages.
 * @return The result, a refusal when the session is offline; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_fetch_url(ToolExecutionContext *context, const sp_val *args);

/**
 * @brief Tells whether this session may reach the internet.
 *
 * Settled from the process arguments on first use: false when `--no-network`
 * was given. The flag is a promise about the session, not about the shell
 * alone: the web tools run in this very process, outside the capability
 * policy.
 *
 * @return true unless the session was launched offline.
 */

bool tool_handlers_network_enabled(void);

/**
 * @brief Handles editor: one action in the VS Code the panel belongs to.
 *
 * A turn that must change nothing only reads and shows. Beyond that the
 * extension applies the session's mode, outside the container: in ask mode
 * the operator approves each change and each action on their machine.
 *
 * @param context  Execution context of the call; NULL outside a turn.
 * @param args     action, and the arguments of that action.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_editor(ToolExecutionContext *context,
						   const sp_val *args);

/**
 * @brief Tells whether this session may drive the user's Chrome.
 *
 * The browser needs a mode that allows it, the network, the browser
 * capability and an intact embedded installation. A broken installation
 * fails closed. When the answer turns to no, a running controller stops.
 *
 * @return true when the browser tools are offered.
 */

bool tool_handlers_browser_enabled(void);

/**
 * @brief Gives the user's Chrome back at the end of a turn.
 *
 * The controller stops and the extension lets go of the tabs. The next
 * browser call pairs again; the extension reconnects a session the user
 * already approved without asking.
 */

void tool_handlers_browser_release(void);

/**
 * @brief Cache key of the number of writes a read-only turn attempted.
 *
 * Counted by category, not by spelling: `sed -i`, a redirection and the next
 * idea are the same violation of the same scope. The value is an int.
 */

#define TOOL_HANDLERS_READ_ONLY_VIOLATIONS "\001tool_handlers.READ_ONLY_VIOLATIONS"

/** @brief Appended to a refused write when the request prohibited changes. */

#define TOOL_HANDLERS_READ_ONLY_REFUSAL \
	"The user explicitly requested a read-only task. Do not try another way " \
	"to modify the file. Answer the original question using the evidence " \
	"already collected."

/** @brief Appended to a refused write when the request only asked about a change. */

#define TOOL_HANDLERS_ADVISORY_REFUSAL \
	"The user asked whether or how this could change, not for the change: " \
	"this turn is read-only. Do not try another way to modify the tree. " \
	"Answer with what would have to change, in which files, and why."

#endif
