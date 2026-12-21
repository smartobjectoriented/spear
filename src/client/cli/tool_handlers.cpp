/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The concrete tool handlers the registry routes to, and their bookkeeping.
 */

#include <client/cli/event_stream.h>
#include <client/cli/tool_handlers.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#include <client/cli/corpus_search.h>
#include <client/cli/knowledge_commands.h>
#include <client/cli/session_workspace.h>
#include <client/cli/standard_session.h>
#include <client/cli/terminal_ui.h>
#include <client/exploration/progress_monitor.h>
#include <client/harness/gitlab_mr.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/github_mr.h>
#include <client/harness/mcp/mcp_provider.h>
#include <client/harness/provenance.h>
#include <client/harness/safeguards/command_policy.h>
#include <client/harness/safeguards/control_overrides.h>
#include <client/harness/safeguards/mutation_boundary.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/execution/workspace.h>
#include <client/harness/tool_primitives.h>
#include <client/harness/tool_registry.h>
#include <client/harness/web/web_fetch.h>
#include <client/harness/web/web_search.h>
#include <sys/stat.h>
#include <cstdlib>
#include <client/normative/requirement_set.h>
#include <client/state/tracing.h>
#include <client/task/classification/request_scope.h>
#include <client/task/work_phase.h>

#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_BOLD TERMINAL_UI_C_BOLD
#define C_DIM TERMINAL_UI_C_DIM
#define C_ERR TERMINAL_UI_C_ERR
#define C_OK TERMINAL_UI_C_OK
#define C_RST TERMINAL_UI_C_RST
#define C_TOOL TERMINAL_UI_C_TOOL

/* The search_corpus results cached for the turn; a reserved key, kept by a write. */

#define SEARCH_CORPUS_KEY "\001tool_handlers.search_corpus\001"

static ToolResultPolicy *bash_policy;
static GitlabMrClient *gitlab_client_cache;
static GitlabMrClient *gitlab_client_override;
static GithubMrClient *github_client_cache;
static GithubMrClient *github_client_override;
static bool network_ready;
static bool network_enabled;

/* The browser relay is controller-owned and never a shell capability. */
#define BROWSER_RELAY_DIR "/run/spearka-browser"
#define BROWSER_CONTROLLER_SCRIPT BROWSER_RELAY_DIR "/controller.py"
#define BROWSER_NODE BROWSER_RELAY_DIR "/node"
#define BROWSER_MCP_CLI BROWSER_RELAY_DIR "/playwright-core/cli.js"
#define BROWSER_FILTER BROWSER_RELAY_DIR "/filter.py"
#define BROWSER_REQUESTS BROWSER_RELAY_DIR "/requests"

/**
 * @brief Tells whether a browser file is the image's own.
 *
 * @param path  Path of the file under /run/spearka-browser.
 * @return true for a regular file owned by root and writable by no one else.
 */

static bool browser_image_file(const char *path)
{
	struct stat st;

	if (lstat(path, &st) < 0 || !S_ISREG(st.st_mode))
		return false;

	return st.st_uid == 0 && !(st.st_mode & 0022);
}

/**
 * @brief Tells whether the image's embedded browser is intact.
 *
 * Every file is the image's own, and the pairing requests directory is the
 * sticky one the image made: a container that could replace either could
 * pair the user's Chrome with code of its own.
 *
 * @return true when the controller can run.
 */

static bool browser_embedded_available(void)
{
	static const char *const files[] = {
		BROWSER_CONTROLLER_SCRIPT, BROWSER_NODE, BROWSER_MCP_CLI, BROWSER_FILTER,
	};
	struct stat st;
	size_t i;

	for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		if (!browser_image_file(files[i]))
			return false;
	}

	if (lstat(BROWSER_REQUESTS, &st) < 0 || !S_ISDIR(st.st_mode))
		return false;

	return st.st_uid == 0 && (st.st_mode & 01777) == 01777;
}

static McpProvider *browser_provider;

/**
 * @brief Stops the browser controller, if one runs.
 */

static void close_browser_provider(void)
{
	if (!browser_provider)
		return;

	browser_provider->close();
	browser_provider = NULL;
}

bool tool_handlers_browser_enabled(void)
{
	enum execution_mode mode = session_workspace_execution_mode();
	const char *capability = tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_BROWSER);
	bool enabled;

	enabled = mode != EXECUTION_MODE_SAFE && tool_handlers_network_enabled();

	if (enabled)
		enabled = Set::has(session_workspace_capability_policy()->for_mode(mode), capability);

	if (enabled)
		enabled = browser_embedded_available();

	if (!enabled)
		close_browser_provider();

	return enabled;
}

void tool_handlers_browser_release(void)
{
	close_browser_provider();
}

/**
 * @brief Gives the browser controller, starting it on first use.
 *
 * @return The provider; NULL when the browser is not enabled.
 */

static McpProvider *browser_provider_for(void)
{
	static bool registered;
	ProviderConfig *config;

	if (!tool_handlers_browser_enabled())
		return NULL;

	if (browser_provider)
		return browser_provider;

	config = ProviderConfig::create("browser", "stdio");
	config->command = Strv::of("/usr/bin/python3", "-I", BROWSER_CONTROLLER_SCRIPT, NULL);

	/*
	 * The bridge records its PTY. Never send pairing secrets to it, even
	 * when both of its file descriptors are terminals.
	 */

	if (terminal_ui_interactive_chat())
		spv_append(config->env, spv_list_of(2, spv_str("SPEARKA_CHROME_OPERATOR_TTY"),
						    spv_str("1")));

	config->read = Set::of("browser_snapshot", "browser_scroll_to", "browser_history",
			       "browser_downloads", NULL);
	config->write = CAPABILITIES_WRITE_CONFIRM;
	config->timeout = 360.0;
	browser_provider = McpProvider::create(config, NULL);

	if (!registered) {
		atexit(close_browser_provider);
		registered = true;
	}

	return browser_provider;
}

/**
 * @brief Searches the web through the harness provider and formats the hits.
 *
 * Delegates to the provider adapter for bounded backend attempts, URL
 * validation and deduplication, then formats for display.
 *
 * @param query        What to search for.
 * @param max_results  Upper bound on the hits.
 * @return The formatted results, "(no results)", or "ERROR web search: ...";
 *         NULL with a pending error otherwise.
 */

char *tool_handlers_web_search(const char *query, int64_t max_results)
{
	sp_val *results = web_search_search_web(query, max_results);

	if (!results) {
		char *message;

		if (!sp_err_is(&SearchProviderError))
			return NULL;

		message = sp_fmt("ERROR web search: %s", sp_err_msg());
		sp_err_clear();

		return message;
	}

	if (!spv_len(results))
		return sp_strdup("(no results)");

	return web_search_format_results(results);
}

/**
 * @brief Reads a text argument as `(args.get(key) or "")` does.
 *
 * @param args  The call's arguments.
 * @param key   The argument.
 * @return Its text, "" when it is absent or falsy.
 */

static const char *arg_text(const sp_val *args, const char *key)
{
	const sp_val *value = spv_get(args, key);

	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief Gives the mutation generation the router keeps, which is what makes a read stale.
 *
 * @param context  Execution context of the call.
 * @return The generation; 0 before the router recorded any.
 */

static int64_t mutation_generation(const ToolExecutionContext *context)
{
	const sp_val *ledger = spv_get(context->cache, TOOL_ROUTER_REPEAT_KEY);

	return spv_is_dict(ledger) ? spv_get_int(ledger, "generation", 0) : 0;
}

/**
 * @brief Tells whether a block already shown is still in front of the model.
 *
 * Each block remembers the call that showed it, so "already above" is said
 * only while that result is still in what the model is sent. A compaction that
 * folded it away makes the block new again.
 *
 * @param context     Execution context of the call.
 * @param seen        The blocks shown this turn.
 * @param block       The block.
 * @param generation  The current mutation generation.
 * @return true while the block counts as shown.
 */

static bool still_shown(ToolExecutionContext *context, const sp_val *seen,
			const char *block, int64_t generation)
{
	const sp_val *record = spv_get(seen, block);
	const sp_val *shown_by;
	bool available;

	if (!spv_truthy(record) || !spv_eq(spv_at(record, 0), spv_int(generation)))
		return false;

	shown_by = spv_at(record, 1);

	if (!shown_by || !context->evidence_available)
		return true;

	available = context->evidence_available(context->evidence_available_ctx,
						spv_to_str(shown_by));

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return true;

		sp_err_clear();

		return true;
	}

	return available;
}

/**
 * @brief Gives the note returned instead of re-reading lines already shown.
 *
 * Reading a file in overlapping windows is the largest cost a governed turn
 * pays, and two windows over the same lines are different arguments and the
 * same evidence. The note is empty when the command is not a windowed read,
 * when any of its blocks is new, or when something was written since they
 * were read: a file that changed is worth reading again.
 *
 * @param context  Execution context of the call.
 * @param command  The command line.
 * @return The note, or "".
 */

static const char *already_in_evidence(ToolExecutionContext *context,
				       const char *command)
{
	Strv *blocks = ProgressMonitor::read_evidence(command);
	Strv *where;
	int64_t generation;
	bool fresh = false;
	sp_val *seen;
	size_t i;

	if (!blocks || !blocks->len)
		return "";

	seen = spv_setdefault(context->cache, TOOL_HANDLERS_REGIONS_READ, spv_dict());
	generation = mutation_generation(context);

	for (i = 0; i < blocks->len && !fresh; i++)
		fresh = !still_shown(context, seen, blocks->items[i], generation);

	if (fresh) {
		const sp_val *shown_by = spv_get(context->metadata, "tool_call_id");

		for (i = 0; i < blocks->len; i++)
			spv_set(seen, blocks->items[i],
				spv_list_of(2, spv_int(generation), spv_copy(shown_by)));

		return "";
	}

	where = Strv::create();

	for (i = 0; i < blocks->len; i++) {
		const char *file = sp_split_n(blocks->items[i], "#", 1)->items[0];

		if (!where->contains(file))
			where->push(file);
	}

	where->sort();

	return sp_cat("(ALREADY IN EVIDENCE this turn — these lines of ", sp_join(", ", where),
		      " are already above in this conversation, and nothing has been "
		      "written since. Read them there. Widen the range, open a "
		      "different file, or move on.)\n",
		      NULL);
}

/**
 * @brief Gives the result policy the router applies to bash, looked up once.
 *
 * @return The policy.
 */

static ToolResultPolicy *bash_result_policy(void)
{
	if (!bash_policy) {
		Vec *specs = ToolRegistry::native_tool_specs();
		size_t i;

		for (i = 0; specs && i < specs->len; i++) {
			ToolSpec *spec = SP_VEC_AT(ToolSpec, specs, i);

			if (sp_streq(spec->name, "bash")) {
				bash_policy = spec->result_policy;
				break;
			}
		}

		if (!bash_policy) {
			sp_err_clear();
			bash_policy = ToolResultPolicy::create(TOOL_RESULT_POLICY_MODEL_CONTEXT_CHARS,
							     TOOL_RESULT_POLICY_STORE_LARGE_RESULTS,
							     TOOL_RESULT_POLICY_PREVIEW_CHARS);
		}
	}

	return bash_policy;
}

/**
 * @brief Unmarks the blocks a read marked, when the model was not shown them.
 *
 * The blocks are marked before the command runs, from the window it asks for.
 * A result longer than the bash result policy allows reaches the model as a
 * preview of its first characters, and a refused or failed command showed
 * nothing at all: a narrower read that follows must not be refused as
 * already in evidence.
 *
 * @param context  Execution context of the call.
 * @param command  The command line.
 * @param result   What the command answered.
 * @param status   The command's status.
 */

static void forget_unshown_read(ToolExecutionContext *context, const char *command,
				const char *result, const char *status)
{
	Strv *blocks = ProgressMonitor::read_evidence(command);
	ToolResultPolicy *policy;
	sp_val *seen;
	size_t i;

	if (!blocks || !blocks->len)
		return;

	policy = bash_result_policy();

	if (sp_streq(status, "ok") && (int64_t)sp_cplen(result) <= policy->model_context_chars &&
	    !sp_startswith(result, "ERROR") && !sp_startswith(result, "CANCELLED"))
		return;

	seen = (sp_val *)spv_get(context->cache, TOOL_HANDLERS_REGIONS_READ);

	for (i = 0; seen && i < blocks->len; i++)
		spv_del(seen, blocks->items[i]);
}

/**
 * @brief Gives the commands that put a file's content in front of the model.
 *
 * @return The set of program names.
 */

const Set *tool_handlers_content_reading_bins(void)
{
	static Set *bins;

	if (!bins)
		bins = Set::of("cat", "sed", "head", "tail", "grep", "egrep", "fgrep", "nl", "awk",
				 "less", "more", "strings", "diff", "rg", NULL);

	return bins;
}

/**
 * @brief Gives a set kept in the turn's cache under a reserved key, creating it.
 *
 * @param cache  The turn's cache.
 * @param key    The reserved key.
 * @return The set.
 */

static Set *cache_set(sp_val *cache, const char *key)
{
	const sp_val *value = spv_get(cache, key);
	Set *set;

	if (value && value->kind == SPV_PTR)
		return static_cast<Set*>(spv_as_ptr(value));

	set = Set::create();
	spv_set(cache, key, spv_ptr(set, "sp_set"));

	return set;
}

/**
 * @brief Copies the set of files read this turn.
 *
 * @param cache  The turn's cache.
 * @return The real paths; empty before any read.
 */

static Strv *read_paths_now(const sp_val *cache)
{
	const sp_val *value = spv_get(cache, TOOL_HANDLERS_READ_PATHS);

	if (!value || value->kind != SPV_PTR)
		return Strv::create();

	return Set::items(static_cast<const Set*>(spv_as_ptr(value)));
}

/**
 * @brief Records the files a bash command showed the model.
 *
 * @param cache  The turn's cache.
 * @param cmd    The command line.
 */

static void note_files_read(sp_val *cache, const char *cmd)
{
	Strv *argv = sp_shlex_split(cmd);
	Set *seen;
	size_t i;

	if (!argv) {
		if (sp_err_is(&ValueError))
			sp_err_clear();

		return;
	}

	if (!argv->len ||
	    !Set::has(tool_handlers_content_reading_bins(), sp_path_basename(argv->items[0])))
		return;

	seen = cache_set(cache, TOOL_HANDLERS_READ_PATHS);

	for (i = 1; i < argv->len; i++) {
		const char *tok = argv->items[i];
		const char *fp;
		char *real;

		if (sp_startswith(tok, "-"))
			continue;

		fp = session_workspace_resolve_path(tok);

		if (!fp) {
			if (!sp_err_is(&Exception))
				return;

			sp_err_clear();
			continue;
		}

		if (!sp_fs_is_file(fp))
			continue;

		real = sp_path_realpath(fp);

		if (!real) {
			sp_err_clear();
			continue;
		}

		Set::add(seen, real);
	}
}

/**
 * @brief Tells whether the model has seen a file's content this turn.
 *
 * @param cache  The turn's cache.
 * @param fpath  The file.
 * @return true when its real path is among the files read.
 */

static bool was_read_this_turn(const sp_val *cache, const char *fpath)
{
	const sp_val *value = spv_get(cache, TOOL_HANDLERS_READ_PATHS);
	char *real = sp_path_realpath(fpath);

	if (!real) {
		sp_err_clear();

		return false;
	}

	return value && value->kind == SPV_PTR && Set::has(static_cast<const Set*>(spv_as_ptr(value)), real);
}

/**
 * @brief Gives the observed effect of one mutation as structured metadata.
 *
 * The router, the recorder and the evidence plane read these instead of the
 * text. A no-op carries no affected path: nothing was observed to change.
 *
 * @param outcome  What the mutation boundary observed.
 * @return A new dict.
 */

sp_val *tool_handlers_effect_metadata(const MutationOutcome *outcome)
{
	sp_val *meta = spv_dict_of("mutation_effect", spv_str(mutation_effect_str(outcome->effect)),
				   NULL);

	spv_set(meta, "mutation_path", outcome->path ? spv_str(outcome->path) : NULL);
	spv_set_bool(meta, "mutation_observed", outcome->observed);
	spv_set_bool(meta, "mutation_recovery_failed", outcome->recovery_failed);

	if (!sp_empty(outcome->detail))
		spv_set_str(meta, "mutation_detail", sp_cpslice(outcome->detail, 0, 240));

	return meta;
}

/**
 * @brief Gives the paths one mutation's observed effect names, for the handler result.
 *
 * Only a verified change names a path, and a no-op names none. A partial,
 * unverified or recovery-failed mutation that was seen to change the file
 * still names it: the tree moved, and recovery and the evidence have to know.
 *
 * @param fpath    The file, or NULL.
 * @param ok       Whether the mutation counts as a success.
 * @param outcome  What was observed, or NULL.
 * @return The labels.
 */

static Strv *observed_paths(const char *fpath, bool ok,
				      const MutationOutcome *outcome)
{
	if (!outcome)
		return ok && fpath ? Strv::of(tool_handlers_workspace_label(fpath), NULL) :
				     Strv::create();

	if (outcome->effect == MUTATION_EFFECT_CHANGED && !outcome->recovery_failed)
		return Strv::of(tool_handlers_workspace_label(outcome->path), NULL);

	if (outcome->observed)
		return Strv::of(tool_handlers_workspace_label(outcome->path), NULL);

	return Strv::create();
}

/**
 * @brief Gives the first line of a text, cut to 240 characters.
 *
 * @param text  The text.
 * @return The summary; "" for an empty text.
 */

static char *first_line_summary(const char *text)
{
	Strv *lines = sp_splitlines(text, false);

	return lines->len ? sp_cpslice(lines->items[0], 0, 240) : sp_strdup("");
}

/**
 * @brief Builds a handler result from the text a handler produced.
 *
 * A JSON result says how it went in its own fields, so the caller that built
 * it states the status instead of this function guessing it from the first
 * word of the text.
 *
 * @param text  What the model is to read.
 * @param opts  NULL for the defaults.
 * @return The result.
 */

ToolHandlerResult *
tool_handlers_classified_handler_result(const char *text,
					const struct tool_handlers_classified_opts *opts)
{
	static const struct tool_handlers_classified_opts defaults = { 0 };
	ToolHandlerResult *result = ToolHandlerResult::create(text);
	enum tool_result_status status;
	sp_val *exit_code = NULL;
	bool failed;

	if (!opts)
		opts = &defaults;

	text = result->text;

	if (opts->has_status) {
		status = opts->status;
		exit_code = opts->exit_code;
	} else {
		const char *digits = Match::group(Re::search_p("\\(exit\\s+(-?\\d+)\\)", 0, text),
						    1);

		if (digits)
			exit_code = spv_int(sp_to_int(digits));

		if (sp_startswith(text, "CANCELLED"))
			status = TOOL_RESULT_STATUS_CANCELLED;
		else if (sp_startswith(text, "ERROR"))
			status = sp_contains(sp_lower(text), "timed out") ? TOOL_RESULT_STATUS_TIMEOUT :
									    TOOL_RESULT_STATUS_FAILED;
		else if (exit_code && !spv_eq(exit_code, spv_int(0)))
			status = TOOL_RESULT_STATUS_FAILED;
		else if (sp_startswith(text, "(ALREADY EXECUTED"))
			status = TOOL_RESULT_STATUS_CACHED;
		else
			status = TOOL_RESULT_STATUS_OK;
	}

	failed = status != TOOL_RESULT_STATUS_OK && status != TOOL_RESULT_STATUS_CACHED;
	result->status = status;
	result->exit_code = exit_code;
	result->metadata = spv_truthy(opts->metadata) ? opts->metadata : spv_dict();
	result->mutation = opts->mutation && !failed;
	result->affected_paths = opts->affected_paths && !failed ?
					 opts->affected_paths->copy() : Strv::create();
	result->read_paths = opts->read_paths && !failed ? opts->read_paths->copy() :
							   Strv::create();
	result->error_category = failed ? tool_result_status_str(status) : NULL;
	result->error_summary = failed ? first_line_summary(text) : NULL;

	return result;
}

/**
 * @brief Builds a handler result whose status is read from its text.
 *
 * @param text  What the model is to read.
 * @return The result.
 */

static ToolHandlerResult *classified(const char *text)
{
	return tool_handlers_classified_handler_result(text, NULL);
}

/**
 * @brief Builds a handler result with a stated status.
 *
 * @param text    What the model is to read.
 * @param status  The verdict.
 * @return The result.
 */

static ToolHandlerResult *classified_status(const char *text,
						     enum tool_result_status status)
{
	struct tool_handlers_classified_opts opts = { 0 };

	opts.has_status = true;
	opts.status = status;

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Builds the result of a mutation from its observed effect.
 *
 * The affected path follows the observed effect, not the text.
 *
 * @param text     What the model is to read.
 * @param ok       Whether the mutation counts as a success.
 * @param fpath    The file, or NULL.
 * @param outcome  What was observed, or NULL.
 * @return The result.
 */

static ToolHandlerResult *mutation_result(const char *text, bool ok, const char *fpath,
						   const MutationOutcome *outcome)
{
	struct tool_handlers_classified_opts opts = { 0 };

	opts.mutation = ok;
	opts.affected_paths = observed_paths(fpath, ok, outcome);
	opts.metadata = outcome ? tool_handlers_effect_metadata(outcome) : spv_dict();

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Names a path the way results and audit records show it.
 *
 * @param path  An absolute or workspace-relative path.
 * @return The label.
 */

char *tool_handlers_workspace_label(const char *path)
{
	Workspace *workspace = session_workspace_workspace();
	char *label;

	if (!workspace)
		return path ? sp_strdup(path) : sp_strdup("None");

	if (!path)
		return sp_strdup("[workspace-path]");

	label = workspace->relative(path);

	if (!label) {
		if (!sp_err_is(&PathPolicyError) && !sp_err_is(&OSError) && !sp_err_is(&TypeError))
			return NULL;

		sp_err_clear();

		return sp_strdup("[workspace-path]");
	}

	return label;
}

/**
 * @brief Shows a result line and the blank line after it.
 *
 * @param text  The text.
 */

static void show_result(const char *text)
{
	terminal_ui_tool_result(text, 8);
	sp_print("%s", "");
}

/**
 * @brief Tells whether the policy reads a command as anything but read-only.
 *
 * @param cmd  The command line.
 * @return true when it may write.
 */

static bool not_read_only(const char *cmd)
{
	CommandAssessment *assessment =
		session_workspace_command_policy()->classify(cmd);

	return assessment && assessment->classification != COMMAND_CLASSIFICATION_READ_ONLY;
}

/**
 * @brief Runs one shell command for the model: the only registered command boundary.
 *
 * The command runner keeps all the enforcement; this boundary keeps the turn's
 * memory of what ran, what was refused and what was read.
 *
 * @param context  Execution context of the call.
 * @param command  The command line.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_command(ToolExecutionContext *context,
							     const char *command)
{
	struct session_workspace_run_cmd_result_opts opts = { 0 };
	static const enum execution_mode safe = EXECUTION_MODE_SAFE;
	Strv *reads_before, *reads_after, *new_reads;
	ToolHandlerResult *answer;
	ToolResult *command_result;
	enum tool_result_status status;
	const char *kind = "", *reason = "";
	const char *settled;
	const sp_val *seen;
	bool mutating, measured;
	sp_val *metadata, *effects;
	char *cmd = sp_strip(command);
	char *result;
	size_t i;

	sp_print("%s", "");
	terminal_ui_tool_use("Bash", cmd, C_OK);

	if (spv_has(context->cache, cmd)) {
		const sp_val *denied = spv_get(context->cache, TOOL_HANDLERS_DENIED_COMMANDS);
		bool refused = denied && denied->kind == SPV_PTR && Set::has(static_cast<const Set*>(spv_as_ptr(denied)), cmd);

		terminal_ui_tool_result(refused ? "(refused before — same refusal)" :
						  "(cached — already executed this turn)",
					8);
		sp_print("%s", "");

		if (refused) {
			/*
			 * A replayed refusal is a refusal, not a success: classified
			 * as one it would clear the router's failure tally for the
			 * command, so the same refused command could be asked for
			 * indefinitely.
			 */

			answer = ToolHandlerResult::create(
				sp_cat("REFUSED ALREADY this turn — it did not run, and repeating it "
				       "will not change that. Take the other route named below.\n",
				       sp_cpslice(spv_to_str(spv_get(context->cache, cmd)), 0, 1500),
				       NULL));
			answer->status = TOOL_RESULT_STATUS_DENIED;
			answer->error_category = "repeated_denied_command";
			answer->error_summary = "command already refused this turn";

			return answer;
		}

		/*
		 * The output is not repeated while the model can still see it. The
		 * router knows which result block this command produced and puts
		 * the original content back when it did not survive compaction.
		 */

		return classified(
			"(ALREADY EXECUTED this turn — its output is already above in this "
			"conversation. Read it there. DO NOT run this command again.)\n");
	}

	/*
	 * Lines this turn has already been shown, in whatever window it asked
	 * for them. Checked before the command runs, because the cost being
	 * saved is the round, not the disk.
	 */

	settled = already_in_evidence(context, cmd);

	if (*settled) {
		show_result(sp_splitlines(settled, false)->items[0]);

		return classified(settled);
	}

	reads_before = read_paths_now(context->cache);

	if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
		return NULL;

	/*
	 * The command's observed writes are measured by the same watch the
	 * coding core's terminal port runs. A turn told not to change anything,
	 * a reading role, or a turn whose write gate has not opened runs in safe
	 * mode: dropping the write tools is not enough on its own, because the
	 * shell can write too.
	 */

	effects = spv_dict();
	opts.need_confirm = false;
	opts.cancellation = context->cancellation;
	opts.restriction_kind = kind;
	opts.restriction_reason = reason;
	opts.effects = effects;
	opts.execution_mode = *kind ? &safe : NULL;
	command_result = session_workspace_run_cmd_result(cmd, &opts);

	if (!command_result)
		return NULL;

	result = session_workspace_command_result_text(command_result);

	/*
	 * The command guessed does not exist: say where this project keeps its
	 * own, rather than letting the next guess search somebody else's tree.
	 */

	if (context->scope) {
		const char *hint = RequestScope::missing_command_hint(
			cmd,
			sp_cat(sp_or(command_result->stdout, ""), sp_or(command_result->stderr, ""),
			       NULL),
			command_result->exit_code, context->scope);

		if (!hint)
			return NULL;

		result = sp_cat(result, hint, NULL);
	}

	/*
	 * A refusal because the gate is still shut is temporary, and saying only
	 * "denied" invites the next spelling of the same write instead of the
	 * investigation that would open it.
	 */

	if (!context->read_only && sp_streq(command_result->status, "denied")) {
		bool closed = tool_handlers_write_gate_closed(context);

		if (sp_err())
			return NULL;

		if (closed && not_read_only(cmd)) {
			struct trace_fields fields = { 0 };
			const char *gate_reason = "investigation_incomplete";
			const char *gate_message = "";

			context->write_gate(context->write_gate_ctx, "", &gate_reason, &gate_message);

			if (sp_err())
				return NULL;

			result = sp_cat(sp_rstrip(result), "\n", sp_or(gate_message, ""), NULL);
			fields.status = EVENT_STATUS_DETECTED;
			fields.tool_name = "bash";
			fields.action_id = context->action_id;
			fields.metadata = spv_dict_of(
				"reason", spv_str(sp_or(gate_reason, "investigation_incomplete")),
				"arguments_recorded", spv_bool(false), NULL);
			context->trace->emit(EVENT_TYPE_TOOL_CALL_FAILED,
					   context->task_id, &fields);
		}
	}

	/*
	 * A refusal about scope, not permissions: say what it is for and what to
	 * do instead, or the next spelling of the same intent follows.
	 */

	if (context->read_only && sp_streq(command_result->status, "denied") && not_read_only(cmd)) {
		CommandAssessment *assessment =
			session_workspace_command_policy()->classify(cmd);
		struct trace_fields fields = { 0 };
		int64_t violations =
			spv_as_int(spv_get(context->cache, TOOL_HANDLERS_READ_ONLY_VIOLATIONS), 0) + 1;

		spv_set_int(context->cache, TOOL_HANDLERS_READ_ONLY_VIOLATIONS, violations);
		result = sp_cat(sp_rstrip(result), "\n",
				context->advisory ? TOOL_HANDLERS_ADVISORY_REFUSAL :
						    TOOL_HANDLERS_READ_ONLY_REFUSAL,
				NULL);
		fields.status = EVENT_STATUS_DETECTED;
		fields.tool_name = "bash";
		fields.action_id = context->action_id;
		fields.metadata = spv_dict_of(
			"attempt", spv_int(violations), "classification",
			spv_str(command_classification_str(assessment->classification)),
			"arguments_recorded", spv_bool(false), NULL);
		context->trace->emit(EVENT_TYPE_READ_ONLY_VIOLATION, context->task_id,
				   &fields);
	}

	terminal_ui_tool_result(sp_startswith(result, "CANCELLED") ? "interrupted" : result, 8);
	sp_print("%s", "");
	spv_set_str(context->cache, cmd, result);

	if (sp_streq(command_result->status, "denied"))
		Set::add(cache_set(context->cache, TOOL_HANDLERS_DENIED_COMMANDS), cmd);

	forget_unshown_read(context, cmd, result, command_result->status);

	if (!sp_startswith(result, "ERROR") && !sp_startswith(result, "CANCELLED")) {
		note_files_read(context->cache, cmd);

		if (sp_err())
			return NULL;
	}

	reads_after = read_paths_now(context->cache);

	if (sp_streq(command_result->status, "ok"))
		status = TOOL_RESULT_STATUS_OK;
	else if (sp_streq(command_result->status, "cancelled"))
		status = TOOL_RESULT_STATUS_CANCELLED;
	else if (sp_streq(command_result->status, "denied"))
		status = TOOL_RESULT_STATUS_DENIED;
	else if (sp_streq(command_result->status, "timeout"))
		status = TOOL_RESULT_STATUS_TIMEOUT;
	else
		status = TOOL_RESULT_STATUS_FAILED;

	/*
	 * A shell command that is not read-only may have written any file of
	 * the workspace. Where the watch could name its destinations, its
	 * observation is the measurement; where it could not, a command that
	 * ran is declared potentially mutating. The decision is the router's
	 * own, so the read cache and the router's generation never disagree.
	 */

	mutating = not_read_only(cmd);
	seen = spv_get(effects, "written");
	measured = spv_has(effects, "written") && seen;
	metadata = spv_dict_of("execution_status", spv_str(command_result->status), NULL);

	if (mutating && !measured)
		spv_set_bool(metadata, "potentially_mutating", true);
	else if (mutating)
		spv_set_int(metadata, "mutation_count", (int64_t)spv_len(seen));
	else
		spv_set_int(metadata, "mutation_count", 0);

	if (spv_truthy(seen)) {
		sp_val *writes = spv_list();

		for (i = 0; i < spv_len(seen); i++) {
			const sp_val *pair = spv_at(seen, (int64_t)i);

			spv_append(writes,
				   spv_list_of(2, spv_copy(spv_at(pair, 0)),
					       spv_str(tool_handlers_workspace_label(
						       spv_to_str(spv_at(pair, 1))))));
		}

		spv_set(metadata, "observed_writes", writes);
	}

	if (spv_truthy(spv_get(context->cache, TOOL_HANDLERS_READ_ONLY_VIOLATIONS)))
		spv_set(metadata, "read_only_violations",
			spv_copy(spv_get(context->cache, TOOL_HANDLERS_READ_ONLY_VIOLATIONS)));

	if (ToolRouter::invalidates_reads(status, false, metadata))
		session_workspace_forget_cached_reads(context, cmd);

	new_reads = Strv::create();

	for (i = 0; i < reads_after->len; i++)
		if (!reads_before->contains(reads_after->items[i]))
			new_reads->push(reads_after->items[i]);

	new_reads->sort();
	answer = ToolHandlerResult::create(result);
	answer->status = status;
	answer->exit_code = command_result->exit_code;
	answer->stdout = command_result->stdout;
	answer->stderr = command_result->stderr;
	answer->metadata = metadata;
	answer->read_paths = Strv::create();

	for (i = 0; i < new_reads->len; i++)
		answer->read_paths->push(tool_handlers_workspace_label(new_reads->items[i]));

	answer->error_category = status == TOOL_RESULT_STATUS_OK ? NULL :
								   tool_result_status_str(status);
	answer->error_summary = status == TOOL_RESULT_STATUS_OK ? NULL : command_result->summary;

	return answer;
}

/**
 * @brief Gives the target policy's refusal of a file, shown and audited.
 *
 * The same question the coding core's write and delete ports ask: a file one
 * tool may not change, no tool may.
 *
 * @param action    The action, for the audit trail.
 * @param path      The path as the model gave it.
 * @param fpath     The resolved path.
 * @param follow    Judge what a link points to; false judges the link itself.
 * @param deleting  The mutation removes the target.
 * @return The refusal, or NULL when the target may be mutated: test sp_err().
 */

static ToolHandlerResult *protected_result(const char *action, const char *path,
						    const char *fpath, bool follow, bool deleting)
{
	const char *refusal = target_policy_refusal(fpath, path, follow, deleting);
	char *result;

	if (sp_empty(refusal))
		return NULL;

	result = sp_fmt("ERROR: %s.", refusal);
	session_workspace_audit_rejected_mutation(action, "protected target",
						  Strv::of(fpath, NULL));
	show_result(result);

	return classified(result);
}

/**
 * @brief Gives the refusal of a write that throws a guard's override switch.
 *
 * @param action     The action, for the audit trail.
 * @param fpath      The file.
 * @param content    What the write puts there, or a diff of it.
 * @param appending  The content is added after what is there.
 * @return The refusal, or NULL when the write may proceed: test sp_err().
 */

static ToolHandlerResult *override_result(const char *action, const char *fpath,
						   const char *content, bool appending)
{
	char *before = sp_fs_read_text_ex(fpath, SP_DECODE_REPLACE, false);
	const char *refusal;
	char *result;

	if (!before) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
		before = (char*)"";
	}

	/* A diff adds its "+" lines to what is there. */

	if (terminal_ui_looks_like_diff(content)) {
		Strv *lines = sp_splitlines(content, false);
		Strv *added = Strv::create();
		size_t i;

		for (i = 0; i < lines->len; i++)
			if (sp_startswith(lines->items[i], "+") &&
			    !sp_startswith(lines->items[i], "+++"))
				added->push(lines->items[i] + 1);

		content = sp_join("\n", added);
		appending = true;
	}

	refusal = control_overrides_content_refusal(
		before, appending ? sp_cat(before, "\n", content, NULL) : content);

	if (sp_empty(refusal))
		return NULL;

	result = sp_fmt("ERROR: %s.", refusal);
	session_workspace_audit_rejected_mutation(action, "control-plane override",
						  Strv::of(fpath, NULL));
	show_result(result);

	return classified(result);
}

/**
 * @brief The file a diff is applied to.
 */

struct diff_job {
	const char *fpath;
	const char *diff;
};

/**
 * @brief Applies a unified diff for the verified change boundary.
 *
 * The applier's own error text is the verdict; its OK line is not a failure,
 * and the observed change, not either string, is what success rests on.
 *
 * @param ctx  The struct diff_job.
 * @return The applier's failure text, or "".
 */

static const char *apply_diff(void *ctx)
{
	struct diff_job *job = static_cast<struct diff_job*>(ctx);
	char *verdict = session_workspace_apply_unified_diff(job->fpath, job->diff);

	if (!verdict)
		return NULL;

	return sp_startswith(verdict, "OK") ? "" : verdict;
}

/**
 * @brief Applies a diff to a file under the checkpoint, after the operator's approval.
 *
 * @param context  Execution context of the call.
 * @param path     The path as the model gave it.
 * @param fpath    The resolved path.
 * @param diff     The unified diff.
 * @param ok       Receives whether the change counts as a success.
 * @param outcome  Receives what was observed, or NULL.
 * @return The text for the model; NULL with a pending error.
 */

static char *apply_patch(ToolExecutionContext *context, const char *path,
			 const char *fpath, const char *diff, bool *ok,
			 MutationOutcome **outcome)
{
	struct diff_job job = { fpath, diff };
	ToolResult *blocked;

	*ok = false;
	*outcome = NULL;
	blocked = session_workspace_authorize_mutation(
		sp_fmt("Apply patch to %s%s%s ?", C_BOLD, path, C_RST), "apply_patch",
		Strv::of(fpath, NULL), NULL);

	if (blocked)
		return blocked->to_legacy_text();

	if (sp_err())
		return NULL;

	if (!session_workspace_capture_checkpoint_path(context, fpath)) {
		if (sp_err())
			return NULL;

		session_workspace_audit_rejected_mutation("apply_patch", "checkpoint capture failed",
							  Strv::of(fpath, NULL));

		return sp_fmt("ERROR: the checkpoint could not capture %s before "
			      "the patch, so the change could not be made "
			      "rollback-able; nothing was written",
			      path);
	}

	return session_workspace_verify_change(context, "apply_patch", fpath, apply_diff, &job,
					       "patch",
					       sp_fmt("OK: %s patched (verified changed)", path), ok,
					       outcome);
}

/**
 * @brief Handles edit_file: a targeted replacement, or a unified diff to apply.
 *
 * @param context  Execution context of the call.
 * @param args     path, old_text, new_text, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_edit_file(ToolExecutionContext *context, const sp_val *args)
{
	const char *path = sp_strip(arg_text(args, "path"));
	MutationOutcome *outcome = NULL;
	const char *old_text, *new_text, *diff = "";
	const char *fpath = NULL;
	char *refused;
	char *result;
	bool ok = false;

	old_text = arg_text(args, "old_text");
	new_text = arg_text(args, "new_text");

	if (terminal_ui_looks_like_diff(new_text))
		diff = new_text;
	else if (terminal_ui_looks_like_diff(arg_text(args, "content")))
		diff = arg_text(args, "content");

	refused = session_workspace_safe_mode_refusal("edit_file");

	if (!sp_empty(refused)) {
		session_workspace_audit_denied_mutation("edit_file", "safe mode",
							Strv::of(path, NULL));
		show_result(refused);

		return classified(refused);
	}

	sp_print("%s", "");
	terminal_ui_tool_use("Update", path, C_ACCENT);

	if (*diff && !*old_text) {
		terminal_ui_render_diff(diff, 60);
		fpath = session_workspace_resolve_path(path);

		if (!fpath) {
			char *reason;

			if (!sp_err_is(&PathPolicyError))
				return NULL;

			reason = sp_strdup(sp_err_msg());
			sp_err_clear();
			result = sp_fmt("ERROR: %s", reason);
			session_workspace_audit_rejected_mutation("apply_patch", reason,
								  Strv::of(path, NULL));
		} else {
			ToolHandlerResult *protected_ =
				protected_result("apply_patch", path, fpath, true, false);

			if (!protected_ && !sp_err())
				protected_ = override_result("apply_patch", fpath, diff, false);

			if (protected_ || sp_err())
				return protected_;

			result = apply_patch(context, path, fpath, diff, &ok, &outcome);

			if (!result)
				return NULL;
		}
	} else {
		terminal_ui_show_diff(old_text, new_text, 14);
		result = session_workspace_edit_file(path, old_text, new_text, context);

		if (!result)
			return NULL;

		ok = sp_startswith(result, "OK");
	}

	show_result(result);

	return mutation_result(result, ok, fpath, outcome);
}

/**
 * @brief Prints the first lines a write or an append adds.
 *
 * @param content  The added text.
 */

static void show_added_lines(const char *content)
{
	Strv *lines = sp_split(content, "\n");
	size_t i;

	for (i = 0; i < lines->len && i < 8; i++)
		sp_print("  %s%s%s%s+ %s%s", C_DIM, i == 0 ? "⎿  " : "   ", C_RST, C_OK,
			 sp_cpslice(lines->items[i], 0, 150), C_RST);
}

/**
 * @brief One write or append handed to the verified write boundary.
 */

struct write_job {
	const char *fpath;
	const char *text;
	const struct sp_bytes *data;
};

/**
 * @brief Appends the job's text at the end of its file.
 *
 * @param ctx  The struct write_job.
 * @return 0, or -1 with a pending error.
 */

static int append_lines(void *ctx)
{
	struct write_job *job = static_cast<struct write_job*>(ctx);

	return sp_fs_append_text(job->fpath, job->text);
}

/**
 * @brief Handles append_file: adds lines at the end of an existing file.
 *
 * @param context  Execution context of the call.
 * @param args     path, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_append_file(ToolExecutionContext *context, const sp_val *args)
{
	const char *path = sp_strip(arg_text(args, "path"));
	ToolHandlerResult *protected_;
	MutationOutcome *outcome = NULL;
	ToolResult *blocked;
	const char *content, *fpath;
	char *refused;
	char *result;
	bool ok = false;

	content = sp_strip_chars(arg_text(args, "content"), "\n");
	refused = session_workspace_safe_mode_refusal("append_file");

	if (!sp_empty(refused)) {
		session_workspace_audit_denied_mutation("append_file", "safe mode",
							Strv::of(path, NULL));
		show_result(refused);

		return classified(refused);
	}

	sp_print("%s", "");
	terminal_ui_tool_use("Append", path, C_ACCENT);
	show_added_lines(content);

	if (!session_workspace_resolve_path(path)) {
		char *reason;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		result = sp_fmt("ERROR: %s", reason);
		session_workspace_audit_rejected_mutation("append_file", reason,
							  Strv::of(path, NULL));
		show_result(result);

		return classified(result);
	}

	fpath = session_workspace_find_file(path);

	if (fpath) {
		protected_ = protected_result("append_file", path, fpath, true, false);

		if (protected_ || sp_err())
			return protected_;

		protected_ = override_result("append_file", fpath, content, true);

		if (protected_ || sp_err())
			return protected_;
	}

	if (!fpath) {
		result = sp_fmt("ERROR: file not found: %s", path);
		show_result(result);

		return mutation_result(result, false, fpath, NULL);
	}

	blocked = session_workspace_authorize_mutation(
		sp_fmt("Append to %s%s%s ?", C_BOLD, path, C_RST), "append_file",
		Strv::of(fpath, NULL), NULL);

	if (!blocked && sp_err())
		return NULL;

	if (!blocked) {
		struct write_job job = { fpath, sp_cat("\n", content, "\n", NULL), NULL };
		struct sp_bytes *intended;

		if (!session_workspace_capture_checkpoint_path(context, fpath)) {
			if (!sp_err()) {
				session_workspace_audit_rejected_mutation(
					"append_file", "checkpoint capture failed",
					Strv::of(fpath, NULL));
				result = sp_fmt("ERROR: the checkpoint could not capture %s before "
						"the append, so the change could not be made "
						"rollback-able; nothing was written",
						path);
				show_result(result);

				return mutation_result(result, false, fpath, NULL);
			}

			return NULL;
		}

		/*
		 * The bytes the append should leave, read before it runs. A file
		 * that cannot be read is still appended to, and the readback then
		 * compares unequal to everything: the outcome says unverified
		 * instead of claiming a change nobody observed.
		 */

		intended = sp_fs_read_bytes(fpath);

		if (intended) {
			struct sp_bytes *whole = SP_NEW(struct sp_bytes);
			size_t extra = strlen(job.text);
			uint8_t *data = static_cast<uint8_t*>(sp_alloc(intended->len + extra + 1));

			memcpy(data, intended->data, intended->len);
			memcpy(data + intended->len, job.text, extra);
			whole->data = data;
			whole->len = intended->len + extra;
			intended = whole;
		} else {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
		}

		result = session_workspace_verify_write_bytes(
			context, "append_file", fpath, intended, append_lines, &job, "append",
			sp_fmt("OK: appended to %s (verified)", path), &ok, &outcome);

		if (!result)
			return NULL;
	} else {
		result = blocked->to_legacy_text();
		ok = false;
		outcome = NULL;
	}

	show_result(result);

	return mutation_result(result, ok, fpath, outcome);
}

/**
 * @brief Finds the symbolic link a path names, inside the workspace.
 *
 * @param path  The path as the model wrote it.
 * @return The link's own path, or NULL: test sp_err().
 * @exception PathPolicyError when the directory holding it is outside the workspace.
 */

char *tool_handlers_named_link(const char *path)
{
	Workspace *workspace;
	const char *parent;
	char *candidate, *named;

	path = sp_strip_chars(sp_strip(path ? path : "None"), "'\"");

	if (!*path)
		return NULL;

	if (sp_path_isabs(path)) {
		candidate = sp_strdup(path);
	} else {
		workspace = session_workspace_workspace();

		if (!workspace)
			return static_cast<char*>(sp_raise(&AttributeError, "'NoneType' object has no attribute 'root'"));

		candidate = sp_path_join(workspace->root, path, NULL);
	}

	while (strlen(candidate) > 1 && sp_endswith(candidate, "/"))
		candidate[strlen(candidate) - 1] = '\0';

	parent = session_workspace_resolve_path(*sp_path_dirname(candidate) ?
							sp_path_dirname(candidate) : ".");

	if (!parent)
		return NULL;

	named = sp_path_join(parent, sp_path_basename(candidate), NULL);

	return sp_fs_is_link(named) ? named : NULL;
}

/**
 * @brief Counts the objects under a directory, not following links.
 *
 * @param top  The directory.
 * @return Sub-directories and other entries, at every depth; -1 with a pending error.
 */

static int64_t count_objects(const char *top)
{
	Vec *entries = sp_fs_walk(top, false);
	int64_t count = 0;
	size_t i;

	if (!entries)
		return -1;

	for (i = 0; i < entries->len; i++) {
		const struct sp_walk_entry *entry = SP_VEC_AT(struct sp_walk_entry, entries, i);

		count += (int64_t)(entry->dirnames->len + entry->filenames->len);
	}

	return count;
}

/**
 * @brief Removes a whole tree, for the verified delete boundary.
 *
 * @param ctx  The path, a string.
 * @return 0, or -1 with a pending error.
 */

static int remove_tree(void *ctx)
{
	return sp_fs_rmtree(static_cast<const char*>(ctx), false);
}

/**
 * @brief Removes one file or link, for the verified delete boundary.
 *
 * @param ctx  The path, a string.
 * @return 0, or -1 with a pending error.
 */

static int remove_file(void *ctx)
{
	return sp_fs_remove(static_cast<const char*>(ctx));
}

/**
 * @brief Removes a directory the session created, with everything in it.
 *
 * Only when the directory and every object under it were created in this
 * session and none is protected: a tree that holds one file from the start
 * state is refused whole, never pruned.
 *
 * @param context  Execution context of the call.
 * @param path     The path as the model gave it.
 * @param fpath    The resolved directory.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *delete_session_tree(ToolExecutionContext *context,
							const char *path, const char *fpath)
{
	const char *refusal = provenance_removal_refusal(fpath, path);
	MutationOutcome *outcome = NULL;
	ToolResult *blocked;
	char *result;
	bool ok = false;

	if (!refusal)
		return NULL;

	if (*refusal) {
		result = sp_fmt("ERROR: %s is a directory, and delete_file removes one only when "
				"this session created it and everything in it: %s. Nothing was "
				"deleted.",
				path, refusal);
		session_workspace_audit_rejected_mutation("delete_file", "not session-created",
							  Strv::of(fpath, NULL));
		show_result(result);

		return classified(result);
	}

	blocked = session_workspace_authorize_mutation(
		sp_fmt("Delete the directory %s%s%s ?", C_BOLD, path, C_RST), "delete_file",
		Strv::of(fpath, NULL), NULL);

	if (blocked) {
		result = blocked->to_legacy_text();
	} else {
		int64_t count;

		if (sp_err())
			return NULL;

		count = count_objects(fpath);

		if (count < 0)
			return NULL;

		/*
		 * The absence of the tree is the success; a removal that failed
		 * partway is partial, and the observed effect is still recorded.
		 */

		result = session_workspace_verify_delete(context, "delete_file", fpath, remove_tree,
							 (void *)fpath, "delete", true, true, &ok,
							 &outcome);

		if (!result)
			return NULL;

		if (ok && sp_startswith(result, "OK: deleted"))
			result = sp_fmt("OK: deleted the directory %s and the %lld objects "
					"this session created in it (verified absent)",
					path, (long long)count);
	}

	show_result(result);

	return mutation_result(result, ok, fpath, outcome);
}

/**
 * @brief Handles delete_file: removes a file, a link, or a tree the session created.
 *
 * Deleting was the one file operation nothing could do, and a model that
 * needed it emptied the file instead. It runs under the same checkpoint every
 * other mutation gets.
 *
 * @param context  Execution context of the call.
 * @param args     path, reason.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_delete_file(ToolExecutionContext *context, const sp_val *args)
{
	const char *path = sp_strip(arg_text(args, "path"));
	ToolHandlerResult *protected_;
	MutationOutcome *outcome = NULL;
	ToolResult *blocked;
	const char *reason, *fpath;
	char *link = NULL;
	char *result;
	bool ok = false;

	reason = sp_strip(arg_text(args, "reason"));
	sp_print("%s", "");
	terminal_ui_tool_use("Delete", path, C_ERR);

	if (*reason)
		sp_print("  %s⎿  %s%s", C_DIM, sp_cpslice(reason, 0, 150), C_RST);

	fpath = tool_handlers_named_link(path);

	if (!fpath && !sp_err())
		fpath = session_workspace_resolve_path(path);

	if (!fpath) {
		char *why;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		why = sp_strdup(sp_err_msg());
		sp_err_clear();
		result = sp_fmt("ERROR: %s", why);
		session_workspace_audit_rejected_mutation("delete_file", why, Strv::of(path, NULL));
		show_result(result);

		return classified(result);
	}

	if (sp_fs_is_dir(fpath) && !sp_fs_is_link(fpath))
		return delete_session_tree(context, path, fpath);

	if (!sp_fs_is_file(fpath) && !sp_fs_is_link(fpath)) {
		result = sp_fmt("ERROR: %s is not an existing regular file. Nothing was deleted.",
				path);
		show_result(result);

		return classified(result);
	}

	/* A link is judged as itself: deleting it leaves what it names alone. */

	protected_ = protected_result("delete_file", path, fpath, !sp_fs_is_link(fpath), true);

	if (protected_ || sp_err())
		return protected_;

	blocked = session_workspace_authorize_mutation(sp_fmt("Delete %s%s%s ?", C_BOLD, path, C_RST),
						       "delete_file", Strv::of(fpath, NULL),
						       NULL);

	if (!blocked && sp_err())
		return NULL;

	if (!blocked) {
		/*
		 * Capture before unlinking: the checkpoint holds the only remaining
		 * copy of the bytes. A link has no bytes of its own, and what it
		 * pointed at goes into the audit record instead.
		 */

		if (sp_fs_is_link(fpath)) {
			link = sp_fs_readlink(fpath);

			if (!link)
				return NULL;
		}

		if (!link && !session_workspace_capture_checkpoint_path(context, fpath)) {
			if (!sp_err()) {
				session_workspace_audit_rejected_mutation(
					"delete_file", "checkpoint capture failed",
					Strv::of(fpath, NULL));
				result = sp_fmt("ERROR: the checkpoint could not capture %s before "
						"the deletion, so it could not be made rollback-able; "
						"nothing was deleted",
						path);
				show_result(result);

				return mutation_result(result, false, fpath, NULL);
			}

			return NULL;
		}

		/* The path's absence is the success, never the unlink call's silence. */

		result = session_workspace_verify_delete(context, "delete_file", fpath, remove_file,
							 (void *)fpath, "delete", false, link != NULL,
							 &ok, &outcome);

		if (!result)
			return NULL;

		if (link && ok && sp_startswith(result, "OK: deleted") &&
		    !sp_contains(result, "RECOVERY FAILED"))
			result = sp_fmt("OK: deleted the link %s (it pointed to %s) (verified absent)",
					path, link);
	} else {
		result = blocked->to_legacy_text();
		ok = false;
		outcome = NULL;
	}

	show_result(result);

	return mutation_result(result, ok, fpath, outcome);
}

/**
 * @brief Writes the job's text as the whole file, creating its directory.
 *
 * @param ctx  The struct write_job.
 * @return 0, or -1 with a pending error.
 */

static int write_contents(void *ctx)
{
	struct write_job *job = static_cast<struct write_job*>(ctx);
	char *dir = sp_path_dirname(job->fpath);

	if (sp_fs_makedirs(*dir ? dir : ".", 0777, true) < 0)
		return -1;

	return sp_fs_write_text(job->fpath, job->text);
}

/**
 * @brief Applies a diff given as write_file content to an existing file.
 *
 * @param context  Execution context of the call.
 * @param path     The path as the model gave it.
 * @param fpath    The resolved path.
 * @param content  The diff.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *write_file_as_patch(ToolExecutionContext *context,
							const char *path, const char *fpath,
							const char *content)
{
	MutationOutcome *outcome = NULL;
	char *result;
	bool ok = false;

	sp_print("%s", "");
	terminal_ui_tool_use("Update", path, C_ACCENT);
	terminal_ui_render_diff(content, 60);
	result = apply_patch(context, path, fpath, content, &ok, &outcome);

	if (!result)
		return NULL;

	show_result(result);

	return mutation_result(result, ok, fpath, outcome);
}

/**
 * @brief Handles write_file: creates a file or replaces one read this turn.
 *
 * @param context  Execution context of the call.
 * @param args     path, content.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_write_file(ToolExecutionContext *context, const sp_val *args)
{
	const char *path = sp_strip(arg_text(args, "path"));
	struct tool_handlers_classified_opts opts = { 0 };
	ToolHandlerResult *protected_;
	MutationOutcome *outcome = NULL;
	ToolResult *blocked;
	Strv *affected;
	const char *content, *fpath, *verb;
	struct write_job job = { 0 };
	int64_t lines, size;
	char *refused;
	char *result;
	sp_val *meta;
	bool exists, ok = false;

	content = sp_strip_chars(arg_text(args, "content"), "\n");

	if (!*path) {
		result = (char*)"ERROR: no path given. Pass the file to write, e.g. "
			 "write_file(path='so3/usr/src/ping.c', content=...).";
		show_result(result);

		return classified(result);
	}

	fpath = session_workspace_resolve_path(path);

	if (!fpath) {
		char *reason;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		result = sp_fmt("ERROR: %s", reason);
		session_workspace_audit_rejected_mutation("write_file", reason, Strv::of(path, NULL));
		show_result(result);

		return classified(result);
	}

	if (sp_fs_is_dir(fpath)) {
		result = sp_fmt("ERROR: '%s' is a directory, not a file. Give the full file path.",
				path);
		show_result(result);

		return classified(result);
	}

	/*
	 * The mode, before any check on the content: a size refusal naming
	 * another tool answers a question no one in a read-only session can
	 * reach.
	 */

	refused = session_workspace_safe_mode_refusal("write_file");

	if (!sp_empty(refused)) {
		session_workspace_audit_denied_mutation("write_file", "safe mode",
							Strv::of(fpath, NULL));
		show_result(refused);

		return classified(refused);
	}

	protected_ = protected_result("write_file", path, fpath, true, false);

	if (protected_ || sp_err())
		return protected_;

	protected_ = override_result("write_file", fpath, content, false);

	if (protected_ || sp_err())
		return protected_;

	if (terminal_ui_looks_like_diff(content) && sp_fs_is_file(fpath))
		return write_file_as_patch(context, path, fpath, content);

	exists = sp_fs_is_file(fpath);

	if (exists) {
		char *old = sp_fs_read_text(fpath);

		if (old) {
			content = session_workspace_preserve_third_party_header(old, content);
		} else {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();
		}
	}

	sp_print("%s", "");
	terminal_ui_tool_use("Write", path, C_ACCENT);
	lines = (int64_t)sp_count(content, "\n") + 1;
	show_added_lines(content);

	if (lines > 8)
		sp_print("  %s   … +%lld lines%s", C_DIM, (long long)(lines - 8), C_RST);

	verb = exists ? "Overwrite" : "Create";

	if (exists && !was_read_this_turn(context->cache, fpath)) {
		result = sp_fmt("ERROR: %s already exists and you have not read it this "
				"turn. Overwrite refused. Read it first (bash: cat %s), "
				"or use edit_file for a targeted change — that is preferable "
				"for an existing file.",
				path, path);
		session_workspace_audit_rejected_mutation("write_file", "file not read this turn",
							  Strv::of(fpath, NULL));
		show_result(result);

		return classified(result);
	}

	size = exists ? sp_fs_getsize(fpath) : 0;

	if (exists && size < 0)
		return NULL;

	if (exists && size > 2 * (int64_t)sp_cplen(content)) {
		/*
		 * An empty write is a delete in disguise, and it does not work: it
		 * leaves a zero-byte file behind that still breaks the build.
		 */

		result = sp_fmt("ERROR: %s exists and is much larger than your proposed "
				"content (%lld bytes vs %zu). "
				"Overwrite refused — use edit_file for targeted changes or "
				"append_file for additions.%s",
				path, (long long)size, sp_cplen(content),
				!*sp_strip(content) ?
					" To DELETE it: no tool can, and emptying it leaves the "
					"file behind. Say which file should go and why, and leave "
					"it to the operator." :
					"");
		show_result(result);

		return classified(result);
	}

	event_stream_propose(fpath, sp_cat(content, "\n", NULL));
	blocked = session_workspace_authorize_mutation(
		sp_fmt("%s %s%s%s ?", verb, C_BOLD, path, C_RST), "write_file",
		Strv::of(fpath, NULL), NULL);
	event_stream_propose(NULL, NULL);

	if (!blocked && sp_err())
		return NULL;

	if (!blocked) {
		if (!session_workspace_capture_checkpoint_path(context, fpath)) {
			if (sp_err())
				return NULL;

			session_workspace_audit_rejected_mutation(
				"write_file", "checkpoint capture failed", Strv::of(fpath, NULL));
			result = sp_fmt("ERROR: the checkpoint could not capture %s before "
					"the write, so the change could not be made "
					"rollback-able; nothing was written",
					path);
		} else {
			/*
			 * Success rests on the readback: the exact intended bytes are
			 * verified on disk before the model is told the file was
			 * written.
			 */

			job.fpath = fpath;
			job.text = sp_cat(content, "\n", NULL);
			result = session_workspace_verify_write(
				context, "write_file", fpath, job.text, write_contents, &job, "write",
				sp_fmt("OK: %s written (%lld lines, verified)", path, (long long)lines),
				&ok, &outcome);

			if (!result)
				return NULL;
		}
	} else {
		result = blocked->to_legacy_text();
	}

	show_result(result);

	/* Only a verified write names a path the evidence plane counts as changed. */

	affected = observed_paths(fpath, ok, outcome);
	meta = outcome ? tool_handlers_effect_metadata(outcome) : spv_dict();

	if (!exists && affected->len) {
		meta = spv_copy(meta);
		spv_set(meta, "created_paths", spv_from_strv(affected));
	}

	opts.mutation = ok;
	opts.affected_paths = affected;
	opts.metadata = meta;

	return tool_handlers_classified_handler_result(result, &opts);
}

/**
 * @brief Builds the result of a call that may have changed something.
 *
 * @param text  What the model is to read.
 * @return The result, marked as a mutation unless it failed.
 */

static ToolHandlerResult *mutating_result(const char *text)
{
	struct tool_handlers_classified_opts opts = { 0 };

	opts.mutation = true;

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Handles remember: proposes a note as workspace knowledge.
 *
 * @param context  Execution context of the call.
 * @param args     note.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_remember(ToolExecutionContext *context, const sp_val *args)
{
	const char *note = sp_strip(arg_text(args, "note"));
	ToolResult *blocked;
	char *result;

	sp_print("%s", "");
	terminal_ui_tool_use("Remember", note, C_ACCENT);

	if (!*note) {
		result = (char*)"ERROR: empty note";
	} else {
		blocked = session_workspace_authorize_mutation("Propose this as workspace knowledge?",
							       "remember", NULL, NULL);

		if (!blocked && sp_err())
			return NULL;

		if (!blocked) {
			result = knowledge_commands_propose_knowledge(note);

			if (!result)
				return NULL;

			session_workspace_audit_mutation_result("remember", result, NULL, NULL);
		} else {
			result = blocked->to_legacy_text();
		}
	}

	show_result(result);

	return mutating_result(result);
}

/**
 * @brief Handles save_skill: stores a reusable procedure in the library.
 *
 * The description, one line saying what the procedure is for, is kept out of
 * the body and embedded with it: a query resembles the purpose more than the
 * steps.
 *
 * @param context  Execution context of the call.
 * @param args     name, content, description.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_save_skill(ToolExecutionContext *context, const sp_val *args)
{
	const char *name = sp_strip(arg_text(args, "name"));
	const char *content = sp_cpslice(arg_text(args, "content"), 0, 2500);
	const char *description =
		sp_cpslice(sp_replace(sp_strip(arg_text(args, "description")), "\n", " "), 0, 200);
	Strv *lines = sp_split(content, "\n");
	ToolResult *blocked;
	char *result;
	size_t i;

	sp_print("%s", "");
	terminal_ui_tool_use("Skill", name, C_ACCENT);

	for (i = 0; i < lines->len && i < 6; i++)
		sp_print("  %s%s%s%s", C_DIM, i == 0 ? "⎿  " : "   ",
			 sp_cpslice(lines->items[i], 0, 150), C_RST);

	blocked = session_workspace_authorize_mutation(
		sp_fmt("Save skill %s%s%s to the library?", C_BOLD, name, C_RST), "save_skill", NULL,
		NULL);

	if (!blocked && sp_err())
		return NULL;

	if (!blocked) {
		result = knowledge_commands_skill_save(name, content, description, NULL, NULL);

		if (!result)
			return NULL;

		session_workspace_audit_mutation_result("save_skill", result, NULL, NULL);
	} else {
		result = blocked->to_legacy_text();
	}

	show_result(result);

	return mutating_result(result);
}

/**
 * @brief Handles search_history: searches the archived conversations.
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_history(ToolExecutionContext *context,
					const sp_val *args)
{
	const char *query = sp_strip(arg_text(args, "query"));
	const char *result;

	sp_print("%s", "");
	terminal_ui_tool_use("History", query, C_TOOL);
	result = corpus_search_archive_search(query, 5);

	if (!result)
		return NULL;

	terminal_ui_tool_result(result, 6);
	sp_print("%s", "");

	return classified(result);
}

/**
 * @brief Says why this turn's commands run without workspace write.
 *
 * @param context  Execution context of the turn.
 * @param kind     Receives "role", "request", "gate" or "".
 * @param reason   Receives the sentence a refusal quotes.
 * @return 0, or -1 with a pending error when the write gate raised.
 */

int tool_handlers_turn_restriction(ToolExecutionContext *context, const char **kind,
				   const char **reason)
{
	const char *role = context->role ? context->role : "main";
	bool closed;

	*kind = "";
	*reason = "";

	if (sp_streq(role, "explorer") || sp_streq(role, "reviewer") || sp_streq(role, "planning")) {
		*kind = "role";
		*reason = sp_fmt("the %s role only reads", role);

		return 0;
	}

	if (context->read_only) {
		const sp_val *why = spv_get(context->metadata, "read_only_reason");

		*kind = "request";
		*reason = spv_truthy(why) ? spv_to_str(why) : "the request prohibits changes";

		return 0;
	}

	closed = tool_handlers_write_gate_closed(context);

	if (sp_err())
		return -1;

	if (closed) {
		*kind = "gate";
		*reason = "the investigation gate has not opened yet";
	}

	return 0;
}

/**
 * @brief Tells whether the turn's lifecycle is still holding the writes back.
 *
 * A shell command names no single file the gate could check, so it asks the
 * general question: is there any planned change ready to be made?
 *
 * @param context  Execution context of the turn.
 * @return false when there is no gate or it allows writing; false with a
 *         pending error when the gate raised.
 */

bool tool_handlers_write_gate_closed(ToolExecutionContext *context)
{
	const char *reason = NULL, *message = NULL;
	bool allowed;

	if (!context->write_gate)
		return false;

	allowed = context->write_gate(context->write_gate_ctx, "", &reason, &message);

	if (sp_err())
		return false;

	return !allowed;
}

/**
 * @brief Handles plan_change: records one planned change and reports the verdict.
 *
 * The ledger judges the entry against what the turn actually retrieved and
 * read, and that verdict goes straight back: an item rejected in silence is
 * an item the model submits again in the same words.
 *
 * @param context  Execution context of the call.
 * @param args     The gap item's fields, disposition, supersedes, reason, new_evidence.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_plan_change(ToolExecutionContext *context, const sp_val *args)
{
	const sp_val *stored = spv_get(context->cache, TOOL_HANDLERS_WORK_PHASE);
	WorkPhaseLedger *ledger =
		static_cast<WorkPhaseLedger*>(stored && stored->kind == SPV_PTR ? spv_as_ptr(stored) : NULL);
	const Strv *fields = GapItem::fields();
	PlanAcceptance *outcome;
	Strv *lines, *kept;
	Vec *outstanding;
	sp_val *item = spv_dict();
	char *text;
	size_t i;

	for (i = 0; i < fields->len; i++)
		spv_set(item, fields->items[i], spv_copy(spv_get(args, fields->items[i])));

	spv_set(item, "disposition", spv_copy(spv_get(args, "disposition")));
	sp_print("%s", "");
	terminal_ui_tool_use("Plan", sp_cpslice(arg_text(item, "requirement"), 0, 60), C_TOOL);

	if (!ledger || !ledger->engaged) {
		/* Nothing gates the writes, so recording a plan changes nothing: say so. */

		show_result("(no investigation gate on this turn)");

		return classified("This turn has no investigation gate — the plan was not recorded "
				  "and nothing was waiting for it. Proceed with the change.");
	}

	outcome = ledger->record_plan(spv_list_of(1, item),
						sp_strip(arg_text(args, "supersedes")),
						sp_strip(arg_text(args, "reason")),
						sp_strip(arg_text(args, "new_evidence")));

	if (!outcome)
		return NULL;

	outstanding = ledger->uncovered_requirements();
	lines = Strv::create();

	if (outcome->any_accepted() && !outstanding->len) {
		lines->push(sp_fmt("Recorded. %zu planned change(s) now stand.",
					   ledger->items->len));
		lines->push("The write gate is open. Make this change, then run the "
				    "project's own build and tests.");
	} else if (outcome->any_accepted()) {
		Strv *keys = Strv::create();

		for (i = 0; i < outstanding->len && i < 8; i++)
			keys->push(SP_VEC_AT(Requirement, outstanding, i)->key);

		lines->push(sp_fmt("Recorded. %zu planned change(s) now stand.",
					   ledger->items->len));
		lines->push(sp_fmt("%zu carried requirement(s) still have no "
					   "disposition, so the write gate stays shut: %s",
					   outstanding->len, sp_join(", ", keys)));
	} else {
		lines->push("Not recorded.");
		lines->push(outcome->report());
		lines->push(WORK_PHASE_WRITE_BLOCKED);
	}

	kept = Strv::create();

	for (i = 0; i < lines->len; i++)
		if (!sp_empty(lines->items[i]))
			kept->push(lines->items[i]);

	text = sp_join("\n", kept);
	show_result(sp_splitlines(text, false)->len ? sp_splitlines(text, false)->items[0] : "");

	return classified(text);
}

/**
 * @brief Handles search_corpus, answering a repeated query from the turn's cache.
 *
 * The corpus does not change mid-turn, so the same query gives the same
 * passages; saying "already searched" is what stops a third identical query.
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_corpus(ToolExecutionContext *context,
				       const sp_val *args)
{
	const char *query = sp_strip(arg_text(args, "query"));
	char *key = sp_cat(SEARCH_CORPUS_KEY, query, NULL);
	Spinner *spinner;
	char *result;

	sp_print("%s", "");
	terminal_ui_tool_use("Search", query, C_TOOL);

	if (spv_has(context->cache, key)) {
		show_result("(cached — already searched this turn)");

		return classified(sp_cat("(ALREADY SEARCHED this turn — same result repeated below. "
					 "Use it, or search something else.)\n",
					 spv_to_str(spv_get(context->cache, key)), NULL));
	}

	spinner = (Spinner::create("Searching the corpus…"))->enter();
	result = corpus_search_search_corpus(query, CORPUS_SEARCH_SEARCH_CORPUS_TOP_K);
	spinner->exit();

	if (!result)
		return NULL;

	spv_set_str(context->cache, key, result);
	show_result(*result ? sp_cpslice(sp_split(result, "\n")->items[0], 0, 150) : "(no match)");

	return classified(result);
}

/**
 * @brief Words the refusal of a tool in an offline session.
 *
 * @param tool  The tool.
 * @return The refusal.
 */

static char *offline_refusal(const char *tool)
{
	return sp_fmt("ERROR %s: the session was launched with --no-network. "
		      "Nothing here reaches the internet — say so instead of looking "
		      "for another route.",
		      tool);
}

/**
 * @brief Gives the session's GitLab adapter, built from operator configuration once.
 *
 * The model names an iid and nothing else: the project, the endpoint and the
 * token come from operator configuration only.
 *
 * @return The client; NULL with a pending error.
 * @exception GitLabMRConfigError when the configuration is not usable.
 */

static GitlabMrClient *gitlab_client(void)
{
	if (!gitlab_client_cache)
		gitlab_client_cache = GitlabMrClient::from_env(NULL);

	return gitlab_client_cache;
}

/**
 * @brief Runs one GitLab operation with a client.
 *
 * @param ctx     The caller's state.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

typedef ToolHandlerResult *(*gitlab_run_fn)(void *ctx, GitlabMrClient *client);

/**
 * @brief Tells whether the pending error is one of the adapter's own.
 *
 * @param prefixes  Type name prefixes, ended by NULL.
 * @return true when the error's type name starts with one of them.
 */

static bool adapter_error(const char *const *prefixes)
{
	const char *name = sp_err_type()->name;
	size_t i;

	for (i = 0; prefixes[i]; i++)
		if (sp_startswith(name, prefixes[i]))
			return true;

	return false;
}

/**
 * @brief Runs one adapter call with the session's gates applied, in order.
 *
 * The session's offline flag first, then the client, then the call. Nothing is
 * retried after a merge call, and no failure text carries anything but the
 * adapter's sanitized messages: an unexpected error could carry anything, so
 * it gets a fixed one.
 *
 * @param verb        The operation, as the tool name ends.
 * @param no_network  The call itself is offline.
 * @param run         The operation.
 * @param ctx         Passed to @p run.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *gitlab_operation(const char *verb, bool no_network,
						    gitlab_run_fn run, void *ctx)
{
	static const char *const any_adapter[] = { "GitLabMR", NULL };
	static const char *const sanitized[] = { "GitLabMRDenied",	"GitLabMRBlocked",
						 "GitLabMRAuthError",	"GitLabMRConfigError",
						 "GitLabMRError",		NULL };
	GitlabMrClient *client;
	ToolHandlerResult *result;
	enum tool_result_status status;
	const char *text;

	if (!tool_handlers_network_enabled() || no_network)
		return classified_status(offline_refusal(sp_fmt("gitlab_mr_%s", verb)),
					 TOOL_RESULT_STATUS_DENIED);

	client = gitlab_client_override ? gitlab_client_override : gitlab_client();

	if (!client) {
		if (!sp_err_is(&Exception))
			return NULL;

		text = adapter_error(any_adapter) ? sp_strdup(sp_err_msg()) :
						    "the GitLab configuration is not usable";
		sp_err_clear();

		return classified_status(sp_fmt("ERROR gitlab_mr_%s: %s", verb, text),
					 TOOL_RESULT_STATUS_DENIED);
	}

	result = run(ctx, client);

	if (result)
		return result;

	if (!sp_err_is(&Exception))
		return NULL;

	if (adapter_error(sanitized))
		text = sp_strdup(sp_err_msg());
	else
		text = sp_fmt("the GitLab API call failed (%s)", sp_err_type()->name);

	status = sp_streq(sp_err_type()->name, "GitLabMRDenied") ? TOOL_RESULT_STATUS_DENIED :
								  TOOL_RESULT_STATUS_FAILED;
	sp_err_clear();

	return classified_status(sp_fmt("ERROR gitlab_mr_%s: %s", verb, text), status);
}

/**
 * @brief Writes the sanitized status view as one line of stable key=value pairs.
 *
 * @param view  The status view.
 * @return The line.
 */

static char *gitlab_view_text(const sp_val *view)
{
	static const char *const keys[] = { "state",	      "source_branch",
					    "target_branch",  "sha",
					    "detailed_merge_status", "pipeline_status",
					    "pipeline_sha",   "merged_commit_sha",
					    "web_url" };
	Strv *parts = Strv::create();
	size_t i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		parts->push(sp_fmt("%s=%s", keys[i], spv_to_str(spv_get(view, keys[i]))));

	return sp_join(", ", parts);
}

/**
 * @brief Reads one merge request's state through the adapter.
 *
 * @param ctx     The iid, an sp_val.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_status(void *ctx, GitlabMrClient *client)
{
	struct tool_handlers_classified_opts opts = { 0 };
	sp_val *view = client->status(static_cast<const sp_val*>(ctx), false);
	const sp_val *iid;

	if (!view)
		return NULL;

	iid = spv_get(view, "iid");
	opts.metadata = spv_dict_of("gitlab_mr", spv_str("status"), "iid", spv_copy(iid), NULL);

	return tool_handlers_classified_handler_result(
		sp_fmt("OK: merge request !%s — %s", spv_to_str(iid), gitlab_view_text(view)),
		&opts);
}

/**
 * @brief Shows the first line of a GitLab result and the blank line after it.
 *
 * @param result  The result.
 */

static void show_gitlab_result(const ToolHandlerResult *result)
{
	Strv *lines = sp_splitlines(sp_or(result->text, ""), false);

	show_result(lines->len ? lines->items[0] : "");
}

/**
 * @brief Handles gitlab_mr_status: reads one merge request's state.
 *
 * The session's capability policy applies in ask and auto mode, where an
 * offline session has no network grant. Safe mode keeps its web semantics:
 * the offline flag is what withholds the network there.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     iid.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_status(ToolExecutionContext *context,
					  const sp_val *args)
{
	sp_val *iid = spv_copy(spv_get(args, "iid"));
	enum execution_mode mode = session_workspace_execution_mode();
	ToolHandlerResult *result;

	sp_print("%s", "");
	terminal_ui_tool_use("GitLab", sp_fmt("status !%s", spv_to_str(iid)), C_TOOL);

	if (mode != EXECUTION_MODE_SAFE) {
		Set *granted =
			session_workspace_capability_policy()->for_mode(mode);

		if (!granted)
			return NULL;

		if (!Set::has(granted, tool_primitives_capability_str(
						 TOOL_PRIMITIVES_CAPABILITY_NETWORK)))
			return classified_status(offline_refusal("gitlab_mr_status"),
						 TOOL_RESULT_STATUS_DENIED);
	}

	result = gitlab_operation("status", false, run_status, iid);

	if (!result)
		return NULL;

	show_gitlab_result(result);

	return result;
}

/**
 * @brief Reads one merge request's checks through the adapter.
 *
 * @param ctx     The iid, an sp_val.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_checks(void *ctx, GitlabMrClient *client)
{
	sp_val *view = client->checks(static_cast<const sp_val*>(ctx), false);
	Strv *parts = Strv::create();
	Strv *keys;
	size_t i;

	if (!view)
		return NULL;

	keys = spv_keys(view);

	for (i = 0; i < keys->len; i++)
		parts->push(sp_fmt("%s=%s", keys->items[i],
					   spv_to_str(spv_get(view, keys->items[i]))));

	return classified(sp_fmt("OK: merge request !%s checks: %s", spv_to_str(static_cast<const sp_val*>(ctx)),
				 sp_join(", ", parts)));
}

/**
 * @brief Reads one merge request's checks, for the operator command.
 *
 * @param iid  The merge request's number in its project.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_operator_gitlab_checks(int64_t iid)
{
	return gitlab_operation("checks", false, run_checks, spv_int(iid));
}

/**
 * @brief One merge as the adapter is to run it.
 */

struct merge_job {
	sp_val *iid;
	const char *sha;
	const char *mode;
	bool confirmed;
	bool skip_ci;
	const sp_val *cancel_pending_pipeline_id;
};

/**
 * @brief Runs one merge through the adapter and words what it did.
 *
 * @param ctx     The struct merge_job.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_merge(void *ctx, GitlabMrClient *client)
{
	struct merge_job *job = static_cast<struct merge_job*>(ctx);
	struct tool_handlers_classified_opts opts = { 0 };
	bool auto_mode = sp_streq(job->mode, execution_mode_str(EXECUTION_MODE_AUTO));
	sp_val *result;
	bool merged;
	char *text;

	if (job->skip_ci) {
		struct gitlab_mr_client_merge_skip_ci_opts merge_opts = { 0 };

		merge_opts.mode = job->mode;
		merge_opts.operator_confirmed = job->confirmed;
		merge_opts.capability = auto_mode;
		merge_opts.no_network = false;
		merge_opts.cancel_pending_pipeline_id = job->cancel_pending_pipeline_id;
		result = client->merge_skip_ci(job->iid, job->sha, &merge_opts);
	} else {
		struct gitlab_mr_client_merge_opts merge_opts = { 0 };

		merge_opts.mode = job->mode;
		merge_opts.operator_confirmed = job->confirmed;
		merge_opts.capability = auto_mode;
		merge_opts.no_network = false;
		result = client->merge(job->iid, job->sha, &merge_opts);
	}

	if (!result)
		return NULL;

	merged = spv_truthy(spv_get(result, "merged"));
	text = sp_fmt("%s: merge request !%s — %s (state=%s, merged_commit_sha=%s)",
		      merged ? "OK" : "PENDING", spv_to_str(job->iid),
		      spv_to_str(spv_get(result, "message")), spv_to_str(spv_get(result, "state")),
		      spv_to_str(spv_get(result, "merged_commit_sha")));

	if (job->skip_ci)
		text = sp_cat(text,
			      spv_truthy(spv_get(result, "ci_setting_restored")) ?
				      " (CI exception: --skip-ci; project CI setting restored and verified)" :
				      " (CI exception: --skip-ci; project CI setting unchanged)",
			      NULL);

	opts.mutation = merged;
	opts.metadata = spv_dict_of("gitlab_mr", spv_str(job->skip_ci ? "merge_skip_ci" : "merge"),
				    "iid", spv_copy(job->iid), "merged", spv_bool(merged), NULL);

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Merges a merge request through every gate of the session.
 *
 * A read-only or gate-held turn does not merge; the operator command, outside
 * any turn, carries no restriction of its own. The session's capability policy
 * is the boundary that says no in safe mode before the adapter is reached, and
 * in ask mode the operator's confirmation goes through the same authorization
 * every mutation uses. Every attempt that got that far is audited, whatever
 * its outcome.
 *
 * @param context                     Execution context, or NULL.
 * @param args                        iid, expected_sha.
 * @param skip_ci                     The operator's CI exception.
 * @param cancel_pending_pipeline_id  An int, or NULL.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *gitlab_merge(ToolExecutionContext *context,
						const sp_val *args, bool skip_ci,
						const sp_val *cancel_pending_pipeline_id)
{
	sp_val *iid = spv_copy(spv_get(args, "iid"));
	const char *sha = arg_text(args, "expected_sha");
	enum execution_mode mode_value = session_workspace_execution_mode();
	const char *mode = execution_mode_str(mode_value);
	struct merge_job job = { 0 };
	ToolHandlerResult *result;
	Set *granted;
	bool confirmed = false;
	char *command;

	sp_print("%s", "");
	terminal_ui_tool_use("GitLab",
			     sp_fmt("merge !%s %s…", spv_to_str(iid), sp_cpslice(sha, 0, 12)),
			     C_TOOL);

	if (context) {
		const char *kind = "", *reason = "";

		if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
			return NULL;

		if (*kind)
			return classified_status(sp_fmt("ERROR gitlab_mr_merge: refused — %s",
							reason),
						 TOOL_RESULT_STATUS_DENIED);
	}

	granted = session_workspace_capability_policy()->for_mode(mode_value);

	if (!granted)
		return NULL;

	if (!Set::has(granted,
			tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITLAB_MERGE))) {
		session_workspace_audit_denied_mutation(
			"gitlab_mr_merge",
			sp_fmt("gitlab:merge capability not granted in %s mode", mode), NULL);

		return classified_status(sp_fmt("ERROR gitlab_mr_merge: the gitlab:merge capability "
						"is not granted in %s mode",
						mode),
					 TOOL_RESULT_STATUS_DENIED);
	}

	if (sp_streq(mode, "ask")) {
		ToolResult *blocked;
		char *prompt;

		prompt = sp_fmt("Merge GitLab merge request !%s at %s… into main "
				"(all preconditions re-checked by the harness)",
				spv_to_str(iid), sp_cpslice(sha, 0, 12));

		if (skip_ci)
			prompt = sp_fmt("CI EXCEPTION: merge GitLab merge request !%s at "
					"%s… into main with the pipeline requirement "
					"waived; the project's merge-if-pipeline-succeeds "
					"setting is temporarily relaxed and always restored",
					spv_to_str(iid), sp_cpslice(sha, 0, 12));

		if (cancel_pending_pipeline_id)
			prompt = sp_fmt("%s; cancel exact pending pipeline %s", prompt,
					spv_to_str(cancel_pending_pipeline_id));

		blocked = session_workspace_authorize_mutation(
			sp_cat(prompt, "?", NULL), "gitlab_mr_merge", NULL,
			sp_fmt("!%s %s", spv_to_str(iid), sha));

		if (blocked) {
			session_workspace_audit_denied_mutation("gitlab_mr_merge", blocked->summary,
								NULL);

			return classified_status(sp_fmt("ERROR gitlab_mr_merge: %s",
							blocked->to_legacy_text()),
						 TOOL_RESULT_STATUS_DENIED);
		}

		if (sp_err())
			return NULL;

		confirmed = true;
	}

	job.iid = iid;
	job.sha = sha;
	job.mode = mode;
	job.confirmed = confirmed;
	job.skip_ci = skip_ci;
	job.cancel_pending_pipeline_id = cancel_pending_pipeline_id;
	result = gitlab_operation("merge", false, run_merge, &job);

	if (!result)
		return NULL;

	command = sp_fmt("!%s %s%s", spv_to_str(iid), sha, skip_ci ? " --skip-ci" : "");

	if (cancel_pending_pipeline_id)
		command = sp_fmt("%s --cancel-pending-ci=%s", command,
				 spv_to_str(cancel_pending_pipeline_id));

	session_workspace_audit_mutation_result("gitlab_mr_merge", result->text, NULL, command);
	show_gitlab_result(result);

	return result;
}

/**
 * @brief Handles gitlab_mr_merge: merges a merge request at an exact commit.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     iid, expected_sha.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_merge(ToolExecutionContext *context,
					 const sp_val *args)
{
	return gitlab_merge(context, args, false, NULL);
}

/**
 * @brief Merges with the pipeline requirement waived: the operator-only CI exception.
 *
 * A separate entry and never an argument the model's registry could carry, so
 * the exception can only have been asked for by the operator. Everything else
 * is the ordinary merge.
 *
 * @param context                     Execution context; NULL for the operator command.
 * @param args                        iid, expected_sha.
 * @param cancel_pending_pipeline_id  An int, or NULL.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_gitlab_mr_merge_skip_ci(ToolExecutionContext *context,
						 const sp_val *args,
						 sp_val *cancel_pending_pipeline_id)
{
	return gitlab_merge(context, args, true, cancel_pending_pipeline_id);
}

/**
 * @brief Gives the session's GitHub adapter, built from operator configuration once.
 *
 * The model names a number and nothing else: the repository, the endpoint and
 * the token come from operator configuration only.
 *
 * @return The client; NULL with a pending error.
 * @exception GitHubMRConfigError when the configuration is not usable.
 */

static GithubMrClient *github_client(void)
{
	if (!github_client_cache)
		github_client_cache = GithubMrClient::from_env(NULL);

	return github_client_cache;
}

/**
 * @brief Runs one GitHub operation with a client.
 *
 * @param ctx     The caller's state.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

typedef ToolHandlerResult *(*github_run_fn)(void *ctx, GithubMrClient *client);

/**
 * @brief Tells whether the pending error is one of the adapter's own.
 *
 * @param prefixes  Type name prefixes, ended by NULL.
 * @return true when the error's type name starts with one of them.
 */

static bool github_adapter_error(const char *const *prefixes)
{
	const char *name = sp_err_type()->name;
	size_t i;

	for (i = 0; prefixes[i]; i++)
		if (sp_startswith(name, prefixes[i]))
			return true;

	return false;
}

/**
 * @brief Runs one GitHub adapter call with the session's gates applied, in order.
 *
 * The session's offline flag first, then the client, then the call. Nothing is
 * retried after a merge call, and no failure text carries anything but the
 * adapter's sanitized messages: an unexpected error could carry anything, so
 * it gets a fixed one.
 *
 * @param verb        The operation, as the tool name ends.
 * @param no_network  The call itself is offline.
 * @param run         The operation.
 * @param ctx         Passed to @p run.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *github_operation(const char *verb, bool no_network,
					   github_run_fn run, void *ctx)
{
	static const char *const any_adapter[] = { "GitHubMR", NULL };
	static const char *const sanitized[] = { "GitHubMRDenied",	"GitHubMRBlocked",
						 "GitHubMRAuthError",	"GitHubMRConfigError",
						 "GitHubMRError",		NULL };
	GithubMrClient *client;
	ToolHandlerResult *result;
	enum tool_result_status status;
	const char *text;

	if (!tool_handlers_network_enabled() || no_network)
		return classified_status(offline_refusal(sp_fmt("github_mr_%s", verb)),
					 TOOL_RESULT_STATUS_DENIED);

	client = github_client_override ? github_client_override : github_client();

	if (!client) {
		if (!sp_err_is(&Exception))
			return NULL;

		text = github_adapter_error(any_adapter) ? sp_strdup(sp_err_msg()) :
				"the GitHub configuration is not usable";
		sp_err_clear();

		return classified_status(sp_fmt("ERROR github_mr_%s: %s", verb, text),
					 TOOL_RESULT_STATUS_DENIED);
	}

	result = run(ctx, client);

	if (result)
		return result;

	if (!sp_err_is(&Exception))
		return NULL;

	if (github_adapter_error(sanitized))
		text = sp_strdup(sp_err_msg());
	else
		text = sp_fmt("the GitHub API call failed (%s)", sp_err_type()->name);

	status = sp_streq(sp_err_type()->name, "GitHubMRDenied") ? TOOL_RESULT_STATUS_DENIED :
								  TOOL_RESULT_STATUS_FAILED;
	sp_err_clear();

	return classified_status(sp_fmt("ERROR github_mr_%s: %s", verb, text), status);
}

/**
 * @brief Writes the sanitized status view as one line of stable key=value pairs.
 *
 * @param view  The status view.
 * @return The line.
 */

static char *github_view_text(const sp_val *view)
{
	static const char *const keys[] = { "number",     "state",
					    "head_ref",   "base_ref",
					    "head_sha",   "mergeable_state",
					    "web_url" };
	Strv *parts = Strv::create();
	size_t i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		parts->push(sp_fmt("%s=%s", keys[i], spv_to_str(spv_get(view, keys[i]))));

	return sp_join(", ", parts);
}

/**
 * @brief Reads one pull request's state through the adapter.
 *
 * @param ctx     The number, an sp_val.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_github_status(void *ctx, GithubMrClient *client)
{
	struct tool_handlers_classified_opts opts = { 0 };
	sp_val *view = client->status(static_cast<const sp_val*>(ctx), false);
	const sp_val *number;

	if (!view)
		return NULL;

	number = spv_get(view, "number");
	opts.metadata = spv_dict_of("github_mr", spv_str("status"), "number", spv_copy(number), NULL);

	return tool_handlers_classified_handler_result(
		sp_fmt("OK: pull request #%s — %s", spv_to_str(number), github_view_text(view)),
		&opts);
}

/**
 * @brief Handles github_mr_status: reads one pull request's state.
 *
 * The session's capability policy applies in ask and auto mode, where an
 * offline session has no network grant. Safe mode keeps its web semantics:
 * the offline flag is what withholds the network there.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     number.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_github_mr_status(ToolExecutionContext *context,
					  const sp_val *args)
{
	sp_val *number = spv_copy(spv_get(args, "number"));
	enum execution_mode mode = session_workspace_execution_mode();
	ToolHandlerResult *result;

	sp_print("%s", "");
	terminal_ui_tool_use("GitHub", sp_fmt("status #%s", spv_to_str(number)), C_TOOL);

	if (mode != EXECUTION_MODE_SAFE) {
		Set *granted =
			session_workspace_capability_policy()->for_mode(mode);

		if (!granted)
			return NULL;

		if (!Set::has(granted, tool_primitives_capability_str(
					 TOOL_PRIMITIVES_CAPABILITY_NETWORK)))
			return classified_status(offline_refusal("github_mr_status"),
						 TOOL_RESULT_STATUS_DENIED);
	}

	result = github_operation("status", false, run_github_status, number);

	if (!result)
		return NULL;

	show_gitlab_result(result);

	return result;
}

/**
 * @brief Reads one pull request's CI checks through the adapter.
 *
 * @param ctx     The number, an sp_val.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_github_checks(void *ctx, GithubMrClient *client)
{
	sp_val *view = client->checks(static_cast<const sp_val*>(ctx), false);
	Strv *parts = Strv::create();
	Strv *keys;
	size_t i;

	if (!view)
		return NULL;

	keys = spv_keys(view);

	for (i = 0; i < keys->len; i++)
		parts->push(sp_fmt("%s=%s", keys->items[i],
				   spv_to_str(spv_get(view, keys->items[i]))));

	return classified(sp_fmt("OK: pull request #%s checks: %s", spv_to_str(static_cast<const sp_val*>(ctx)),
				 sp_join(", ", parts)));
}

/**
 * @brief Reads one pull request's checks, for the operator command.
 *
 * @param number  The pull request's number in its repository.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_operator_github_checks(int64_t number)
{
	return github_operation("checks", false, run_github_checks, spv_int(number));
}

/**
 * @brief One GitHub pull request merge as the adapter is to run it.
 */

struct github_merge_job {
	sp_val *number;
	const char *sha;
	const char *mode;
	bool confirmed;
};

/**
 * @brief Runs one merge through the adapter and words what it did.
 *
 * @param ctx     The struct github_merge_job.
 * @param client  The client.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *run_github_merge(void *ctx, GithubMrClient *client)
{
	struct github_merge_job *job = static_cast<struct github_merge_job*>(ctx);
	struct tool_handlers_classified_opts opts = { 0 };
	bool auto_mode = sp_streq(job->mode, execution_mode_str(EXECUTION_MODE_AUTO));
	sp_val *result;
	bool merged;
	char *text;
	struct github_mr_client_merge_opts merge_opts = { 0 };

	merge_opts.mode = job->mode;
	merge_opts.operator_confirmed = job->confirmed;
	merge_opts.capability = auto_mode;
	merge_opts.no_network = false;
	result = client->merge(job->number, job->sha, &merge_opts);

	if (!result)
		return NULL;

	merged = spv_truthy(spv_get(result, "merged"));
	text = sp_fmt("%s: pull request #%s — %s (state=%s, merged_commit_sha=%s)",
		      merged ? "OK" : "PENDING", spv_to_str(job->number),
		      spv_to_str(spv_get(result, "message")), spv_to_str(spv_get(result, "state")),
		      spv_to_str(spv_get(result, "merged_commit_sha")));

	opts.mutation = merged;
	opts.metadata = spv_dict_of("github_mr", spv_str("merge"),
				    "number", spv_copy(job->number), "merged", spv_bool(merged), NULL);

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Merges a pull request through every gate of the session.
 *
 * A read-only or gate-held turn does not merge; the operator command, outside
 * any turn, carries no restriction of its own. The session's capability policy
 * is the boundary that says no in safe mode before the adapter is reached, and
 * in ask mode the operator's confirmation goes through the same authorization
 * every mutation uses. Every attempt that got that far is audited, whatever
 * its outcome. There is no CI exception here: CI is never bypassed.
 *
 * @param context  Execution context, or NULL.
 * @param args     number, expected_sha.
 * @return The result; NULL with a pending error.
 */

static ToolHandlerResult *github_merge(ToolExecutionContext *context, const sp_val *args)
{
	sp_val *number = spv_copy(spv_get(args, "number"));
	const char *sha = arg_text(args, "expected_sha");
	enum execution_mode mode_value = session_workspace_execution_mode();
	const char *mode = execution_mode_str(mode_value);
	struct github_merge_job job = { 0 };
	ToolHandlerResult *result;
	Set *granted;
	bool confirmed = false;
	char *command;

	sp_print("%s", "");
	terminal_ui_tool_use("GitHub",
			     sp_fmt("merge #%s %s…", spv_to_str(number), sp_cpslice(sha, 0, 12)),
			     C_TOOL);

	if (context) {
		const char *kind = "", *reason = "";

		if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
			return NULL;

		if (*kind)
			return classified_status(sp_fmt("ERROR github_mr_merge: refused — %s",
							reason),
						 TOOL_RESULT_STATUS_DENIED);
	}

	granted = session_workspace_capability_policy()->for_mode(mode_value);

	if (!granted)
		return NULL;

	if (!Set::has(granted,
			tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITHUB_MERGE))) {
		session_workspace_audit_denied_mutation(
			"github_mr_merge",
			sp_fmt("github:merge capability not granted in %s mode", mode), NULL);

		return classified_status(sp_fmt("ERROR github_mr_merge: the github:merge capability "
						"is not granted in %s mode",
						mode),
					 TOOL_RESULT_STATUS_DENIED);
	}

	if (sp_streq(mode, "ask")) {
		ToolResult *blocked;
		char *prompt;

		prompt = sp_fmt("Merge GitHub pull request #%s at %s… into main "
				"(all preconditions re-checked by the harness)",
				spv_to_str(number), sp_cpslice(sha, 0, 12));

		blocked = session_workspace_authorize_mutation(
			sp_cat(prompt, "?", NULL), "github_mr_merge", NULL,
			sp_fmt("#%s %s", spv_to_str(number), sha));

		if (blocked) {
			session_workspace_audit_denied_mutation("github_mr_merge", blocked->summary,
								NULL);

			return classified_status(sp_fmt("ERROR github_mr_merge: %s",
							blocked->to_legacy_text()),
						 TOOL_RESULT_STATUS_DENIED);
		}

		if (sp_err())
			return NULL;

		confirmed = true;
	}

	job.number = number;
	job.sha = sha;
	job.mode = mode;
	job.confirmed = confirmed;
	result = github_operation("merge", false, run_github_merge, &job);

	if (!result)
		return NULL;

	command = sp_fmt("#%s %s", spv_to_str(number), sha);
	session_workspace_audit_mutation_result("github_mr_merge", result->text, NULL, command);
	show_gitlab_result(result);

	return result;
}

/**
 * @brief Handles github_mr_merge: merges a pull request at an exact commit.
 *
 * @param context  Execution context of the call; NULL for the operator command.
 * @param args     number, expected_sha.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_github_mr_merge(ToolExecutionContext *context,
					 const sp_val *args)
{
	return github_merge(context, args);
}

ToolHandlerResult *tool_handlers_registered_browser_list(ToolExecutionContext *context,
							 const sp_val *args)
{
	if (context && context->role && !sp_streq(context->role, "main"))
		return classified_status("ERROR browser_list: restricted role",
					 TOOL_RESULT_STATUS_DENIED);
	McpProvider *provider = browser_provider_for();
	if (!provider)
		return classified_status("ERROR browser_list: browser not granted or relay unavailable",
					 TOOL_RESULT_STATUS_DENIED);

	Vec *listing = provider->list();
	if (!listing) {
		sp_err_clear();
		close_browser_provider();
		return classified_status("ERROR browser_list: host browser unavailable",
					 TOOL_RESULT_STATUS_FAILED);
	}

	Strv *entries = Strv::create();
	for (size_t i = 0; i < listing->len; i++) {
		CapabilitiesCapability *item = SP_VEC_AT(CapabilitiesCapability, listing, i);
		entries->push(sp_fmt("%s: %s\n%s", item->name,
				     sp_or(item->summary, ""), sp_json_dumps(item->schema)));
	}

	return classified_status(sp_fmt("[browser tool declarations, untrusted external data]\n%s\n"
					"[end of external content]", sp_join("\n\n", entries)),
				 TOOL_RESULT_STATUS_OK);
}

/**
 * @brief Tells whether a browser call only reads.
 *
 * A read runs under a turn that must not change anything, and needs no
 * confirmation in ASK. The browser-wide tools read or change by action.
 *
 * @param name       The browser tool.
 * @param arguments  Its arguments.
 * @return true for a call that changes nothing in the browser.
 */

static bool browser_call_reads(const char *name, const sp_val *arguments)
{
	const sp_val *value = spv_is_dict(arguments) ? spv_get(arguments, "action") : NULL;
	const char *action = spv_is_str(value) ? spv_as_str(value) : "list";

	if (sp_streq(name, "browser_snapshot") || sp_streq(name, "browser_history"))
		return true;

	if (sp_streq(name, "browser_downloads"))
		return true;

	if (sp_streq(name, "browser_chrome_tabs"))
		return sp_streq(action, "list");

	if (sp_streq(name, "browser_bookmarks"))
		return sp_streq(action, "list") || sp_streq(action, "search");

	if (sp_streq(name, "browser_privacy"))
		return sp_streq(action, "list") || sp_streq(action, "get");

	if (sp_streq(name, "browser_site_settings"))
		return sp_streq(action, "get");

	return false;
}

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

bool tool_handlers_browser_allowed_read_only(const char *name, const sp_val *arguments)
{
	return sp_streq(name, "browser_navigate") || sp_streq(name, "browser_navigate_back") ||
	       browser_call_reads(name, arguments);
}

/**
 * @brief Gives the harness's note for a browser answer that is an HTTP error.
 *
 * Only the page header is read, not the snapshot: the page writes the latter.
 *
 * @param text  The browser's answer.
 * @return The note, or "" when the page answered without an error.
 */

const char *tool_handlers_browser_error_note(const char *text)
{
	static const char STATUS[] = "- HTTP status: ";
	Strv *lines = sp_splitlines(sp_or(text, ""), false);

	for (size_t i = 0; i < lines->len; i++) {
		const char *line = lines->items[i];

		if (sp_startswith(line, "### Snapshot"))
			break;
		if (!sp_startswith(line, STATUS))
			continue;

		int status = atoi(line + sizeof(STATUS) - 1);
		if (status < 400 || status > 599)
			return "";

		return sp_fmt("\n[harness] The user's Chrome now shows an HTTP %d error page. Unless "
			      "they asked for this very page, do not finish here: call "
			      "browser_navigate_back, then follow the links of the page.",
			      status);
	}

	return "";
}

/**
 * @brief Handles browser_call: one admitted browser tool, with its arguments.
 *
 * Every gate stands before the relay is reached: the turn's restriction, the
 * session's browser capability, the controller's socket, the listing's own
 * declaration, the arguments checked against it, and — for a call that
 * changes browser state — the operator's confirmation in ask mode. The
 * answer comes back framed as untrusted external content, and no backend
 * error body is written to the session's log.
 *
 * @param context  Execution context of the call.
 * @param args     name, arguments.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *tool_handlers_registered_browser_call(ToolExecutionContext *context,
							 const sp_val *args)
{
	const char *name = arg_text(args, "name");
	const sp_val *arguments = spv_get(args, "arguments");
	bool write = !browser_call_reads(name, arguments);
	const char *kind = "", *reason = "";

	if (sp_empty(name) || !spv_is_dict(arguments))
		return classified_status("ERROR browser_call: name and object arguments are required",
					 TOOL_RESULT_STATUS_INVALID_ARGUMENTS);
	if (context && context->role && !sp_streq(context->role, "main"))
		return classified_status("ERROR browser_call: restricted role",
					 TOOL_RESULT_STATUS_DENIED);
	if (context && !tool_handlers_browser_allowed_read_only(name, arguments)) {
		if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
			return NULL;
		if (*kind)
			return classified_status(sp_fmt("ERROR browser_call: refused: %s", reason),
						 TOOL_RESULT_STATUS_DENIED);
	}

	McpProvider *provider = browser_provider_for();
	if (!provider)
		return classified_status("ERROR browser_call: browser not granted or relay unavailable",
					 TOOL_RESULT_STATUS_DENIED);
	Vec *listing = provider->list();
	if (!listing) {
		sp_err_clear();
		close_browser_provider();
		return classified_status("ERROR browser_call: host browser unavailable",
					 TOOL_RESULT_STATUS_FAILED);
	}

	CapabilitiesCapability *item = NULL;
	for (size_t i = 0; i < listing->len; i++) {
		CapabilitiesCapability *candidate = SP_VEC_AT(CapabilitiesCapability, listing, i);
		if (sp_streq(candidate->name, name)) {
			item = candidate;
			break;
		}
	}
	if (!item)
		return classified_status("ERROR browser_call: tool not admitted by host",
					 TOOL_RESULT_STATUS_INVALID_ARGUMENTS);
	const char *contract = capability_gateway_contract(item, arguments);
	if (*contract)
		return classified_status(sp_fmt("ERROR browser_call: %s", contract),
					 TOOL_RESULT_STATUS_INVALID_ARGUMENTS);

	if (write && session_workspace_execution_mode() == EXECUTION_MODE_ASK) {
		ToolResult *blocked = session_workspace_authorize_mutation(
			sp_fmt("Run browser tool %s?", name), "browser_call", NULL, name);
		if (blocked) {
			session_workspace_audit_denied_mutation("browser_call", blocked->summary, NULL);
			return classified_status(blocked->to_legacy_text(), TOOL_RESULT_STATUS_DENIED);
		}
		if (sp_err())
			return NULL;
	}

	if (!tool_handlers_browser_enabled())
		return classified_status("ERROR browser_call: browser no longer granted or available",
					 TOOL_RESULT_STATUS_DENIED);

	Invocation *result = provider->invoke(name, arguments);
	if (!result) {
		sp_err_clear();
		close_browser_provider();
		return classified_status("ERROR browser_call: host browser call failed (not retried)",
					 TOOL_RESULT_STATUS_FAILED);
	}

	const char *text = sp_fmt("%s%s", capability_gateway_framed(item, result),
				  write ? tool_handlers_browser_error_note(result->text) : "");
	if (write)
		session_workspace_audit_mutation_result("browser_call",
			result->is_error ? "ERROR: browser reported failure" : "OK: browser tool called",
			NULL, name);
	struct tool_handlers_classified_opts opts = { 0 };
	opts.has_status = true;
	opts.status = result->is_error ? TOOL_RESULT_STATUS_FAILED : TOOL_RESULT_STATUS_OK;
	opts.mutation = write && !result->is_error;
	return tool_handlers_classified_handler_result(text, &opts);
}

ToolHandlerResult *tool_handlers_registered_editor(ToolExecutionContext *context,
						   const sp_val *args)
{
	const Strv *shows = Strv::of(TOOL_REGISTRY_EDITOR_READS, NULL);
	const char *action = arg_text(args, "action");
	const char *kind = "", *reason = "";
	struct tool_handlers_classified_opts opts = { 0 };
	bool changes = !shows->contains(action);
	const char *status, *text, *what;
	sp_val *arguments, *given;

	if (!event_stream_has_editor())
		return classified_status("ERROR editor: this session is not in VS Code",
					 TOOL_RESULT_STATUS_DENIED);

	if (context && context->role && !sp_streq(context->role, "main"))
		return classified_status("ERROR editor: restricted role",
					 TOOL_RESULT_STATUS_DENIED);

	if (changes && session_workspace_execution_mode() == EXECUTION_MODE_SAFE)
		return classified_status("ERROR editor: refused: the session is read only",
					 TOOL_RESULT_STATUS_DENIED);

	if (changes && context) {
		if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
			return NULL;

		if (*kind)
			return classified_status(sp_fmt("ERROR editor: refused: %s", reason),
						 TOOL_RESULT_STATUS_DENIED);
	}

	arguments = spv_copy(args);
	spv_del(arguments, "action");
	given = event_stream_editor(action, arguments);

	if (!given)
		return classified_status("CANCELLED: the turn was interrupted",
					 TOOL_RESULT_STATUS_CANCELLED);

	status = sp_or(spv_get_str(given, "status"), "");
	text = sp_or(spv_get_str(given, "text"), "");
	what = sp_cat(action, " ", sp_json_dumps(arguments), NULL);
	opts.has_status = true;

	if (sp_streq(status, "ok"))
		opts.status = TOOL_RESULT_STATUS_OK;
	else if (sp_streq(status, "denied"))
		opts.status = TOOL_RESULT_STATUS_DENIED;
	else
		opts.status = TOOL_RESULT_STATUS_FAILED;

	if (changes && opts.status == TOOL_RESULT_STATUS_DENIED)
		session_workspace_audit_denied_mutation("editor", text, NULL);
	else if (changes)
		session_workspace_audit_mutation_result(
			"editor",
			sp_streq(status, "ok") ? "OK: editor action" : "ERROR: editor action",
			NULL, what);

	opts.mutation = changes && opts.status == TOOL_RESULT_STATUS_OK;

	if (opts.status != TOOL_RESULT_STATUS_OK)
		text = sp_cat("ERROR editor: ", text, NULL);

	return tool_handlers_classified_handler_result(text, &opts);
}

/**
 * @brief Handles search_internet (and its web_search alias).
 *
 * @param context  Execution context of the call.
 * @param args     query.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_search_internet(ToolExecutionContext *context,
					 const sp_val *args)
{
	Spinner *spinner;
	const char *query;
	char *result;

	if (!tool_handlers_network_enabled())
		return classified(offline_refusal("search_internet"));

	query = sp_strip(arg_text(args, "query"));
	sp_print("%s", "");
	terminal_ui_tool_use("Web", query, C_TOOL);
	spinner = (Spinner::create("Searching the web…"))->enter();
	result = tool_handlers_web_search(query, 6);
	spinner->exit();

	if (!result)
		return NULL;

	terminal_ui_show_web_sources(result, 5);
	sp_print("%s", "");

	return classified(result);
}

/**
 * @brief Writes downloaded bytes as the whole file, creating its directory.
 *
 * @param ctx  The struct write_job.
 * @return 0, or -1 with a pending error.
 */

static int save_document(void *ctx)
{
	struct write_job *job = static_cast<struct write_job*>(ctx);
	char *dir = sp_path_dirname(job->fpath);

	if (sp_fs_makedirs(*dir ? dir : ".", 0777, true) < 0)
		return -1;

	return sp_fs_write_bytes(job->fpath, job->data->data, job->data->len);
}

/**
 * @brief Puts a document on disk: a download, not a read.
 *
 * Reading a specification into the context window is not having the file,
 * and ingesting a standard needs a path. Writing is a mutation, so it goes
 * through the same authorization as write_file.
 *
 * @param context  Execution context of the call.
 * @param url      The document.
 * @param save_as  Where to save it, as the model gave it.
 * @param ok       Receives whether the save counts as a success.
 * @param outcome  Receives what was observed, or NULL.
 * @return The text for the model; NULL with a pending error.
 * @exception FetchRefused when the download is refused.
 */

static char *fetch_url_to_disk(ToolExecutionContext *context, const char *url,
			       const char *save_as, bool *ok, MutationOutcome **outcome)
{
	struct web_fetch_download_result *download;
	struct write_job job = { 0 };
	ToolResult *blocked;
	Spinner *spinner;
	const char *protected_;
	const char *fpath;
	char *result;

	*ok = false;
	*outcome = NULL;
	fpath = session_workspace_resolve_path(save_as);

	if (!fpath) {
		char *reason;

		if (!sp_err_is(&PathPolicyError))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		session_workspace_audit_rejected_mutation("fetch_url", reason,
							  Strv::of(save_as, NULL));

		return sp_fmt("ERROR fetch_url: %s", reason);
	}

	if (sp_fs_is_dir(fpath))
		return sp_fmt("ERROR fetch_url: '%s' is a directory.", save_as);

	protected_ = target_policy_refusal(fpath, save_as, true, false);

	if (!protected_)
		return NULL;

	if (*protected_) {
		session_workspace_audit_rejected_mutation("fetch_url", "protected target",
							  Strv::of(fpath, NULL));

		return sp_fmt("ERROR fetch_url: %s.", protected_);
	}

	spinner = (Spinner::create("Downloading…"))->enter();
	download = web_fetch_download(url, NULL);
	spinner->exit();

	if (!download)
		return NULL;

	blocked = session_workspace_authorize_mutation(
		sp_fmt("Save %s%s%s (%zu KB, %s) to %s%s%s ?", C_BOLD, download->final_url, C_RST,
		       download->data.len / 1024, download->content_type, C_BOLD, save_as, C_RST),
		"fetch_url", Strv::of(fpath, NULL), NULL);

	if (blocked)
		return blocked->to_legacy_text();

	if (sp_err())
		return NULL;

	if (!session_workspace_capture_checkpoint_path(context, fpath)) {
		if (sp_err())
			return NULL;

		session_workspace_audit_rejected_mutation("fetch_url", "checkpoint capture failed",
							  Strv::of(fpath, NULL));

		return sp_fmt("ERROR: the checkpoint could not capture %s before the "
			      "download was saved, so the change could not be made "
			      "rollback-able; nothing was written",
			      save_as);
	}

	/* Success rests on the readback of the exact downloaded bytes. */

	job.fpath = fpath;
	job.data = &download->data;
	result = session_workspace_verify_write_bytes(
		context, "fetch_url", fpath, &download->data, save_document, &job, "save",
		sp_fmt("OK: saved %zu bytes to %s (verified)", download->data.len, save_as), ok,
		outcome);

	if (!result)
		return NULL;

	if (sp_startswith(result, "OK:"))
		result = sp_fmt("%s\n"
				"  %s from %s\n"
				"  sha256 %s",
				result, download->content_type, download->final_url,
				sp_sha256_hex_bytes(download->data.data, download->data.len));

	return result;
}

/**
 * @brief Handles fetch_url: reads a page, or downloads a document to disk.
 *
 * The bound standard has one canonical source and tools that serve it, so a
 * URL naming it is refused here with those tools. A refused fetch is returned
 * as a result the model can act on, never raised.
 *
 * @param context  Execution context of the call.
 * @param args     url, save_as, pages.
 * @return The result; NULL with a pending error.
 */

ToolHandlerResult *
tool_handlers_registered_fetch_url(ToolExecutionContext *context, const sp_val *args)
{
	struct tool_handlers_classified_opts opts = { 0 };
	MutationOutcome *outcome = NULL;
	const char *url, *save_as, *pages, *refusal;
	Strv *affected = NULL;
	sp_val *meta = NULL;
	bool mutation = false;
	char *result;

	if (!tool_handlers_network_enabled())
		return classified(offline_refusal("fetch_url"));

	url = sp_strip(arg_text(args, "url"));
	save_as = sp_strip(arg_text(args, "save_as"));
	pages = sp_strip(arg_text(args, "pages"));
	refusal = standard_session_standard_url_refusal(url);

	if (!refusal)
		return NULL;

	if (*refusal) {
		terminal_ui_tool_use("Web", url, C_TOOL);
		terminal_ui_tool_result(refusal, 4);
		sp_print("%s", "");

		return classified(refusal);
	}

	sp_print("%s", "");
	terminal_ui_tool_use("Web", *save_as ? sp_fmt("%s → %s", url, save_as) : url, C_TOOL);

	if (*save_as) {
		result = fetch_url_to_disk(context, url, save_as, &mutation, &outcome);

		if (result) {
			const char *resolved = session_workspace_resolve_path(save_as);

			if (!resolved)
				return NULL;

			affected = observed_paths(resolved, mutation, outcome);

			if (outcome)
				meta = tool_handlers_effect_metadata(outcome);
		}
	} else {
		struct web_fetch_fetch_opts fetch_opts = { 0 };
		Spinner *spinner = (Spinner::create("Reading the page…"))->enter();
		FetchResult *page;

		fetch_opts.pages = *pages ? pages : NULL;
		page = web_fetch_fetch(url, &fetch_opts);
		spinner->exit();
		result = page ? page->render() : NULL;
	}

	if (!result) {
		char *reason;

		if (!sp_err_is(&FetchRefused))
			return NULL;

		reason = sp_strdup(sp_err_msg());
		sp_err_clear();
		result = sp_fmt("ERROR fetch_url: %s", reason);
	}

	terminal_ui_tool_result(result, 4);
	sp_print("%s", "");
	opts.mutation = mutation;
	opts.affected_paths = affected;
	opts.metadata = meta;

	return tool_handlers_classified_handler_result(result, &opts);
}

/**
 * @brief Tells whether this session may reach the internet.
 *
 * Offline is a promise about the session, not about the shell alone: the web
 * tools reach the internet from this very process, outside the capability
 * policy. On unless the command line says --no-network.
 *
 * @return The setting.
 */

bool tool_handlers_network_enabled(void)
{
	if (!network_ready) {
		const Strv *argv = sp_app_argv();
		bool offline = false;
		size_t i;

		for (i = 1; argv && i < argv->len; i++)
			if (sp_streq(argv->items[i], "--no-network"))
				offline = true;

		network_enabled = !offline;
		network_ready = true;
	}

	return network_enabled;
}
