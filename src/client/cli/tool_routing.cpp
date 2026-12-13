/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The tool registry, its routing, and the coding core's host ports.
 */

#include <client/cli/tool_routing.h>

#include <common/sp_fs.h>

#include <client/agent/host.h>
#include <client/agent/integration/agent_context.h>
#include <client/cli/chat_settings.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_handlers.h>
#include <client/evidence/agent_recording.h>
#include <client/harness/capability_gateway.h>
#include <client/harness/control_plane.h>
#include <client/harness/observation_ledger.h>
#include <client/harness/runtime_status.h>
#include <client/harness/safeguards/control_overrides.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/sandbox/session_scratch.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <client/models/anthropic_client.h>
#include <client/models/model_backend.h>
#include <client/models/openai_client.h>
#include <client/runtime/cancellation.h>
#include <client/standard/standard_tools.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/state/workspace_knowledge.h>
#include <client/task/classification/request_scope.h>
#include <client/task/work_phase.h>
#include <client/task/working_state.h>

#define C_ACCENT TERMINAL_UI_C_ACCENT
#define C_BOLD TERMINAL_UI_C_BOLD
#define C_RST TERMINAL_UI_C_RST
#define C_TOOL TERMINAL_UI_C_TOOL

static struct tool_registry *tool_registry;
static struct tool_router *tool_router;
static struct sp_vec *canonical_tools;
static sp_val *tools;

static struct tool_execution_context *execution_context(struct agent_context *agent_context,
							sp_val *cache, const char *task_id,
							struct trace_emitter *trace,
							const char *tool_call_id,
							struct cancellation_token *cancellation,
							struct work_phase_ledger *phase_ledger);

/**
 * @brief Tells whether a mutation effect means the mutation did not land as asked.
 *
 * @param effect  The "mutation_effect" value as text.
 * @return true for "partial", "unverified" and "failed".
 */

static bool effect_failed(const char *effect)
{
	return sp_streq(effect, "partial") || sp_streq(effect, "unverified") ||
	       sp_streq(effect, "failed");
}

/**
 * @brief Projects a router result into the core's canonical audit record.
 *
 * The model reads the model content, not the text, which may be the full
 * stored result. The coding tools' result policy sits above the core's output
 * caps, so this projection keeps the exact string shown to the model.
 *
 * @param envelope   The router's result.
 * @param arguments  The call's arguments, a dict.
 * @return The record.
 */

struct tool_record *tool_routing_envelope_to_record(const struct tool_result_envelope *envelope,
						    const sp_val *arguments)
{
	sp_val *metadata = envelope->metadata ? spv_copy(envelope->metadata) : spv_dict();
	const sp_val *effect_value = spv_get(metadata, "mutation_effect");
	const char *effect = spv_truthy(effect_value) ? spv_to_str(effect_value) : "";
	bool failed = effect_failed(effect) ||
		      spv_truthy(spv_get(metadata, "mutation_recovery_failed"));
	bool observed = spv_truthy(spv_get(metadata, "mutation_observed"));
	struct sp_strv *changed_paths;
	sp_val *original_arguments;
	const sp_val *command;
	struct tool_record *record;

	if (sp_streq(effect, "noop")) {
		changed_paths = sp_strv_new();
	} else if (failed || observed) {
		changed_paths = sp_strv_copy(envelope->affected_paths);

		if (!changed_paths->len && spv_truthy(spv_get(metadata, "mutation_path")))
			sp_strv_push(changed_paths, spv_to_str(spv_get(metadata, "mutation_path")));
	} else {
		changed_paths = sp_strv_copy(envelope->affected_paths);
	}

	original_arguments = arguments ? spv_copy(arguments) : spv_dict();
	command = spv_get(original_arguments, "command");
	record = tool_record_new(envelope->tool_call_id, envelope->tool_name, original_arguments,
				 envelope->model_content, envelope->success && !failed);
	record->refused = sp_set_has(tool_router_not_executed(),
				     tool_result_status_str(envelope->status));
	record->changed_paths = changed_paths;
	record->read_paths = sp_strv_copy(envelope->read_paths);

	if (sp_set_has(tool_registry_command_tools(), envelope->tool_name) && spv_is_str(command))
		record->command = spv_as_str(command);

	record->exit_code = envelope->exit_code;
	record->timed_out = envelope->status == TOOL_RESULT_STATUS_TIMEOUT;
	record->metadata = metadata;

	return record;
}

/**
 * @brief Gives the label the terminal shows for a coding tool.
 *
 * @param name  Tool name.
 * @return The label; the name itself for a tool without one.
 */

static const char *core_label(const char *name)
{
	static const char *const labels[][2] = {
		{ "read_file", "Read" },	 { "search_files", "Search" },
		{ "patch", "Update" },		 { "write_file", "Write" },
		{ "delete_file", "Delete" },	 { "terminal", "Terminal" },
		{ "search_internet", "Web search" }, { "fetch_url", "Web read" },
	};
	size_t i;

	for (i = 0; i < sizeof(labels) / sizeof(labels[0]); i++)
		if (sp_streq(name, labels[i][0]))
			return labels[i][1];

	return name;
}

/**
 * @brief Writes an argument as text, a value that is not one as falsy.
 *
 * @param arguments  The call's arguments.
 * @param key        The argument.
 * @param fallback   Text for an absent or falsy argument.
 * @return The text.
 */

static const char *arg_text_or(const sp_val *arguments, const char *key, const char *fallback)
{
	const sp_val *value = spv_get(arguments, key);

	return spv_truthy(value) ? spv_to_str(value) : fallback;
}

/**
 * @brief Summarises a coding call for its terminal line.
 *
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @return The summary.
 */

static const char *core_summary(const char *name, const sp_val *arguments)
{
	if (sp_streq(name, "terminal"))
		return arg_text_or(arguments, "command", "");

	if (sp_streq(name, "search_files")) {
		const char *pattern = spv_has(arguments, "pattern") ?
					      spv_to_str(spv_get(arguments, "pattern")) : "";

		return sp_fmt("%s  %s", pattern, arg_text_or(arguments, "path", "."));
	}

	if (sp_streq(name, "search_internet"))
		return arg_text_or(arguments, "query", "");

	if (sp_streq(name, "fetch_url"))
		return arg_text_or(arguments, "url", "");

	return arg_text_or(arguments, "path", "");
}

/**
 * @brief The ports' shared state for one coding turn.
 */

struct coding_turn {
	struct agent_context *agent_context;
	sp_val *cache;
	tool_routing_record_fn record;
	void *record_ctx;

	/** Where the terminal call last authorised runs. */

	const char *command_cwd;

	/** The last command run and what it was seen to write, or NULL. */

	const char *written_command;
	sp_val *written;

	/**
	 * The observed effect of the mutation the current call ran. The core
	 * runs one call at a time, authorise, port, record, so one slot emptied
	 * when a call starts and when its record is taken can never hand one
	 * call's effect to another.
	 */

	sp_val *call_effect;

	/**
	 * Calls this turn let run, against the turn's max_tool_actions. The
	 * core checks its bound only between model rounds, so a batch could
	 * overrun it; refusing here stops the call before any side effect.
	 */

	int64_t executed;
	struct ledger *ledger;
	sp_val *observing; /**< Keys the current call would observe, or NULL. */
	struct spear_host *host;
	struct control_plane_door capabilities;
	struct control_plane_door knowledge;
	struct control_plane_door status;
	struct runtime_status_door *status_door;
};

/**
 * @brief Gives the execution context a coding call is judged and run in.
 *
 * @param turn  The turn's state.
 * @return The context; NULL with a pending error.
 */

static struct tool_execution_context *turn_context(struct coding_turn *turn)
{
	struct agent_context *ac = turn->agent_context;

	return execution_context(ac, turn->cache, ac ? agent_context_task_id(ac) : NULL, NULL,
				 NULL, ac ? ac->cancellation : NULL, ac ? ac->work_phase : NULL);
}

/**
 * @brief Enters a named harness step on the liveness clock.
 *
 * The watchdog then judges authorisation, a write, a delete or the post-tool
 * evidence by its own allowance and names it if it overruns, instead of
 * reading it as provider silence. The task id travels with the step, so an
 * overrun's notice names the turn it interrupted.
 *
 * @param turn  The turn's state.
 * @param name  Name of the step.
 * @return The step to close; NULL with a pending error.
 */

static struct liveness_step *step_enter(struct coding_turn *turn, const char *name)
{
	struct agent_context *ac = turn->agent_context;

	return liveness_harness_step_enter(terminal_ui_liveness(), name, NULL,
					   ac ? agent_context_task_id(ac) : NULL);
}

/**
 * @brief Closes a harness step, keeping any pending error.
 *
 * @param step  What step_enter() returned.
 */

static void step_exit(struct liveness_step *step)
{
	struct sp_err_state *saved = sp_err_fetch();

	liveness_harness_step_exit(terminal_ui_liveness(), step);
	sp_err_restore(saved);
}

/**
 * @brief Resolves a path as the read purpose of the resolve port does.
 *
 * @param ctx   The turn's state.
 * @param path  Path as the call gave it.
 * @return The absolute path; NULL with a pending error.
 */

static const char *resolve_for_read(void *ctx, const char *path);

/**
 * @brief The authorise port: the router's verdict and the turn's tool budget.
 *
 * @param ctx        The turn's state.
 * @param name       Tool name.
 * @param arguments  The call's arguments.
 * @param cwd        Where a terminal call runs, or NULL.
 * @return NULL to allow, else the refusal; NULL with a pending error.
 */

static const char *port_authorize(void *ctx, const char *name, sp_val *arguments, const char *cwd)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct agent_context *ac = turn->agent_context;
	struct tool_execution_context *context;
	struct workspace *workspace;
	struct liveness_step *step;
	const char *answer = NULL;
	int64_t limit;
	sp_val *keys;
	bool mutating = sp_streq(name, "patch") || sp_streq(name, "write_file") ||
			sp_streq(name, "delete_file");

	terminal_ui_tool_step(core_label(name), core_summary(name, arguments),
			      mutating ? C_ACCENT : C_TOOL);
	step = step_enter(turn, "authorize");

	if (!step)
		return NULL;

	context = turn_context(turn);

	if (!context)
		goto out;

	if (!sp_empty(cwd)) {
		const char *start = cwd;

		if (sp_streq(name, "terminal")) {
			const char *bind, *moved;

			start = session_workspace_session_start(cwd, &bind, &moved);
		}

		context->metadata = spv_copy(context->metadata);
		spv_set_str(context->metadata, "command_cwd", start);
	}

	if (sp_streq(name, "terminal"))
		turn->command_cwd = cwd;

	turn->call_effect = spv_dict();
	turn->observing = NULL;
	limit = ac ? ac->max_tool_actions : 0;

	if (limit && turn->executed >= limit) {
		if (ac && ac->observer && ac->observer->notice)
			ac->observer->notice(ac->observer->self, "tool_budget_refused",
					     spv_dict_of("tool", spv_str(name), "executed",
							 spv_int(turn->executed), "limit",
							 spv_int(limit), NULL));

		answer = sp_fmt("the turn's tool budget is spent: %lld of "
				"%lld calls ran. Nothing more runs this turn; "
				"stop calling tools and give the handoff: what is "
				"done, what remains, and the next step.",
				(long long)turn->executed, (long long)limit);
		goto out;
	}

	if (!tool_routing_tool_router())
		goto out;

	answer = tool_router_authorize(tool_router, context, name, arguments, "coding");

	if (answer || sp_err())
		goto out;

	workspace = session_workspace_workspace();

	if (sp_empty(cwd) && !workspace) {
		sp_raise(&AttributeError, "'NoneType' object has no attribute 'root'");
		goto out;
	}

	keys = observation_ledger_observations(name, arguments,
					       !sp_empty(cwd) ? cwd : workspace->root,
					       resolve_for_read, turn, turn->ledger->generation);

	if (sp_err())
		goto out;

	/*
	 * Re-observing an unchanged file is not an authorisation violation:
	 * the observation is recorded only after it succeeds.
	 */

	turn->observing = keys;
	turn->executed++;

out:
	step_exit(step);

	return answer;
}

/**
 * @brief The resolve port: the workspace policy for one path.
 *
 * A read or a working directory beyond the declared trees is vetted as an
 * outside read before the refusal stands.
 *
 * @param ctx      The turn's state.
 * @param path     Path as the call gave it.
 * @param purpose  "read", "write" or "workdir".
 * @return The absolute path; NULL with a pending error.
 * @exception PathPolicyError when the path is refused.
 */

static const char *port_resolve(void *ctx, const char *path, const char *purpose)
{
	struct sp_err_state *original;
	const char *resolved = session_workspace_resolve_path(path);
	const char *outside;

	if (resolved)
		return resolved;

	if (!sp_err_is(&PathPolicyError))
		return NULL;

	if (!sp_streq(purpose, "read") && !sp_streq(purpose, "workdir"))
		return NULL;

	original = sp_err_fetch();
	outside = session_workspace_outside_read(path);

	if (outside)
		return outside;

	if (!sp_err())
		sp_err_restore(original);

	return NULL;
}

/**
 * @brief Resolves a path as the read purpose of the resolve port does.
 *
 * @param ctx   The turn's state.
 * @param path  Path as the call gave it.
 * @return The absolute path; NULL with a pending error.
 */

static const char *resolve_for_read(void *ctx, const char *path)
{
	return port_resolve(ctx, path, "read");
}

/**
 * @brief One write the write port hands to the verified mutation boundary.
 */

struct write_job {
	const char *path;
	const char *content;
};

/**
 * @brief Performs the raw I/O of a verified write.
 *
 * @param ctx  The struct write_job of the write.
 * @return 0, or -1 with a pending error.
 */

static int write_contents(void *ctx)
{
	struct write_job *job = static_cast<struct write_job*>(ctx);

	if (sp_fs_makedirs(sp_path_dirname(job->path), 0777, true) < 0)
		return -1;

	return sp_fs_write_text(job->path, job->content);
}

/**
 * @brief Merges every key of a dict into another.
 *
 * @param into  The dict that receives.
 * @param from  The dict that gives; NULL for none.
 */

static void merge_dict(sp_val *into, const sp_val *from)
{
	struct sp_strv *keys;
	size_t i;

	if (!spv_is_dict(from))
		return;

	keys = spv_keys(from);

	for (i = 0; i < keys->len; i++)
		spv_set(into, keys->items[i], (sp_val *)spv_get(from, keys->items[i]));
}

/**
 * @brief The write port: one write, after every policy check.
 *
 * The port's success is the observed effect, like every other mutation of
 * the session: the intended bytes are verified on disk before the core is
 * told the write landed.
 *
 * @param ctx      The turn's state.
 * @param resolved Resolved absolute path.
 * @param content  Whole new content.
 * @param action   "patch" or "write_file".
 * @return NULL on success, else why it failed; NULL with a pending error.
 */

static const char *port_write(void *ctx, const char *resolved, const char *content,
			      const char *action)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct tool_execution_context *context;
	struct mutation_outcome *outcome = NULL;
	struct write_job job = { resolved, content };
	const char *label = tool_handlers_workspace_label(resolved);
	struct tool_result *blocked;
	struct liveness_step *step;
	const char *protected_;
	const char *override;
	const char *answer = NULL;
	char *refused;
	char *before;
	char *text;
	bool ok = false;

	if (!label)
		return NULL;

	if (spv_truthy(spv_get(turn->cache, TOOL_HANDLERS_SANDBOX_DOWN)))
		return "the sandbox is unavailable";

	refused = session_workspace_safe_mode_refusal(action);

	if (!sp_empty(refused)) {
		session_workspace_audit_denied_mutation(action, "safe mode",
							sp_strv_of(resolved, NULL));

		return "this session does not allow writes";
	}

	/*
	 * A build's working copy is the more useful name for it: the edit
	 * belongs in the source the build copies from, and saying so is what
	 * sends the model there.
	 */

	protected_ = target_policy_refusal(resolved, label, true, false);

	if (!protected_)
		return NULL;

	if (*protected_)
		return protected_;

	step = step_enter(turn, "write");

	if (!step)
		return NULL;

	before = sp_fs_read_text_ex(resolved, SP_DECODE_REPLACE, false);

	if (!before) {
		if (!sp_err_is(&OSError))
			goto out;

		sp_err_clear();
		before = (char*)"";
	}

	/* A line that throws a guard's override switch is the operator's to write. */

	override = control_overrides_content_refusal(before, content);

	if (!sp_empty(override)) {
		answer = override;
		goto out;
	}

	if (sp_err())
		goto out;

	blocked = session_workspace_authorize_mutation(
		sp_fmt("Modify %s%s%s ?", C_BOLD, label, C_RST), action, sp_strv_of(resolved, NULL),
		NULL);

	if (blocked) {
		answer = tool_result_to_legacy_text(blocked);
		goto out;
	}

	if (sp_err())
		goto out;

	context = turn_context(turn);

	if (!context)
		goto out;

	if (!session_workspace_capture_checkpoint_path(context, resolved)) {
		if (!sp_err()) {
			session_workspace_audit_rejected_mutation(action, "checkpoint capture failed",
								  sp_strv_of(resolved, NULL));
			answer = "the checkpoint could not capture the file before the write, so the "
				 "change could not be made rollback-able; nothing was written";
		}

		goto out;
	}

	context = turn_context(turn);

	if (!context)
		goto out;

	text = session_workspace_verify_write(context, action, resolved, content, write_contents,
					      &job, "write",
					      sp_fmt("OK: %s written (verified)", label), &ok,
					      &outcome);

	if (!text)
		goto out;

	step_exit(step);
	merge_dict(turn->call_effect, tool_handlers_effect_metadata(outcome));

	return ok ? NULL : text;

out:
	step_exit(step);

	return answer;
}

/**
 * @brief The delete port: one deletion, after every policy check.
 *
 * A file no write may change may not be deleted either: deleted, it could be
 * written afresh, with nothing left to say it was protected.
 *
 * @param ctx       The turn's state.
 * @param resolved  Path to delete.
 * @param reason    Why the model deletes it.
 * @return NULL on success, else why it failed; NULL with a pending error.
 */

static const char *port_delete(void *ctx, const char *resolved, const char *reason)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct tool_execution_context *context;
	struct tool_handler_result *result;
	struct liveness_step *step;
	const char *protected_;
	const char *label;
	struct sp_strv *keys;
	size_t i;

	label = tool_handlers_workspace_label(resolved);

	if (!label)
		return NULL;

	protected_ = target_policy_refusal(resolved, label, true, true);

	if (!protected_)
		return NULL;

	if (*protected_)
		return protected_;

	step = step_enter(turn, "delete");

	if (!step)
		return NULL;

	context = turn_context(turn);
	result = context ? tool_handlers_registered_delete_file(
				   context, spv_dict_of("path", spv_str(resolved), "reason",
							spv_str(reason), NULL)) :
			   NULL;
	step_exit(step);

	if (!result)
		return NULL;

	keys = spv_is_dict(result->metadata) ? spv_keys(result->metadata) : sp_strv_new();

	for (i = 0; i < keys->len; i++)
		if (sp_startswith(keys->items[i], "mutation_"))
			spv_set(turn->call_effect, keys->items[i],
				(sp_val *)spv_get(result->metadata, keys->items[i]));

	return result->status == TOOL_RESULT_STATUS_OK ? NULL : result->text;
}

/**
 * @brief The run port: one command, under the turn's restriction, sandboxed.
 *
 * @param ctx           The turn's state.
 * @param command       Command as the model wrote it.
 * @param script        Script that runs it in the carried-over session.
 * @param timeout       Limit of the whole run, in seconds.
 * @param output_chars  Cap on the output kept.
 * @return The outcome; NULL with a pending error.
 */

static struct command_outcome *port_run(void *ctx, const char *command, const char *script,
					int64_t timeout, int64_t output_chars)
{
	struct session_workspace_run_cmd_result_opts opts = { 0 };
	static const enum execution_mode safe = EXECUTION_MODE_SAFE;
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct tool_execution_context *context = turn_context(turn);
	const char *kind = "", *reason = "";
	struct tool_result *result;
	const char *status;
	sp_val *effects;

	if (!context)
		return NULL;

	if (tool_handlers_turn_restriction(context, &kind, &reason) < 0)
		return NULL;

	effects = spv_dict();
	turn->written_command = NULL;
	turn->written = NULL;
	opts.need_confirm = false;
	opts.cancellation = context->cancellation;
	opts.exec_cmd = script;
	opts.timeout = timeout;
	opts.output_chars = output_chars;
	opts.cwd = turn->command_cwd;
	opts.restriction_kind = kind;
	opts.restriction_reason = reason;
	opts.execution_mode = !sp_empty(kind) ? &safe : NULL;
	opts.effects = effects;
	liveness_bounded_enter(terminal_ui_liveness(), (double)(timeout + 30));
	result = session_workspace_run_cmd_result(command, &opts);
	liveness_bounded_exit(terminal_ui_liveness());

	if (!result)
		return NULL;

	session_scratch_sweep_wrappers();

	if (spv_has(effects, "written")) {
		turn->written_command = command;
		turn->written = (sp_val *)spv_get(effects, "written");
	}

	if (sp_streq(result->status, "ok") || sp_streq(result->status, "failed"))
		status = "ok";
	else if (sp_streq(result->status, "denied") || sp_streq(result->status, "cancelled") ||
		 sp_streq(result->status, "timeout"))
		status = result->status;
	else
		status = "error";

	return command_outcome_new(status,
				   sp_cat(sp_or(result->stdout, ""), sp_or(result->stderr, ""), NULL),
				   result->exit_code, sp_or(result->summary, ""));
}

/**
 * @brief Tells whether a tool is one of the three file mutations.
 *
 * @param name  Tool name.
 * @return true for write_file, patch and delete_file.
 */

static bool file_mutation(const char *name)
{
	return sp_streq(name, "write_file") || sp_streq(name, "patch") ||
	       sp_streq(name, "delete_file");
}

/**
 * @brief The record port: shows the outcome and files the record with what was observed.
 *
 * The evidence plane counts a shell write only where it was seen to land, and
 * a file mutation's record carries the effect its port measured, so the
 * record says what landed rather than what the tool claimed.
 *
 * @param ctx   The turn's state.
 * @param item  The record of the call.
 */

static void port_record(void *ctx, struct tool_record *item)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct liveness_step *step;
	const char *code = "";
	sp_val *effect;
	sp_val *keys;

	if (item->exit_code && !spv_eq(item->exit_code, spv_int(0)))
		code = sp_fmt(" (exit %s)", spv_to_str(item->exit_code));

	step = step_enter(turn, "recorded evidence");

	if (!step)
		return;

	if (item->refused)
		terminal_ui_tool_step_result(sp_cat("refused", code, NULL));
	else if (!item->ok)
		terminal_ui_tool_step_result(sp_cat("failed", code, NULL));
	else if (*code)
		terminal_ui_tool_step_result(sp_cat("ok", code, NULL));

	if (sp_streq(item->name, "terminal")) {
		const char *seen_command = turn->written_command;
		sp_val *seen = turn->written;

		turn->written_command = NULL;
		turn->written = NULL;

		if (seen && sp_streq(seen_command, item->command)) {
			sp_val *pairs = spv_list();
			size_t i;

			for (i = 0; i < spv_len(seen); i++)
				spv_append(pairs, spv_copy(spv_at(seen, (int64_t)i)));

			spv_set(item->metadata, "written", pairs);
		}
	}

	effect = turn->call_effect;
	turn->call_effect = spv_dict();
	keys = turn->observing;
	turn->observing = NULL;

	if (spv_truthy(keys) && item->ok && !item->refused) {
		const char *tool = item->name;

		if (sp_streq(item->name, "terminal")) {
			struct sp_strv *words =
				sp_split(spv_to_str(spv_get(item->arguments, "command")), NULL);

			if (!words->len) {
				sp_raise(&IndexError, "list index out of range");
				step_exit(step);

				return;
			}

			tool = words->items[0];
		}

		ledger_observed(turn->ledger, keys, tool);
		spv_set_bool(item->metadata, "observation_only", true);
	}

	/*
	 * Anything but a read may have changed what a directory search would
	 * find; a file read is keyed on the file's own state.
	 */

	if (!item->refused && !keys && (sp_streq(item->name, "terminal") || file_mutation(item->name)))
		ledger_changed(turn->ledger);

	if (file_mutation(item->name) && spv_len(effect) && !item->refused)
		merge_dict(item->metadata, effect);

	turn->record(turn->record_ctx, item);
	step_exit(step);
}

/**
 * @brief Tells the capability gateway whether this turn may mutate.
 *
 * @param ctx  The turn's state.
 * @return false for a read-only turn, a closed write gate, or a reading role.
 */

static bool may_mutate(void *ctx)
{
	struct tool_execution_context *context = turn_context(static_cast<struct coding_turn*>(ctx));

	if (!context)
		return false;

	return !(context->read_only || tool_handlers_write_gate_closed(context) ||
		 sp_streq(context->role, "explorer") || sp_streq(context->role, "reviewer") ||
		 sp_streq(context->role, "planning"));
}

/**
 * @brief The web port: the session's registered search and fetch, read-only.
 *
 * The coding core never accepts save_as: fetching here is read-only.
 *
 * @param ctx        The turn's state.
 * @param name       "search_internet" or "fetch_url".
 * @param arguments  The call's arguments.
 * @param status     Receives the status of the operation.
 * @return The text the model reads; NULL with a pending error.
 */

static const char *port_web(void *ctx, const char *name, sp_val *arguments, const char **status)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct tool_execution_context *context;
	struct tool_handler_result *result;
	struct liveness_step *step;
	struct sp_strv *keys;
	bool search = sp_streq(name, "search_internet");
	size_t i;

	if (!tool_handlers_network_enabled()) {
		*status = "denied";

		return "ERROR: network disabled for this session";
	}

	if (!search && !sp_streq(name, "fetch_url")) {
		*status = "denied";

		return "ERROR: unsupported read-only web arguments";
	}

	keys = spv_keys(arguments);

	for (i = 0; i < keys->len; i++) {
		const char *key = keys->items[i];
		bool allowed = search ? sp_streq(key, "query") :
					(sp_streq(key, "url") || sp_streq(key, "pages"));

		if (!allowed) {
			*status = "denied";

			return "ERROR: unsupported read-only web arguments";
		}
	}

	step = step_enter(turn, "web");

	if (!step)
		return NULL;

	context = turn_context(turn);

	if (context)
		result = search ? tool_handlers_registered_search_internet(context,
									   spv_copy(arguments)) :
				  tool_handlers_registered_fetch_url(context, spv_copy(arguments));
	else
		result = NULL;

	step_exit(step);

	if (!result)
		return NULL;

	*status = tool_result_status_str(result->status);

	return sp_or(result->text, "None");
}

/**
 * @brief The authorization state: the session's mode and the turn's own limit.
 *
 * @param ctx  The turn's state.
 * @return [mode, restriction kind]; NULL with a pending error.
 */

static sp_val *authorization_state(void *ctx)
{
	struct tool_execution_context *context = turn_context(static_cast<struct coding_turn*>(ctx));
	const char *kind = "", *reason = "";

	if (!context || tool_handlers_turn_restriction(context, &kind, &reason) < 0)
		return NULL;

	return spv_list_of(2, spv_str(execution_mode_str(session_workspace_execution_mode())),
			   spv_str(kind));
}

/**
 * @brief Runs a spear-capability command through the turn's gateway.
 *
 * @param self     The gateway.
 * @param command  The command line.
 * @param text     Receives what the model reads.
 * @return The exit code.
 */

static int64_t capabilities_run(void *self, const char *command, const char **text)
{
	return gateway_run(static_cast<struct gateway*>(self), command, text);
}

/**
 * @brief Runs a spear-knowledge command through the turn's knowledge door.
 *
 * @param self     The knowledge door.
 * @param command  The command line.
 * @param text     Receives what the model reads.
 * @return The exit code; -1 with a pending error.
 */

static int64_t knowledge_run(void *self, const char *command, const char **text)
{
	char *output = NULL;
	int64_t code = workspace_knowledge_door_run(static_cast<struct workspace_knowledge_door*>(self), command, &output);

	*text = output;

	return code;
}

/**
 * @brief Runs a spear-status command through the runtime status door.
 *
 * @param self     The runtime status door.
 * @param command  The command line.
 * @param text     Receives what the model reads.
 * @return The exit code; -1 with a pending error.
 */

static int64_t status_run(void *self, const char *command, const char **text)
{
	return runtime_status_door_run(static_cast<struct runtime_status_door*>(self), command, text);
}

/**
 * @brief Gives what spear-status states of this session: no key, no token.
 *
 * @param ctx  The turn's state.
 * @return The facts as a dict; NULL with a pending error.
 */

static sp_val *runtime_facts(void *ctx)
{
	struct coding_turn *turn = static_cast<struct coding_turn*>(ctx);
	struct agent_context *ac = turn->agent_context;
	struct model_backend *backend = ac ? ac->backend : NULL;
	struct tool_execution_context *context = turn_context(turn);
	struct workspace *workspace = session_workspace_workspace();
	const char *kind = "", *reason = "";
	const char *mode, *network, *endpoint = "", *model;
	const sp_val *client, *thinking;
	char *code;
	sp_val *facts;

	if (!context || tool_handlers_turn_restriction(context, &kind, &reason) < 0)
		return NULL;

	network = sp_env_get("SPEAR_SANDBOX_NETWORK", "");

	if (sp_empty(network))
		network = "per command, as granted";

	code = sp_path_realpath(sp_app_dir());

	if (!code)
		return NULL;

	mode = execution_mode_str(session_workspace_execution_mode());

	if (!sp_empty(kind))
		mode = sp_fmt("%s; this turn: %s (%s)", mode, kind, reason);

	model = spv_str_or(model_backend_attr(backend, "model"), NULL);

	if (sp_empty(model))
		model = ac && ac->model ? ac->model : "";

	client = model_backend_attr(backend, "client");

	if (client && client->kind == SPV_PTR && sp_streq(client->tag, "openai_client"))
		endpoint = ((struct openai_client *)spv_as_ptr(client))->base_url;
	else if (client && client->kind == SPV_PTR && sp_streq(client->tag, "anthropic_client"))
		endpoint = ((struct anthropic_client *)spv_as_ptr(client))->base_url;

	if (sp_empty(endpoint))
		endpoint = sp_env_get("SPEAR_API_BASE", "");

	thinking = model_backend_attr(backend, "thinking_label");
	facts = spv_dict_of("code", spv_str(code), "mode", spv_str(mode), "model", spv_str(model),
			    "endpoint", spv_str(endpoint), NULL);
	spv_set(facts, "thinking", thinking ? spv_copy(thinking) : spv_str(""));
	spv_set_str(facts, "workspace",
		    workspace ? sp_cat(sp_join(", ", workspace_roots(workspace)), " (writable)",
				       NULL) :
				"");
	spv_set_str(facts, "cwd", spear_host_command_cwd(turn->host, spv_dict()));
	spv_set_str(facts, "sandbox",
		    sp_fmt("bubblewrap; network %s; resource control "
			   "%s",
			   network, sp_env_get("SPEAR_RESOURCE_CONTROL", "systemd")));
	spv_set_str(facts, "state_dir", chat_settings_state_dir());

	return facts;
}

/**
 * @brief Builds the control plane for one coding turn.
 *
 * @param agent_context  The turn's agent context.
 * @param cache          The turn's cache, a dict.
 * @param record         Called with every completed call's record.
 * @param record_ctx     Passed to @p record.
 * @return The host; NULL with a pending error.
 */

struct spear_host *tool_routing_coding_host(struct agent_context *agent_context, sp_val *cache,
					    tool_routing_record_fn record, void *record_ctx)
{
	struct coding_turn *turn = SP_NEW(struct coding_turn);
	struct spear_host_opts opts = { 0 };
	struct workspace *workspace;
	struct gateway *gateway;

	turn->agent_context = agent_context;
	turn->cache = cache;
	turn->record = record;
	turn->record_ctx = record_ctx;
	turn->call_effect = spv_dict();

	/*
	 * The same lines or search, whichever tool asks again for them. The
	 * core's model loop reads the ledger to redirect a circling turn back to
	 * the evidence it already holds, asked to make the edit or run the
	 * change instead of observing again.
	 */

	turn->ledger = ledger_new(observation_ledger_redirects());
	spv_set(cache, "observation_ledger", spv_ptr(turn->ledger, "ledger"));

	gateway = agent_context ? agent_context->capability_gateway : NULL;

	if (gateway) {
		gateway->may_mutate = may_mutate;
		gateway->may_mutate_ctx = turn;
	}

	workspace = session_workspace_workspace();

	if (!workspace)
		return static_cast<struct spear_host*>(sp_raise(&AttributeError, "'NoneType' object has no attribute 'root'"));

	opts.workspace_root = workspace->root;
	opts.authorize = port_authorize;
	opts.authorize_ctx = turn;
	opts.resolve = port_resolve;
	opts.resolve_ctx = turn;
	opts.write = port_write;
	opts.write_ctx = turn;
	opts.delete_ = port_delete;
	opts.delete_ctx = turn;
	opts.run = port_run;
	opts.run_ctx = turn;
	opts.record = port_record;
	opts.record_ctx = turn;
	opts.collation_locale = sandbox_spec_new()->locale;
	opts.web = port_web;
	opts.web_ctx = turn;

	if (gateway) {
		turn->capabilities.run = capabilities_run;
		turn->capabilities.self = gateway;
		opts.capabilities = &turn->capabilities;
	}

	if (agent_context && agent_context->knowledge_door) {
		turn->knowledge.run = knowledge_run;
		turn->knowledge.self = agent_context->knowledge_door;
		opts.knowledge = &turn->knowledge;
	}

	opts.authorization_state = authorization_state;
	opts.authorization_state_ctx = turn;
	turn->host = spear_host_new(&opts);

	if (!turn->host)
		return NULL;

	turn->status_door = runtime_status_door_new(runtime_facts, turn);
	turn->status.run = status_run;
	turn->status.self = turn->status_door;
	turn->host->status = &turn->status;

	return turn->host;
}

/**
 * @brief Refuses a coding tool outside the agent core, which alone may call them.
 *
 * @param ctx      Unused.
 * @param context  Execution context of the call.
 * @param args     The call's arguments.
 * @return The denial.
 */

static struct tool_handler_result *core_only(void *ctx, struct tool_execution_context *context,
					     const sp_val *args)
{
	struct tool_handlers_classified_opts opts = { 0 };

	opts.has_status = true;
	opts.status = TOOL_RESULT_STATUS_DENIED;

	return tool_handlers_classified_handler_result(
		"ERROR: this tool runs only in the agent core", &opts);
}

/**
 * @brief A handler of tool_handlers.h, as the registry calls it.
 */

struct bound_handler {
	struct tool_handler_result *(*fn)(struct tool_execution_context *context,
					  const sp_val *args);
};

/**
 * @brief Calls the handler a struct bound_handler holds.
 *
 * @param ctx      The struct bound_handler.
 * @param context  Execution context of the call.
 * @param args     The call's arguments.
 * @return What the handler returned.
 */

static struct tool_handler_result *call_bound(void *ctx, struct tool_execution_context *context,
					      const sp_val *args)
{
	const struct bound_handler *bound = static_cast<const struct bound_handler*>(ctx);

	return bound->fn(context, args);
}

/**
 * @brief Gives the handler of a native tool.
 *
 * @param name     Tool name.
 * @param handler  Receives the registry entry point, NULL for none.
 * @param ctx      Receives its context.
 */

static void native_handler(const char *name, tool_registry_handler_fn *handler, void **ctx)
{
	static const struct {
		const char *name;
		struct bound_handler bound;
	} table[] = {
		{ "edit_file", { tool_handlers_registered_edit_file } },
		{ "write_file", { tool_handlers_registered_write_file } },
		{ "append_file", { tool_handlers_registered_append_file } },
		{ "delete_file", { tool_handlers_registered_delete_file } },
		{ "remember", { tool_handlers_registered_remember } },
		{ "plan_change", { tool_handlers_registered_plan_change } },
		{ "search_corpus", { tool_handlers_registered_search_corpus } },
		{ "search_internet", { tool_handlers_registered_search_internet } },
		{ "fetch_url", { tool_handlers_registered_fetch_url } },
		{ "gitlab_mr_status", { tool_handlers_registered_gitlab_mr_status } },
		{ "gitlab_mr_merge", { tool_handlers_registered_gitlab_mr_merge } },
	};
	size_t i;

	*handler = NULL;
	*ctx = NULL;

	if (sp_streq(name, "read_file") || sp_streq(name, "search_files") ||
	    sp_streq(name, "patch")) {
		*handler = core_only;

		return;
	}

	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		if (sp_streq(name, table[i].name)) {
			*handler = call_bound;
			*ctx = (void *)&table[i].bound;

			return;
		}
	}
}

/**
 * @brief Builds the object schema of a hidden tool.
 *
 * @param with_skill  The save_skill schema; else one required "query".
 * @return The schema.
 */

static sp_val *hidden_schema(bool with_skill)
{
	sp_val *string = spv_dict_of("type", spv_str("string"), NULL);

	if (with_skill)
		return spv_dict_of("type", spv_str("object"), "properties",
				   spv_dict_of("name", spv_copy(string), "content", spv_copy(string),
					       "description", spv_copy(string), NULL),
				   "required",
				   spv_list_of(2, spv_str("name"), spv_str("content")), NULL);

	return spv_dict_of("type", spv_str("object"), "properties",
			   spv_dict_of("query", string, NULL), "required",
			   spv_list_of(1, spv_str("query")), NULL);
}

/**
 * @brief Assembles the session's registry: every declared tool with its handler.
 *
 * Native declarations are owned by the registry module; the instance is
 * assembled here, where the concrete handlers are known.
 *
 * @return A new registry; NULL with a pending error.
 */

struct tool_registry *tool_routing_build_tool_registry(void)
{
	static struct bound_handler save_skill = { tool_handlers_registered_save_skill };
	static struct bound_handler search_history = { tool_handlers_registered_search_history };
	static struct bound_handler search_internet = {
		tool_handlers_registered_search_internet
	};
	struct tool_registry *registry = tool_registry_new();
	struct tool_spec_opts opts = { 0 };
	struct sp_vec *specs;
	struct tool_spec *spec;
	size_t i;

	specs = tool_registry_native_tool_specs();

	if (!specs)
		return NULL;

	for (i = 0; i < specs->len; i++) {
		tool_registry_handler_fn handler;
		void *ctx;

		spec = SP_VEC_AT(struct tool_spec, specs, i);
		native_handler(spec->name, &handler, &ctx);

		if (tool_registry_register(registry, spec, handler, ctx) < 0)
			return NULL;
	}

	specs = tool_registry_coding_tool_specs();

	if (!specs)
		return NULL;

	for (i = 0; i < specs->len; i++)
		if (tool_registry_register(registry, SP_VEC_AT(struct tool_spec, specs, i),
					   core_only, NULL) < 0)
			return NULL;

	/*
	 * Declared, like every other mutating tool: the refusal in safe mode is
	 * the mode's, stated before the handler runs.
	 */

	opts.model_hidden = true;
	opts.handler_key = "save_skill";
	spec = tool_spec_new("save_skill", "Save a reusable skill.", hidden_schema(true),
			     TOOL_CATEGORY_MEMORY, TOOL_MUTABILITY_MUTATING,
			     sp_strv_of("persistent_memory_write", NULL),
			     sp_strv_of("ask", "auto", NULL), &opts);

	if (!spec || tool_registry_register(registry, spec, call_bound, &save_skill) < 0)
		return NULL;

	opts.handler_key = "search_history";
	spec = tool_spec_new("search_history", "Search conversation history.",
			     hidden_schema(false), TOOL_CATEGORY_RETRIEVAL,
			     TOOL_MUTABILITY_READ_ONLY, NULL, NULL, &opts);

	if (!spec || tool_registry_register(registry, spec, call_bound, &search_history) < 0)
		return NULL;

	opts.handler_key = "web_search";
	spec = tool_spec_new("web_search", "Compatibility alias for internet search.",
			     hidden_schema(false), TOOL_CATEGORY_WEB, TOOL_MUTABILITY_READ_ONLY,
			     NULL, NULL, &opts);

	if (!spec || tool_registry_register(registry, spec, call_bound, &search_internet) < 0)
		return NULL;

	if (standard_tool_service_register(chat_settings_standard_tool_service(), registry) < 0)
		return NULL;

	return registry;
}

/**
 * @brief Gives the session's registry, assembled on first use.
 *
 * @return The registry; NULL with a pending error.
 */

struct tool_registry *tool_routing_tool_registry(void)
{
	if (!tool_registry)
		tool_registry = tool_routing_build_tool_registry();

	return tool_registry;
}

/**
 * @brief Gives the session's router.
 *
 * @return The router; NULL with a pending error.
 */

struct tool_router *tool_routing_tool_router(void)
{
	if (!tool_router) {
		struct tool_registry *registry = tool_routing_tool_registry();

		if (!registry)
			return NULL;

		tool_router = tool_router_new(registry, NULL);
	}

	return tool_router;
}

/**
 * @brief Names the tools a turn with no bound standard offers.
 *
 * @return The names; NULL with a pending error.
 */

static struct sp_set *unbound_tool_names(void)
{
	struct tool_registry_list_specs_opts opts = { 0 };
	struct tool_registry *registry = tool_routing_tool_registry();
	const struct sp_strv *coding = tool_registry_coding_tool_names();
	struct sp_set *names = sp_set_new();
	struct sp_vec *specs;
	size_t i;

	if (!registry)
		return NULL;

	opts.model_visible = spv_bool(true);
	specs = tool_registry_list_specs(registry, &opts);

	if (!specs)
		return NULL;

	for (i = 0; i < specs->len; i++) {
		const struct tool_spec *spec = SP_VEC_AT(struct tool_spec, specs, i);

		if (sp_startswith(spec->name, "standard.") || sp_strv_contains(coding, spec->name))
			continue;

		if (tool_handlers_network_enabled() || spec->category != TOOL_CATEGORY_WEB)
			sp_set_add(names, spec->name);
	}

	return names;
}

/**
 * @brief Gives the tools a turn with no bound standard offers, in canonical form.
 *
 * @return A vector of struct tool_definition *; NULL with a pending error.
 */

struct sp_vec *tool_routing_canonical_tools(void)
{
	if (!canonical_tools) {
		struct sp_set *names = unbound_tool_names();

		if (!names)
			return NULL;

		canonical_tools = tool_registry_definitions_for_model(tool_registry, NULL, names,
								      NULL);
	}

	return canonical_tools;
}

/**
 * @brief Gives the same tools as chat-completion functions.
 *
 * @return The list; NULL with a pending error.
 */

sp_val *tool_routing_tools(void)
{
	if (!tools) {
		struct sp_set *names = unbound_tool_names();

		if (!names)
			return NULL;

		tools = tool_registry_openai_definitions_for_model(tool_registry, NULL, names, NULL);
	}

	return tools;
}

/**
 * @brief Gives the operator's own messages, oldest first, harness nudges excluded.
 *
 * @param conversation  Vector of struct conversation_message *, or NULL.
 * @return The texts of the operator's messages that have any.
 */

static struct sp_strv *operator_turns(const struct sp_vec *conversation)
{
	struct sp_strv *turns = sp_strv_new();
	size_t i, j;

	for (i = 0; conversation && i < conversation->len; i++) {
		const struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, i);
		struct sp_strv *parts = sp_strv_new();
		char *text;

		if (!sp_streq(message->role, "user") ||
		    !sp_streq(sp_or(message->authored_by, "operator"), "operator"))
			continue;

		for (j = 0; message->content && j < message->content->len; j++) {
			const struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);

			if (block->kind == CONTENT_BLOCK_TEXT &&
			    !sp_empty(((const struct text_block *)block)->text))
				sp_strv_push(parts, ((const struct text_block *)block)->text);
		}

		text = sp_join("\n", parts);

		if (*text)
			sp_strv_push(turns, text);
	}

	return turns;
}

/**
 * @brief Gives what this turn asked about, for the router to bound writes and reads.
 *
 * The previous operator turn is passed along so that a bare acceptance ("yes,
 * do it") inherits the target the question it accepts had named. The turn's
 * own request is read from the state that outlives compaction: read from the
 * conversation alone, the scope vanished the first time the context was
 * compacted, and with it every bound it enforces.
 *
 * @param agent_context  The turn's agent context.
 * @return The scope, or NULL when there is no request or no project root.
 */

static struct request_scope *request_scope(struct agent_context *agent_context)
{
	const char *root = session_workspace_project_root();
	struct workspace *workspace = session_workspace_workspace();
	struct working_state *state = agent_context->working_state;
	const char *current = state && state->objective ? state->objective : "";
	const sp_val *cached = agent_context->request_scope;
	struct sp_strv *turns, *earlier, *extra, *referents;
	struct request_scope *scope;
	char *base, *prefix, *mine;
	sp_val *projects;
	size_t i;

	if (cached && spv_eq(spv_at(cached, 0), spv_str(current)))
		return static_cast<struct request_scope*>(spv_as_ptr(spv_at(cached, 1)));

	turns = operator_turns(agent_context->conversation);

	if (sp_empty(current) && turns->len)
		current = turns->items[turns->len - 1];

	if (sp_empty(current) || sp_empty(root))
		return NULL;

	earlier = sp_strv_new();
	mine = sp_strip(request_scope_operator_text(current));

	for (i = 0; i < turns->len; i++)
		if (!sp_streq(sp_strip(request_scope_operator_text(turns->items[i])), mine))
			sp_strv_push(earlier, turns->items[i]);

	/*
	 * Only the registered trees that belong to this project: a subtree
	 * declared inside its root, wherever it resolves to. The workspace's
	 * extra roots are every corpus on the machine.
	 */

	base = sp_path_realpath(root);

	if (!base)
		return NULL;

	prefix = sp_cat(sp_rstrip_chars(base, "/"), "/", NULL);
	extra = sp_strv_new();

	for (i = 0; workspace && workspace->extra_roots && i < workspace->extra_roots->len; i++) {
		const char *item = workspace->extra_roots->items[i];
		char *real;

		if (!sp_streq(item, base) && !sp_startswith(item, prefix))
			continue;

		real = sp_path_realpath(item);

		if (!real)
			return NULL;

		if (!sp_strv_contains(extra, item))
			sp_strv_push(extra, item);

		if (!sp_strv_contains(extra, real))
			sp_strv_push(extra, real);
	}

	referents = sp_strv_new();

	if (!sp_empty(session_workspace_project()))
		sp_strv_push(referents, session_workspace_project());

	projects = corpus_registry_load_projects();

	if (sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
		projects = NULL;
	}

	if (spv_is_dict(projects)) {
		struct sp_strv *declared = spv_keys(projects);

		for (i = 0; i < declared->len; i++)
			if (*declared->items[i])
				sp_strv_push(referents, declared->items[i]);
	}

	scope = request_scope_of(current, earlier->len ? earlier->items[earlier->len - 1] : "",
				 root, extra, referents);
	agent_context->request_scope = spv_list_of(2, spv_str(current),
						   spv_ptr(scope, "request_scope"));

	return scope;
}

/**
 * @brief Tells whether the result of a tool call is still in the conversation to be sent.
 *
 * Compaction rewrites the conversation and the composer decides what goes into
 * each request, so an observation once delivered may no longer be anywhere the
 * model can read. Telling it "the output is already above" in that state is
 * false. A result left out of the last request is gone as far as the model is
 * concerned, whatever the conversation still holds.
 *
 * @param ctx           The turn's agent context.
 * @param tool_call_id  Identifier of the call.
 * @return true while the model can still read the result.
 */

static bool evidence_in_context(void *ctx, const char *tool_call_id)
{
	struct agent_context *agent_context = static_cast<struct agent_context*>(ctx);
	const struct sp_vec *conversation = agent_context->conversation;
	size_t i, j;

	if (agent_context->dropped_tool_results &&
	    sp_set_has(agent_context->dropped_tool_results, tool_call_id))
		return false;

	for (i = 0; conversation && i < conversation->len; i++) {
		const struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, i);

		for (j = 0; message->content && j < message->content->len; j++) {
			const struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);
			const struct tool_result_block *result;

			if (block->kind != CONTENT_BLOCK_TOOL_RESULT)
				continue;

			result = (const struct tool_result_block *)block;

			if (sp_streq(result->tool_call_id, tool_call_id) && !sp_empty(result->content))
				return true;
		}
	}

	return false;
}

/**
 * @brief Asks the turn's lifecycle whether a write may run.
 *
 * @param ctx      The work phase ledger.
 * @param target   The file, or "" for the general question.
 * @param reason   Receives the refusal's category.
 * @param message  Receives what the model is told.
 * @return true when the write may run.
 */

static bool phase_write_gate(void *ctx, const char *target, const char **reason,
			     const char **message)
{
	struct write_decision *decision = work_phase_ledger_may_write(static_cast<struct work_phase_ledger*>(ctx), target);

	if (!decision)
		return false;

	*reason = decision->reason;
	*message = decision->message;

	return decision->allowed;
}

/**
 * @brief Gives the tool execution context a turn's calls are judged and run in.
 *
 * The session's mode is carried to the one place that can hold every tool to
 * its own declaration. The write gate is asked at the moment of the call,
 * never sampled: the answer changes within the turn.
 *
 * @param agent_context  The turn's agent context, or NULL.
 * @param cache          The turn's cache.
 * @param task_id        NULL for a new task id.
 * @param trace          NULL for the session's trace.
 * @param tool_call_id   The call, or NULL.
 * @param cancellation   NULL for never cancelled.
 * @param phase_ledger   The turn's lifecycle, or NULL.
 * @return The context; NULL with a pending error.
 */

static struct tool_execution_context *execution_context(struct agent_context *agent_context,
							sp_val *cache, const char *task_id,
							struct trace_emitter *trace,
							const char *tool_call_id,
							struct cancellation_token *cancellation,
							struct work_phase_ledger *phase_ledger)
{
	struct tool_execution_context *context;
	struct agent_context *ac = agent_context;

	context = tool_execution_context_new(!sp_empty(task_id) ? task_id : tracing_new_task_id(),
					     trace ? trace : chat_settings_trace(), cache);
	context->result_store = chat_settings_result_store();
	context->cancellation = cancellation ? cancellation : CANCELLATION_NEVER_CANCELLED;
	context->checkpoint_manager = ac ? ac->checkpoint_manager : NULL;
	context->checkpoint = ac ? ac->checkpoint : NULL;
	context->role = ac && ac->role ? ac->role : "main";
	context->read_only = ac && ac->read_only;
	context->advisory = ac && ac->advisory;

	if (ac) {
		context->scope = request_scope(ac);

		if (!context->scope && sp_err())
			return NULL;
	}

	context->execution_mode = execution_mode_str(session_workspace_execution_mode());

	if (ac) {
		context->evidence_available = evidence_in_context;
		context->evidence_available_ctx = ac;
	}

	if (phase_ledger && phase_ledger->engaged) {
		context->write_gate = phase_write_gate;
		context->write_gate_ctx = phase_ledger;
	}

	context->metadata = spv_dict();
	spv_set(context->metadata, "standard_binding", ac ? ac->standard_binding : NULL);
	spv_set(context->metadata, "tool_call_id", tool_call_id ? spv_str(tool_call_id) : NULL);
	spv_set_str(context->metadata, "execution_core",
		    ac && ac->execution_core ? ac->execution_core : "legacy");
	spv_set_str(context->metadata, "read_only_reason",
		    ac && ac->read_only_reason ? ac->read_only_reason : "");

	return context;
}

/**
 * @brief Runs a command without a handler through the session's command handler.
 *
 * @param ctx      The execution context of the call.
 * @param command  The command line.
 * @return The result; NULL with a pending error.
 */

static struct tool_handler_result *command_executor(void *ctx, const char *command)
{
	return tool_handlers_registered_command(static_cast<struct tool_execution_context*>(ctx), command);
}

/**
 * @brief Routes one tool call through the router and files what the router refused.
 *
 * The turn's lifecycle, when it governs the turn, is one object behind two
 * doors: the handler that records a plan reaches it through the cache and the
 * router reaches its decision through the write gate, so the two cannot
 * disagree about the same turn.
 *
 * @param name   Tool name.
 * @param args   The call's arguments, a dict.
 * @param cache  The turn's cache, a dict.
 * @param opts   NULL for the defaults.
 * @return The router's result; NULL with a pending error.
 */

struct tool_result_envelope *
tool_routing_route_tool_envelope(const char *name, const sp_val *args, sp_val *cache,
				 const struct tool_routing_route_opts *opts)
{
	static const struct tool_routing_route_opts defaults = { 0 };
	struct tool_execution_context *context;
	struct tool_result_envelope *envelope;
	struct work_phase_ledger *phase_ledger;
	struct agent_context *ac;
	const char *tool_call_id;
	const sp_val *source_ids;
	const char *event;

	if (!opts)
		opts = &defaults;

	ac = opts->agent_context;
	phase_ledger = ac ? ac->work_phase : NULL;

	if (phase_ledger)
		spv_set(cache, TOOL_HANDLERS_WORK_PHASE, spv_ptr(phase_ledger, "work_phase_ledger"));

	tool_call_id = !sp_empty(opts->tool_call_id) ? opts->tool_call_id :
						       tracing_new_action_id("tool_call");
	context = execution_context(ac, cache, opts->task_id, opts->trace, tool_call_id,
				    opts->cancellation, phase_ledger);

	if (!context)
		return NULL;

	context->command_executor = command_executor;
	context->command_executor_ctx = context;

	if (!tool_routing_tool_router())
		return NULL;

	envelope = tool_router_execute(tool_router, context, tool_call_id, name, args, NULL);

	if (!envelope)
		return NULL;

	/*
	 * A mutation the router refused never reaches the handler, so the
	 * handler never files it. A denial that leaves no entry in the mutation
	 * trail is a denial nobody reviewing the session can see.
	 */

	if (envelope->error_category &&
	    sp_set_has(session_workspace_router_mutation_denials(), envelope->error_category)) {
		struct sp_strv *paths = sp_strv_new();

		if (spv_truthy(spv_get(args, "path")))
			sp_strv_push(paths, spv_to_str(spv_get(args, "path")));

		if (spv_truthy(spv_get(args, "file")))
			sp_strv_push(paths, spv_to_str(spv_get(args, "file")));

		session_workspace_audit_denied_mutation(
			name, sp_replace(envelope->error_category, "_", " "), paths);
	}

	/* And say so on screen: nothing else will, since the handler never ran. */

	session_workspace_announce_router_refusal(name, envelope);

	if (!ac || !envelope->success)
		return envelope;

	source_ids = spv_get(envelope->metadata, "standard_source_ids");

	if (spv_truthy(source_ids) && spv_is_list(source_ids) && ac->standard_source_ids_used) {
		size_t i;

		for (i = 0; i < spv_len(source_ids); i++) {
			const sp_val *item = spv_at(source_ids, (int64_t)i);

			if (spv_is_str(item))
				sp_set_add(ac->standard_source_ids_used, spv_as_str(item));
		}
	}

	event = spv_str_or(spv_get(envelope->metadata, "standard_event"), "");

	if ((sp_streq(event, "standard_search_completed") ||
	     sp_streq(event, "standard_source_fetched")) &&
	    spv_is_str(spv_get(envelope->metadata, "standard_event")) && ac->session) {
		static const char *const kept[] = { "standard_binding",	   "query_sha256",
						    "result_count",	   "standard_source_ids",
						    "source_id",	   "citation" };
		enum session_event_type event_type = sp_streq(event, "standard_search_completed") ?
			SESSION_EVENT_TYPE_STANDARD_SEARCH_COMPLETED :
			SESSION_EVENT_TYPE_STANDARD_SOURCE_FETCHED;
		struct sp_strv *keys = spv_keys(envelope->metadata);
		sp_val *payload = spv_dict();
		size_t i, j;

		for (i = 0; i < keys->len; i++)
			for (j = 0; j < sizeof(kept) / sizeof(kept[0]); j++)
				if (sp_streq(keys->items[i], kept[j]))
					spv_set(payload, keys->items[i],
						(sp_val *)spv_get(envelope->metadata,
								  keys->items[i]));

		spv_set(payload, "result_reference",
			envelope->result_reference ? spv_str(envelope->result_reference) : NULL);

		/*
		 * Journal the grounded metadata now; the runtime's tool completion
		 * boundary advances the snapshot, so its in-flight marker is not
		 * cleared from inside the handler path.
		 */

		if (!session_handle_append(ac->session, event_type, agent_context_task_id(ac),
					   payload))
			return NULL;
	}

	return envelope;
}

/**
 * @brief Routes one tool call and returns its full text.
 *
 * @param name           Tool name.
 * @param args           The call's arguments, a dict.
 * @param cache          The turn's cache, a dict.
 * @param agent_context  The turn's agent context, or NULL outside any turn.
 * @return The whole result text; NULL with a pending error.
 */

char *tool_routing_execute_tool(const char *name, const sp_val *args, sp_val *cache,
				struct agent_context *agent_context)
{
	struct tool_routing_route_opts opts = { 0 };
	struct tool_result_envelope *envelope;

	if (agent_context) {
		opts.task_id = agent_context_task_id(agent_context);
		opts.trace = agent_context->trace;
	}

	opts.agent_context = agent_context;
	envelope = tool_routing_route_tool_envelope(name, args, cache, &opts);

	if (!envelope)
		return NULL;

	if (agent_context && recording_mixin_record_tool_result(agent_context, envelope) < 0)
		return NULL;

	return (char *)envelope->text;
}
