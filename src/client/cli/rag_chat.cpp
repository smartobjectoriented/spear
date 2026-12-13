/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The spear-chat program: a chat with a tool-calling model, augmented by
 * retrieval from the session's corpus. Tools are reached three ways:
 * explicit !commands, automatic detection in a question, and the model's
 * own calls.
 */

#include <client/cli/rag_chat.h>

#include <math.h>

#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/cli/chat_settings.h>
#include <client/cli/conversation_sessions.h>
#include <client/cli/corpus_registry.h>
#include <client/cli/corpus_search.h>
#include <client/cli/cut_turn.h>
#include <client/cli/finetune_commands.h>
#include <client/cli/knowledge_commands.h>
#include <client/cli/model_io.h>
#include <client/cli/operator_input.h>
#include <client/cli/project_checks.h>
#include <client/cli/reply_edits.h>
#include <client/cli/session_history.h>
#include <client/cli/session_workspace.h>
#include <client/cli/standard_session.h>
#include <client/cli/startup_banner.h>
#include <client/cli/task_contract_input.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_handlers.h>
#include <client/cli/tool_routing.h>
#include <client/cli/turn_context.h>
#include <client/context/context_engine.h>
#include <client/context/context_selection.h>
#include <client/context/skill_library.h>
#include <client/context/workspace_context.h>
#include <client/evidence/diff_evidence.h>
#include <client/evidence/evidence_handles.h>
#include <client/evidence/project_build.h>
#include <client/evidence/verification.h>
#include <client/exploration/task_scope.h>
#include <client/harness/checkpoint.h>
#include <client/harness/control_plane.h>
#include <client/harness/sandbox/workspace.h>
#include <client/harness/tool_primitives.h>
#include <client/learning/strategy_learning.h>
#include <client/learning/trajectory_learning.h>
#include <client/models/model_backend.h>
#include <client/normative/requirement_set.h>
#include <client/retrieval/embedding.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>
#include <common/sp_time.h>
#include <client/standard/standard_commands.h>
#include <client/state/session_replay.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/state/workspace_knowledge.h>
#include <client/task/classification/answer_scope.h>
#include <client/task/task_contract_integration.h>
#include <client/task/task_contract_runner.h>
#include <client/task/task_controller.h>
#include <client/task/work_phase.h>
#include <client/task/working_state.h>
#include <client/training/training_controller.h>
#include <client/training/training_launcher.h>
#include <client/training/training_store.h>

#define C_BOLD TERMINAL_UI_C_BOLD
#define C_DIM TERMINAL_UI_C_DIM
#define C_ERR TERMINAL_UI_C_ERR
#define C_OK TERMINAL_UI_C_OK
#define C_RST TERMINAL_UI_C_RST
#define C_WARN TERMINAL_UI_C_WARN

static const char *trace_provider;
static const char *trace_model;

/**
 * @brief Gives the provider recorded with the session's turns.
 *
 * @return The provider of the model backend; NULL until the backend exists.
 */

const char *rag_chat_trace_provider(void)
{
	return trace_provider;
}

/**
 * @brief Gives the model recorded with the session's turns.
 *
 * @return The backend's model, else the name the server reported; NULL
 *         until the model is known.
 */

const char *rag_chat_trace_model(void)
{
	return trace_model;
}

/**
 * @brief Gives the per-turn tool budget /budget set for the session.
 *
 * @return A dict whose "session" key holds the int limit, or None to leave
 *         SPEAR_MAX_COMMANDS in charge. Shared: /budget changes it in place.
 */

sp_val *rag_chat_turn_budget(void)
{
	static sp_val *turn_budget;

	if (!turn_budget)
		turn_budget = spv_dict_of("session", NULL, NULL);

	return turn_budget;
}

/**
 * @brief Parses a /budget line.
 *
 * "/budget" shows the limit ("show", ""), "/budget off" clears it
 * (None, ""), "/budget N" sets it for every turn (N, "") and
 * "/budget N <request>" bounds that one request (N, request).
 *
 * @param line  The line, starting with "/budget".
 * @return The limit and the request; NULL when the line is malformed.
 */

struct rag_chat_parse_budget_command_result *rag_chat_parse_budget_command(const char *line)
{
	struct rag_chat_parse_budget_command_result *result =
		SP_NEW(struct rag_chat_parse_budget_command_result);
	struct sp_strv *parts = sp_split_n(line, NULL, 2);
	int64_t limit;

	result->request = "";

	if (parts->len == 1) {
		result->limit = spv_str("show");

		return result;
	}

	if (sp_streq(parts->items[1], "off") || sp_streq(parts->items[1], "default")) {
		result->limit = NULL;

		return parts->len == 2 ? result : NULL;
	}

	if (!sp_isdigit(parts->items[1]))
		return NULL;

	/* Digits too many for an integer still name a limit above any count. */

	if (!sp_parse_int(parts->items[1], &limit))
		limit = INT64_MAX;

	if (limit < 1)
		return NULL;

	result->limit = spv_int(limit);

	if (parts->len == 3)
		result->request = sp_strip(parts->items[2]);

	return result;
}

/**
 * @brief Builds the operator's fine-tuning control plane.
 *
 * Never exposed to the model through the tool registry.
 *
 * @return The controller over the session's training data, with the
 *         execution configuration of the state directory when it has one;
 *         NULL with a pending error.
 * @exception OSError when the execution configuration cannot be read.
 * @exception ValueError when it is not JSON (JSONDecodeError); also what
 *            its validation raises (TrainingLauncherError).
 */

struct training_controller *rag_chat_operator_training_controller(void)
{
	const char *state_dir = chat_settings_state_dir();
	char *config_path = sp_path_join(state_dir, "training-execution.json", NULL);
	char *training_root = sp_fmt("%s/audit/training-data", state_dir);
	struct training_controller_new_opts opts = { 0 };
	struct training_store *store;

	if (sp_fs_is_file(config_path)) {
		opts.execution = training_execution_configuration_load(config_path);

		if (!opts.execution)
			return NULL;
	}

	store = chat_settings_training_store();

	if (!store) {
		store = training_store_new(training_root);

		if (!store)
			return NULL;
	}

	return training_controller_new(store, training_root, &opts);
}

/**
 * @brief Reads a number of the environment, as the policy fields want it.
 *
 * @param name   The variable.
 * @param dflt   Its text when unset.
 * @param value  Receives the number.
 * @return true when the text is a number; false with ValueError pending.
 */

static bool env_float(const char *name, const char *dflt, double *value)
{
	*value = sp_to_float(sp_env_get(name, dflt));

	return !sp_err();
}

/**
 * @brief Reads an integer of the environment.
 *
 * @param name   The variable.
 * @param dflt   Its text when unset.
 * @param value  Receives the integer.
 * @return true when the text is an integer; false with ValueError pending.
 */

static bool env_int(const char *name, const char *dflt, int64_t *value)
{
	*value = sp_to_int(sp_env_get(name, dflt));

	return !sp_err();
}

/**
 * @brief Builds the compaction policy of a task from the environment.
 *
 * Automatic compaction, tuned by the SPEAR_COMPACTION_* variables.
 *
 * @return The policy; the default one when a variable does not parse or
 *         holds a value the policy refuses.
 */

struct compaction_policy *rag_chat_compaction_policy_from_environment(void)
{
	struct compaction_policy init = COMPACTION_POLICY_DEFAULT;
	struct compaction_policy *policy;

	init.mode = COMPACTION_MODE_AUTOMATIC;

	/*
	 * The threshold is measured against what is already the conservative
	 * window: the output reserve guarantees room for the answer, and this
	 * only decides when to start making space.
	 */

	if (env_float("SPEAR_COMPACTION_THRESHOLD", "0.90", &init.pressure_threshold) &&
	    env_int("SPEAR_COMPACTION_RECENT_GROUPS", "3", &init.recent_tail_groups) &&
	    env_int("SPEAR_COMPACTION_MIN_TOKENS", "128", &init.minimum_compactable_tokens) &&
	    env_int("SPEAR_COMPACTION_SUMMARY_CHARS", "2048", &init.max_summary_chars) &&
	    env_int("SPEAR_COMPACTION_RETRIES", "1", &init.max_retries)) {
		policy = compaction_policy_new(&init);

		if (policy)
			return policy;
	}

	if (!sp_err_is(&ValueError) && !sp_err_is(&TypeError))
		return NULL;

	sp_err_clear();

	return compaction_policy_new(NULL);
}

/**
 * @brief Gives the session corpus's prompt and rules.
 *
 * A corpus may declare a domain prompt of its own; the generic one is used
 * otherwise, and when the declared file cannot be read (a warning says so).
 *
 * @return The instructions, their source, the global rules and the corpus
 *         rules; NULL with a pending error.
 * @exception OSError when a rule file cannot be read.
 */

struct rag_chat_corpus_prompt_result *rag_chat_corpus_prompt(void)
{
	struct rag_chat_corpus_prompt_result *result = SP_NEW(struct rag_chat_corpus_prompt_result);
	sp_val *declared = corpus_search_corpus_property("prompt_file", NULL);
	char *global_rules, *project_rules;

	/*
	 * A corpus may declare a domain prompt of its own; otherwise the
	 * generic one. Normative guidance is not here: it is attached to the
	 * standard binding.
	 */

	result->system_instructions = RAG_CHAT_ADHOC_PROMPT;
	result->system_source = "built_in_adhoc_prompt";

	if (spv_truthy(declared)) {
		char *prompt_file = spv_to_str(declared);
		char *path = sp_path_isabs(prompt_file) ?
				     prompt_file :
				     sp_path_join(chat_settings_app_dir(), prompt_file, NULL);
		char *text = sp_fs_read_text(path);

		if (text) {
			result->system_instructions = text;
			result->system_source = path;
		} else if (sp_err_is(&OSError)) {
			sp_print("%scorpus prompt_file unreadable (%s) — using the generic prompt%s",
				 C_WARN, sp_err_msg(), C_RST);
			sp_err_clear();
		} else {
			return NULL;
		}
	}

	global_rules = turn_context_load_rules();

	if (!global_rules)
		return NULL;

	project_rules = turn_context_load_corpus_rules();

	if (!project_rules)
		return NULL;

	result->global_rules = global_rules;
	result->project_rules = project_rules;

	return result;
}

/**
 * @brief Forgets what the last answer engaged.
 *
 * The turn a follow-up would refer back to is gone with the history
 * (/clear) or belongs to another conversation (/session switch).
 */

void rag_chat_reset_conversation_state(void)
{
	standard_session_set_standard_engaged_before(false);
	standard_session_set_standard_prior_clauses(sp_strv_new());
	standard_session_set_standard_prior_answer("");
	standard_session_set_standard_prior_requirements(requirement_set_new(sp_vec_new(), ""));
}

/**
 * @brief Points the history at a conversation and holds its lock.
 *
 * @param name  The conversation; NULL for the default one.
 * @param lock  The session's lock.
 * @return 0, or -1 with a pending error.
 * @exception ConversationError when the name is invalid or the conversation
 *            is open in another process.
 * @exception OSError when the lock file cannot be created.
 */

int rag_chat_use_conversation(const char *name, struct conversation_lock *lock)
{
	const char *path = conversation_sessions_history_file(
		session_workspace_default_history_file(), name);

	if (!path)
		return -1;

	if (conversation_lock_acquire(lock, path) < 0)
		return -1;

	session_workspace_set_conversation(name);
	session_workspace_set_history_file(path);

	return 0;
}

/**
 * @brief Carries out one /session request, raising ConversationError when refused.
 *
 * @param words    The words after "/session".
 * @param history  The conversation in progress.
 * @param lock     The session's lock.
 * @return The history to continue with; NULL with a pending error.
 */

static sp_val *session_request(const struct sp_strv *words, sp_val *history,
			       struct conversation_lock *lock)
{
	const char *action = words->len ? words->items[0] : "list";
	const char *name = words->len == 2 ? words->items[1] : NULL;
	const char *current = session_workspace_conversation();
	const char *default_file = session_workspace_default_history_file();

	if (sp_streq(action, "list") && words->len <= 1) {
		struct sp_strv *lines = conversation_sessions_summary_lines(default_file, current,
									    lock);

		if (!lines)
			return NULL;

		sp_print("%s\n", sp_join("\n", lines));

		return history;
	}

	if ((sp_streq(action, "new") || sp_streq(action, "switch")) && words->len == 2) {
		const char *target = sp_streq(name, "default") ? NULL : name;
		const char *path = conversation_sessions_history_file(default_file, target);
		bool held, same;

		if (!path)
			return NULL;

		if (sp_streq(action, "new") && sp_fs_exists(path))
			return static_cast<sp_val*>(sp_raise(&ConversationError, "session %s exists: /session switch %s",
					name, name));

		same = !target || (current && sp_streq(target, current));

		if (sp_streq(action, "switch") && !same && !sp_fs_exists(path)) {
			held = conversation_lock_held_elsewhere(path);
			SP_PROPAGATE(NULL);

			if (!held)
				return static_cast<sp_val*>(sp_raise(&ConversationError,
						"no session named %s: /session new %s", name, name));
		}

		if (session_history_save_history(history) < 0)
			return NULL;

		if (rag_chat_use_conversation(target, lock) < 0)
			return NULL;

		rag_chat_reset_conversation_state();
		history = session_history_load_history();

		if (!history)
			return NULL;

		if (!sp_fs_exists(path) && session_history_save_history(history) < 0)
			return NULL;

		sp_print("Session %s: %zu messages.\n", conversation_sessions_describe(target),
			 spv_len(history));

		return history;
	}

	if (sp_streq(action, "rm") && words->len == 2) {
		if (conversation_sessions_remove(default_file, name, current) < 0)
			return NULL;

		sp_print("Session %s removed.\n", name);

		return history;
	}

	sp_print("%s\n", CONVERSATION_SESSIONS_USAGE);

	return history;
}

/**
 * @brief Runs /session: lists, creates, switches to or removes a named conversation.
 *
 * A request that cannot be honoured is reported on the terminal and leaves
 * the session as it was.
 *
 * @param argument  What follows "/session" on the line.
 * @param history   The conversation in progress, a list.
 * @param lock      The session's lock.
 * @return The history to continue with: the one given, or that of the
 *         conversation switched to; NULL with a pending error.
 * @exception OSError when a history file cannot be read or written.
 */

sp_val *rag_chat_session_command(const char *argument, sp_val *history,
				 struct conversation_lock *lock)
{
	sp_val *result = session_request(sp_split(argument, NULL), history, lock);

	if (result)
		return result;

	if (!sp_err_is(&ConversationError))
		return NULL;

	sp_print("%s/session: %s%s\n", C_ERR, sp_err_msg(), C_RST);
	sp_err_clear();

	return history;
}

/**
 * @brief Records how a turn ended, as one line of the turn recording.
 *
 * A reader of the recording takes the line at its face value; nothing else
 * is printed. A file that cannot be written does not cost the session. The
 * turn that ends twice (a budget ceiling, then its completed answer) keeps
 * the ending that happened.
 *
 * @param turn_index       Number of the turn.
 * @param terminal_reason  How it ended; NULL when nothing was recorded.
 * @param recorded         Number of the last turn recorded, 0 for none;
 *                         updated.
 */

static void record_terminal_reason(int64_t turn_index, const char *terminal_reason,
				   int64_t *recorded)
{
	const char *path = sp_strip(sp_env_get(SESSION_REPLAY_RECORD_ENV, ""));
	char *line;

	if (!path[0])
		return;

	if (!terminal_reason)
		terminal_reason = "no_reason_recorded";

	if (*recorded && *recorded == turn_index)
		return;

	*recorded = turn_index;
	line = sp_json_dumps_ex(spv_dict_of("kind", spv_str("turn_end"),
					    "turn", spv_int(turn_index),
					    "terminal_reason", spv_str(terminal_reason), NULL),
				SP_JSON_UNICODE, -1);

	if (sp_fs_append_text(path, sp_cat(line, "\n", NULL)) < 0)
		sp_err_clear();
}

/**
 * @brief Gives the training episode of the exchange at the end of the history.
 *
 * It is the one its answer was recorded with, not the last one run: /undo
 * and a direct command both leave the last session pointing at an answer
 * that is no longer the one being rated.
 *
 * @param store            The training store.
 * @param history          The conversation, a list that is not empty.
 * @param last_session_id  Session of the last answered turn, used when the
 *                         last message names none; NULL for none.
 * @return The episode id; NULL when the exchange has no session or no
 *         episode. A NULL return is an error only when sp_err() says so.
 * @exception IndexError when the history is empty; also what the store
 *            raises.
 */

const char *rag_chat_exchange_episode(struct training_store *store, const sp_val *history,
				      const char *last_session_id)
{
	sp_val *last = spv_at(history, -1);
	const char *session_id;

	if (!last)
		return static_cast<const char*>(sp_raise(&IndexError, "list index out of range"));

	session_id = spv_has(last, "session_id") ? spv_as_str(spv_get(last, "session_id")) :
						   last_session_id;

	if (sp_empty(session_id))
		return NULL;

	return training_store_latest_episode_id(store, session_id);
}

/**
 * @brief Hands the settled window to a recording opened before it.
 *
 * The recorder restates its header once, so a replay finds the window the
 * session planned against. A header that cannot be restated costs nothing.
 *
 * @param backend  The session's backend.
 * @param window   The window, in tokens.
 */

static void note_recording_window(struct model_backend *backend, int64_t window)
{
	struct recording_backend *recording = recording_backend_cast(backend);

	if (!recording)
		return;

	recording_backend_note_context_window(recording, window);

	if (sp_err_is(&OSError))
		sp_err_clear();
}

/** State a turn shares with the callbacks it hands the controller. */

struct turn {
	const char *user_input;
	struct model_backend *backend;
	const char *system_prompt;
	struct sp_vec *task_context_items;
	struct agent_runtime *runtime;
	struct checkpoint_manager *checkpoint_manager;
	struct diff_evidence_service *diff_service;
	bool bench_recorded;
};

/**
 * @brief Routes one tool call of the turn to the session's tool router.
 *
 * @param ctx           Unused.
 * @param context       The turn.
 * @param tool_call_id  Id of the call in the model's message.
 * @param name          The tool.
 * @param arguments     Its arguments, a dict.
 * @param cache         The turn's execution cache.
 * @return The envelope; NULL with a pending error.
 */

static struct tool_result_envelope *route_call(void *ctx, struct agent_context *context,
					       const char *tool_call_id, const char *name,
					       const sp_val *arguments, sp_val *cache)
{
	struct tool_routing_route_opts opts = {
		.task_id = agent_context_task_id(context),
		.trace = context->trace,
		.tool_call_id = tool_call_id,
		.cancellation = context->cancellation,
		.agent_context = context,
	};

	return tool_routing_route_tool_envelope(name, spv_copy(arguments), cache, &opts);
}

/**
 * @brief Builds the control plane the coding core works through.
 *
 * @param ctx         Unused.
 * @param context     The turn.
 * @param cache       The turn's execution cache.
 * @param record      Receives every tool record.
 * @param record_ctx  Passed to record.
 * @return The host; NULL with a pending error.
 */

static struct host *coding_host(void *ctx, struct agent_context *context, sp_val *cache,
				agent_context_core_record_fn record, void *record_ctx)
{
	struct spear_host *host = tool_routing_coding_host(context, cache, record, record_ctx);

	return host ? spear_host_as_host(host) : NULL;
}

/**
 * @brief Runs the project's own verification command for the runtime.
 *
 * @param ctx      Unused.
 * @param command  The command.
 * @param output   Receives its detail.
 * @return Its status.
 */

static const char *project_verifier(void *ctx, const char *command, const char **output)
{
	return project_checks_verify_project_command(command, output);
}

/**
 * @brief Runs a declared normative check for the runtime.
 *
 * @param ctx        Unused.
 * @param command    The command.
 * @param exit_code  Receives its exit status.
 * @param output     Receives its output.
 * @return Its status.
 */

static const char *normative_check(void *ctx, const char *command, sp_val **exit_code,
				   const char **output)
{
	return project_checks_run_normative_check(command, exit_code, output);
}

/**
 * @brief Runs one check of the operator's task contract.
 *
 * @param ctx      The turn's agent context.
 * @param command  The check's command.
 * @return The run; NULL with a pending error.
 */

static struct check_run *contract_check(void *ctx, const char *command)
{
	struct agent_context *context = static_cast<struct agent_context*>(ctx);

	return project_checks_run_task_contract_check(command, context->cancellation);
}

/**
 * @brief Opens the session record of a child agent.
 *
 * @param ctx     Unused.
 * @param role    The child's role.
 * @param parent  The turn that delegates.
 * @param state   The child's working state.
 * @return The child's session.
 */

static struct session_handle *child_session_factory(void *ctx, enum agent_role role,
						    struct agent_context *parent,
						    struct working_state *state)
{
	struct session_configuration *configuration = session_configuration_new(
		sp_path_realpath(session_workspace_project_root()), session_workspace_project(),
		execution_mode_str(EXECUTION_MODE_SAFE));

	configuration->provider = parent->provider;
	configuration->model = parent->model;

	return session_handle_new(&chat_settings_session_store()->base,
				  session_store_new_session_id(), configuration, 0);
}

/**
 * @brief Runs the project's acceptance bench for the controller.
 *
 * @param ctx      Unused.
 * @param context  The turn.
 * @return The bench's verdict.
 */

static sp_val *verification_runner(void *ctx, struct agent_context *context)
{
	return project_checks_run_project_bench(context);
}

/** What the read-only Git diff of the workspace produced. */

struct git_diff {
	struct tool_result *result;
};

/**
 * @brief Gives the bytes of the Git diff already run.
 *
 * @param ctx  The struct git_diff.
 * @return The diff, as the command's text.
 */

static struct sp_bytes git_diff_bytes(void *ctx)
{
	struct git_diff *diff = static_cast<struct git_diff*>(ctx);
	char *text = session_workspace_command_result_text(diff->result);
	struct sp_bytes bytes = { (const uint8_t *)sp_or(text, ""), strlen(sp_or(text, "")) };

	return bytes;
}

/**
 * @brief Gives the diff evidence of what the turn changed.
 *
 * From the checkpoint when the turn has one, else from a read-only Git diff
 * of the workspace.
 *
 * @param ctx      The struct turn.
 * @param context  The turn's agent context.
 * @return The evidence; NULL with a pending error.
 */

static struct diff_evidence *current_diff_evidence(void *ctx, struct agent_context *context)
{
	struct turn *turn = static_cast<struct turn*>(ctx);
	struct working_state *state = context->working_state;
	enum execution_mode safe = EXECUTION_MODE_SAFE;
	struct session_workspace_run_cmd_result_opts opts = {
		.need_confirm = false,
		.cancellation = context->cancellation,
		.execution_mode = &safe,
	};
	struct git_diff *diff = SP_NEW(struct git_diff);
	struct sp_set *changed;
	struct sp_strv *changed_paths;
	struct diff_evidence *evidence;

	if (context->checkpoint) {
		evidence = diff_evidence_service_from_checkpoint(turn->diff_service,
								 turn->checkpoint_manager,
								 context->checkpoint);

		if (evidence || !sp_err_is(&Exception))
			return evidence;

		{
			char *reason = sp_fmt("checkpoint diff unavailable: %s",
					      sp_err_type()->name);

			sp_err_clear();

			return diff_evidence_service_unavailable(
				turn->diff_service,
				sp_set_sorted(working_state_relevant_files(state)), reason);
		}
	}

	changed = sp_set_union(state->modified_files, state->created_files);
	changed = sp_set_union(changed, state->deleted_files);
	changed_paths = sp_set_sorted(changed);
	diff->result = session_workspace_run_cmd_result("git diff --no-ext-diff --binary -- .",
							 &opts);

	if (!diff->result)
		return NULL;

	if (!sp_streq(diff->result->status, "ok") ||
	    (diff->result->exit_code && spv_as_int(diff->result->exit_code, 0) != 0))
		return diff_evidence_service_unavailable(
			turn->diff_service, changed_paths,
			sp_fmt("read-only Git diff unavailable: %s (exit %s)", diff->result->status,
			       spv_to_str(diff->result->exit_code)));

	return diff_evidence_service_from_git(turn->diff_service, agent_context_task_id(context),
					      git_diff_bytes, diff, changed_paths);
}

/**
 * @brief Applies a file the model printed instead of writing it, on the legacy runtime.
 *
 * Nothing is synthesized for a turn that may not write, nor on the coding
 * loop, which changes files through its tools only.
 *
 * @param ctx      The struct turn.
 * @param context  The turn's agent context.
 * @param result   What the runtime produced.
 * @return The result, changed in place; NULL with a pending error.
 */

static struct agent_result *compatibility_mutation(void *ctx, struct agent_context *context,
						   struct agent_result *result)
{
	struct turn *turn = static_cast<struct turn*>(ctx);
	struct sp_strv *tool_log;
	char *block, *language = NULL;
	const char *target, *rel;
	bool looks_garbage;

	if (!session_workspace_mutation_permitted(context))
		return result;

	if (sp_streq(sp_or(context->execution_core, "legacy"), "coding"))
		return result;

	block = reply_edits_extract_code_block_with_language(
		!sp_empty(result->final_response) ? result->final_response :
						    sp_join("\n", result->transcript),
		&language);
	tool_log = sp_strv_copy(result->tool_log);
	target = reply_edits_guess_target_file(turn->user_input, tool_log);
	looks_garbage = !sp_empty(block) &&
			sp_re_search_p("<function=|<parameter=|\\{\\s*\"name\"\\s*:\\s*\"", 0,
				       block) != NULL;

	if (!(!sp_empty(block) && !sp_empty(target) && sp_cplen(block) > 200 && !looks_garbage &&
	      !session_workspace_is_excluded_path(target)))
		return result;

	if (!reply_edits_block_fits_target(block, language, target)) {
		/* Said aloud: a silent decline leaves the model rediscovering it. */

		sp_print("\n%s  ⎿ the printed block is not %s's kind of content — not "
			 "applying it. Name the file to write, or ask for the tool call.%s",
			 C_DIM, sp_path_basename(target), C_RST);

		return result;
	}

	rel = sp_path_relpath(target, session_workspace_project_root());

	if (sp_fs_is_file(target)) {
		bool edited = reply_edits_try_surgical_edits(
			turn->backend, turn->system_prompt, sp_vec_copy(result->conversation), rel,
			block, result->execution_cache, tool_log, turn->task_context_items, context,
			turn->runtime);

		SP_PROPAGATE(NULL);

		if (edited)
			result->did_modify = true;
	}

	if (!result->did_modify) {
		char *applied;

		sp_print("\n%s  ⎿ model printed a full file — applying to %s%s", C_DIM, rel,
			 C_RST);
		applied = tool_routing_execute_tool("write_file",
						    spv_dict_of("path", spv_str(rel),
								"content", spv_str(block), NULL),
						    result->execution_cache, context);

		if (!applied) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_print("  %s⎿ apply failed: %s%s", C_ERR, sp_err_msg(), C_RST);
			sp_err_clear();
		} else if (sp_startswith(applied, "OK")) {
			result->did_modify = true;
			sp_strv_push(tool_log, sp_fmt("write_file %s (from code block)", rel));
		}
	}

	result->tool_log = tool_log;

	return result;
}

/**
 * @brief Records the trajectory of a turn the project's bench judged.
 *
 * @param ctx      The struct turn.
 * @param context  The turn's agent context.
 * @param result   What the runtime produced.
 * @param verdict  Whether the bench passed.
 * @param source   "bench" or "bench_retry"; anything else is ignored.
 */

static void project_bench_observer(void *ctx, struct agent_context *context,
				   struct agent_result *result, bool verdict, const char *source)
{
	struct turn *turn = static_cast<struct turn*>(ctx);
	int64_t count;

	if (!sp_streq(source, "bench") && !sp_streq(source, "bench_retry"))
		return;

	count = session_history_save_trajectory(turn->user_input, result->trajectory,
						result->final_response, verdict ? "pass" : "fail",
						source, agent_context_task_id(context));

	if (count < 0)
		return;

	turn->bench_recorded = true;
	sp_print("  %s⎿ %s %s%s — trajectory recorded (%lld in %s)%s\n", C_DIM,
		 sp_streq(source, "bench_retry") ? "repair bench" : "bench",
		 verdict ? C_OK "passed" C_RST : C_ERR "FAILED" C_RST, C_DIM, (long long)count,
		 sp_path_basename(session_history_trajectory_file()), C_RST);
}

/**
 * @brief Reads a benchmark switch of the environment.
 *
 * @param name  The switch, SPEAR_BENCH_<NAME> in upper case.
 * @param dflt  Its value when unset.
 * @return Whether it is on: "1", "true", "yes" or "on", whatever its case.
 */

static bool benchmark_toggle(const char *name, bool dflt)
{
	const char *raw = sp_env_get(sp_cat("SPEAR_BENCH_", sp_upper(name), NULL), NULL);
	char *value;

	if (!raw)
		return dflt;

	value = sp_lower(sp_strip(raw));

	return sp_streq(value, "1") || sp_streq(value, "true") || sp_streq(value, "yes") ||
	       sp_streq(value, "on");
}

/**
 * @brief Keeps a turn that ended without its answer in the history.
 *
 * @param history          The conversation.
 * @param user_input       The request.
 * @param response         What the turn answered so far.
 * @param task_result      How it ended.
 * @param reason           Why it ended; NULL reads as "None".
 * @param last_session_id  Session the answer belongs to.
 * @return 0, or -1 with a pending error.
 */

static int keep_cut_turn(sp_val *history, const char *user_input, const char *response,
			 const struct task_result *task_result, const char *reason,
			 const char *last_session_id)
{
	char *reply = cut_turn_cut_turn_reply(response, terminal_ui_runtime_tool_log(task_result),
					      reason ? reason : "None");

	if (!reply)
		return 0;

	spv_append(history, spv_dict_of("role", spv_str("user"), "content", spv_str(user_input),
					NULL));
	spv_append(history, spv_dict_of("role", spv_str("assistant"), "content", spv_str(reply),
					"session_id",
					last_session_id ? spv_str(last_session_id) : NULL, NULL));

	return session_history_save_history(history);
}

/**
 * @brief Archives one history entry.
 *
 * @param role     Its role.
 * @param content  Its text.
 * @return 0, or -1 with a pending error.
 */

static int archive(const char *role, const char *content)
{
	return session_history_archive_entry(spv_dict_of("role", spv_str(role),
							 "content", spv_str(content), NULL));
}

/**
 * @brief Builds the prompt fragments of one phase.
 *
 * @param base      The fragments every phase shares.
 * @param rendered  What the phase renders to, a dict.
 * @return The items; NULL with a pending error.
 */

static struct sp_vec *
context_items_for(const struct turn_context_build_task_context_items_opts *base,
		  const sp_val *rendered)
{
	struct turn_context_build_task_context_items_opts opts = *base;

	opts.global_rules = spv_get_str(rendered, "global_rules");
	opts.project_rules = spv_get_str(rendered, "project_rules");
	opts.memories = spv_get_str(rendered, "memories");
	opts.skills = spv_get_str(rendered, "skills");
	opts.retrieval = spv_get_str(rendered, "retrieval");

	return turn_context_build_task_context_items(&opts);
}

/**
 * @brief Joins the contents of prompt fragments.
 *
 * @param items  struct context_item *.
 * @return The system prompt they make.
 */

static char *join_items(const struct sp_vec *items)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; i < items->len; i++)
		sp_buf_add(buf, ((struct context_item *)items->items[i])->content);

	return sp_buf_str(buf);
}

/** What the chat loop carries from one line to the next. */

struct session {
	struct conversation_lock *lock;
	const char *focus;
	bool local_shell;
	struct rag_chat_corpus_prompt_result *prompt;
	const char *base_prompt;
	struct sp_vec *collection;
	struct model_backend *backend;
	const char *provider;
	sp_val *history;
	const char *last_session_id;
	int64_t turn_index;
	int64_t recorded_reason;
	struct task_contract_declaration *pending_contract;
	const char *pending_contract_root;
	struct task_scope *pending_scope;
	struct experiment_spec *pending_strategy;
};

/** How a command handler left the loop. */

enum step {
	STEP_ERROR = -1, /**< An error is pending. */
	STEP_NEXT,       /**< Read the next line. */
	STEP_TURN,       /**< Run the line as a model turn. */
};

/**
 * @brief Opens the corpus prompt and the retrieval of the session's corpus.
 *
 * @param s  The session.
 * @return 0, or -1 with a pending error.
 */

static int open_corpus(struct session *s)
{
	s->prompt = rag_chat_corpus_prompt();

	if (!s->prompt)
		return -1;

	s->base_prompt = sp_cat(s->prompt->system_instructions, s->prompt->global_rules,
				s->prompt->project_rules, model_io_tool_guide(), NULL);
	s->collection = corpus_search_init_store();
	SP_PROPAGATE(-1);
	corpus_search_collection = s->collection;

	return 0;
}

/**
 * @brief Runs a !command: direct tool use, no model.
 *
 * @param s           The session.
 * @param user_input  The line.
 * @return The next step.
 */

static enum step bang_command(struct session *s, const char *user_input)
{
	char *result = operator_input_handle_bang_command(user_input, s->local_shell);
	const char *verb = sp_split_n(user_input, NULL, 1)->items[0];
	bool reading = sp_streq(verb, "!read") || sp_streq(verb, "!cat");
	char *entry;

	SP_PROPAGATE(STEP_ERROR);

	/* A file read here may be the only place the next turn names the standard. */

	if (!sp_empty(result) && reading)
		standard_session_set_standard_read_context(result);

	if (sp_empty(result))
		return STEP_NEXT;

	/* A !read hands the model a document; the reader already caps the file. */

	entry = sp_cat("[tool result]\n", sp_cpslice(result, 0, reading ? 16000 : 2000), NULL);
	spv_append(s->history, spv_dict_of("role", spv_str("user"), "content",
					   spv_str(user_input), NULL));
	spv_append(s->history, spv_dict_of("role", spv_str("assistant"), "content", spv_str(entry),
					   "session_id", NULL, NULL));

	if (archive("user", user_input) < 0 || archive("assistant", entry) < 0)
		return STEP_ERROR;

	return session_history_save_history(s->history) < 0 ? STEP_ERROR : STEP_NEXT;
}

/**
 * @brief Gives the store of trajectory learning.
 *
 * @return The store under the state directory.
 */

static struct episode_store *learning_episode_store(void)
{
	return episode_store_new(sp_path_join(chat_settings_state_dir(),
					      "trajectory-learning.sqlite3", NULL));
}

/**
 * @brief Runs /strategy: arms, shows or clears a strategy experiment.
 *
 * @param s        The session.
 * @param payload  What follows "/strategy", stripped.
 * @return The next step.
 */

static enum step strategy_command(struct session *s, const char *payload)
{
	if (sp_streq(payload, "off")) {
		s->pending_strategy = NULL;
		sp_print("Pending strategy experiment cleared.");
	} else if (!payload[0]) {
		struct episode_store *store = learning_episode_store();
		sp_val *recent = store ? episode_store_recent(store,
							      session_workspace_project_root(),
							      TRAJECTORY_LEARNING_MAX_EPISODES) :
					 NULL;
		char *report = recent ? strategy_learning_report(recent) : NULL;

		if (!report) {
			if (!sp_err_is(&Exception))
				return STEP_ERROR;

			sp_print("Strategy memory unavailable (%s)", sp_err_type()->name);
			sp_err_clear();
		} else {
			sp_print("%s", report);

			if (s->pending_strategy)
				sp_print("Pending: %s %s", s->pending_strategy->case_,
					 s->pending_strategy->mode);
		}
	} else {
		struct experiment_spec *spec =
			strategy_learning_parse_spec(payload, session_workspace_project_root());

		if (!spec) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&TypeError))
				return STEP_ERROR;

			sp_print("Invalid strategy experiment: %s; previous experiment unchanged.",
				 sp_err_msg());
			sp_err_clear();
		} else {
			s->pending_strategy = spec;
			sp_print("Strategy experiment armed: %s %s", spec->case_, spec->mode);
		}
	}

	return STEP_NEXT;
}

/**
 * @brief Runs /scope: arms, shows or clears the advisory task focus.
 *
 * @param s        The session.
 * @param payload  What follows "/scope", stripped.
 * @return The next step.
 */

static enum step scope_command(struct session *s, const char *payload)
{
	struct task_scope *scope;

	if (sp_streq(payload, "off")) {
		s->pending_scope = NULL;
		sp_print("Task focus cleared.");
	} else if (!payload[0]) {
		sp_print("Usage: /scope <JSON> | /scope off");

		if (s->pending_scope)
			sp_print("%s", task_scope_prompt_note(s->pending_scope));
	} else {
		scope = task_scope_parse_scope(payload, session_workspace_project_root());

		if (!scope) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&TypeError))
				return STEP_ERROR;

			sp_print("Invalid task focus: %s; previous focus unchanged.", sp_err_msg());
			sp_err_clear();
		} else {
			s->pending_scope = scope;
			sp_print("Advisory task focus armed for next task.");
			sp_print("%s", task_scope_prompt_note(scope));
		}
	}

	return STEP_NEXT;
}

/**
 * @brief Runs /contract: arms, shows or clears the operator's task contract.
 *
 * @param s        The session.
 * @param payload  What follows "/contract", stripped.
 * @return The next step.
 */

static enum step contract_command(struct session *s, const char *payload)
{
	struct task_contract_declaration *declaration;

	if (sp_streq(payload, "off")) {
		s->pending_contract = NULL;
		sp_print("Task contract cleared.");
	} else if (!payload[0]) {
		sp_print("Usage: /contract <JSON> | /contract off");

		if (s->pending_contract)
			sp_print("Pending contract: %s", s->pending_contract->contract_id);
	} else {
		declaration = task_contract_input_parse_contract(payload);

		if (!declaration) {
			if (!sp_err_is(&ValueError) && !sp_err_is(&TypeError))
				return STEP_ERROR;

			sp_print("Invalid task contract: %s", sp_err_msg());
			sp_err_clear();
		} else {
			s->pending_contract_root =
				sp_path_realpath(session_workspace_project_root());
			s->pending_contract = declaration;
			sp_print("Task contract %s armed for next task (%zu checks).",
				 declaration->contract_id, declaration->checks->len);
		}
	}

	return STEP_NEXT;
}

/**
 * @brief Runs /standard, the operator's branch over the standards store.
 *
 * Ingestion and revision changes never reach the tool registry, the runtime
 * or the model.
 *
 * @param user_input  The line.
 * @return The next step.
 */

static enum step standard_command(const char *user_input)
{
	struct standard_operator *op = chat_settings_standard_operator();
	char *label = sp_cat(sp_join(" ", sp_strv_slice(sp_split(user_input, NULL), 0, 2)), "…",
			     NULL);
	struct spinner *spinner = spinner_enter(spinner_new(label));
	struct spinner_progress *progress = spinner_progress_new(spinner);
	struct sp_err_state *pending;
	char *result;

	op->progress = spinner_progress_call;
	op->progress_ctx = progress;
	result = standard_commands_handle_standard_command(user_input, op);
	pending = sp_err_fetch();
	spinner_progress_finish(progress);
	spinner_exit(spinner);
	sp_err_restore(pending);
	op->progress = NULL;
	op->progress_ctx = NULL;

	if (!result) {
		if (!sp_err_is(&StandardCommandError) && !sp_err_is(&OSError) &&
		    !sp_err_is(&ValueError))
			return STEP_ERROR;

		result = sp_fmt("Standard command error: %s", sp_err_msg());
		sp_err_clear();
	}

	sp_print("\n%s\n", result);

	return STEP_NEXT;
}

/**
 * @brief Runs /finetune, the operator's fine-tuning control plane.
 *
 * @param user_input  The line.
 * @return The next step.
 */

static enum step finetune_command(const char *user_input)
{
	char *label = sp_cat(sp_join(" ", sp_strv_slice(sp_split(user_input, NULL), 0, 2)), "…",
			     NULL);
	struct spinner *spinner = spinner_enter(spinner_new(label));
	struct training_controller *controller = rag_chat_operator_training_controller();
	struct sp_err_state *pending;
	char *result = NULL;

	if (controller)
		result = finetune_commands_handle_finetune_command(user_input, controller);

	pending = sp_err_fetch();
	spinner_exit(spinner);
	sp_err_restore(pending);

	if (!result) {
		if (!sp_err_is(&FinetuneCommandError) && !sp_err_is(&OSError) &&
		    !sp_err_is(&ValueError))
			return STEP_ERROR;

		sp_print("\nFine-tuning command error: %s\n", sp_err_msg());
		sp_err_clear();

		return STEP_NEXT;
	}

	sp_print("\n%s\n", result);

	return STEP_NEXT;
}

/**
 * @brief Runs /cd: moves the session's corpus, not where the tools run.
 *
 * @param s           The session.
 * @param user_input  The line.
 * @return The next step.
 */

static enum step cd_command(struct session *s, const char *user_input)
{
	const char *arg = sp_strip(user_input + 3);
	const char *target, *launch;
	sp_val *previous, *spec;

	if (!arg[0])
		arg = session_workspace_project_root();

	target = sp_path_realpath(sp_path_join(s->focus, sp_path_expanduser(arg), NULL));
	launch = sp_path_realpath(session_workspace_project_root());

	if (!sp_fs_is_dir(target)) {
		sp_print("%s/cd: %s: no such directory%s\n", C_ERR, arg, C_RST);

		return STEP_NEXT;
	}

	if (!sp_streq(target, launch) && !sp_startswith(target, sp_cat(launch, "/", NULL))) {
		sp_print("%s/cd: %s is outside %s, where this session was launched — relaunch "
			 "spear there%s\n",
			 C_ERR, target, launch, C_RST);

		return STEP_NEXT;
	}

	if (session_history_save_history(s->history) < 0)
		return STEP_ERROR;

	previous = spv_copy(session_workspace_project_spec());
	spec = corpus_registry_corpus_at(target, NULL);

	if (!spec || session_workspace_set_project(spec) < 0)
		return STEP_ERROR;

	if (!session_history_fresh_session() &&
	    conversation_lock_acquire(s->lock, session_workspace_history_file()) < 0) {
		if (!sp_err_is(&ConversationError))
			return STEP_ERROR;

		{
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();

			if (session_workspace_set_project(previous) < 0)
				return STEP_ERROR;

			sp_print("%s/cd: %s%s\n", C_ERR, message, C_RST);
		}

		return STEP_NEXT;
	}

	s->focus = target;

	if (open_corpus(s) < 0)
		return STEP_ERROR;

	s->history = session_history_load_history();

	if (!s->history)
		return STEP_ERROR;

	if (s->collection && s->collection->len) {
		char *summary = startup_banner_corpus_summary(s->collection);

		if (!summary)
			return STEP_ERROR;

		sp_print("%s  ⎿  %s%s\nCorpus: %s (%s) — %s\n", C_DIM, target, C_RST,
			 session_workspace_project(), session_workspace_corpus_root(), summary);
	} else {
		sp_print("%s  ⎿  %s%s\nCorpus: %s (%s)\n", C_DIM, target, C_RST,
			 session_workspace_project(), session_workspace_corpus_root());
	}

	return STEP_NEXT;
}

/**
 * @brief Runs a program in the foreground, the terminal its own.
 *
 * @param argv        The program and its arguments.
 * @param returncode  Receives its exit status.
 * @return 0; -1 with OSError pending when it could not be started.
 */

static int run_foreground(const struct sp_strv *argv, int *returncode)
{
	struct sp_proc_result *result = sp_proc_run(argv, NULL);

	if (!result)
		return -1;

	*returncode = result->returncode;

	return 0;
}

/**
 * @brief Runs /reindex: rebuilds the session corpus's index, then reopens it.
 *
 * @param s  The session.
 * @return The next step.
 */

static enum step reindex_command(struct session *s)
{
	struct sp_strv *command;
	int returncode;

	sp_print("Reindexing...");

	/* Root, destination collection and exclusions all come from the command. */

	command = corpus_search_reindex_command();

	if (!command || run_foreground(command, &returncode) < 0)
		return STEP_ERROR;

	if (returncode != 0) {
		sp_print("Reindex failed (exit %d); the index may be incomplete. Inspect the "
			 "indexer output.",
			 returncode);

		return STEP_NEXT;
	}

	s->collection = corpus_search_init_store();
	SP_PROPAGATE(STEP_ERROR);
	corpus_search_collection = s->collection;

	if (s->collection && s->collection->len) {
		char *summary = startup_banner_corpus_summary(s->collection);

		if (!summary)
			return STEP_ERROR;

		sp_print("Index: %s\n", summary);
	}

	return STEP_NEXT;
}

/**
 * @brief Runs /history: lists the conversation.
 *
 * @param s  The session.
 */

static void history_command(struct session *s)
{
	sp_val *msg;
	size_t i = 0;

	if (!spv_len(s->history)) {
		sp_print("(empty)\n");

		return;
	}

	SPV_LIST_FOREACH(s->history, msg) {
		const char *role = spv_str_or(spv_get(msg, "role"), "");
		sp_val *content = spv_get(msg, "content");
		const char *text = spv_truthy(content) ? spv_to_str(content) : "";

		sp_print("  %3zu [%s] %s %s", i++, sp_ljust(role, 9, ' '),
			 sp_streq(role, "user") ? ">>>" : "   ", sp_cpslice(text, 0, 100));
	}

	sp_print("\n  (%zu messages)\n", spv_len(s->history));
}

/**
 * @brief Runs /skills: lists the skills and why one would not be offered here.
 *
 * @return 0, or -1 with a pending error.
 */

static int skills_command(void)
{
	struct sp_vec *skills = knowledge_commands_load_skills();
	struct skill_library_applies_to_opts opts = {
		.project = session_workspace_project(),
		.kind = session_workspace_project_kind(),
		.families = workspace_context_project_families(session_workspace_project_spec(),
							       NULL),
	};
	size_t i;

	if (!skills)
		return sp_err() ? -1 : (sp_print("(no skills yet — the model saves them after "
						 "completed tasks, with your confirmation)\n"), 0);

	if (!skills->len) {
		sp_print("(no skills yet — the model saves them after completed tasks, with your "
			 "confirmation)\n");

		return 0;
	}

	for (i = 0; i < skills->len; i++) {
		struct skill *skill = static_cast<struct skill*>(skills->items[i]);
		struct sp_strv *missing = skill_library_missing_requirements(skill, NULL, NULL);
		const char *scoped = sp_strv_contains(skill->scope, SKILL_LIBRARY_ANY_SCOPE) ?
					     "" :
					     sp_fmt(" [%s]", sp_join(",", skill->scope));
		const char *state = "";
		const char *summary;

		/* Why a skill will not be offered here is worth more than its existence. */

		if (missing && missing->len)
			state = sp_fmt(" %sneeds %s%s", C_DIM, sp_join(", ", missing), C_RST);
		else if (!skill_library_applies_to(skill, &opts))
			state = sp_fmt(" %sother corpus%s", C_DIM, C_RST);

		sp_print("  - %s%s%s", skill->name, scoped, state);
		summary = skill_summary(skill);

		if (!sp_empty(summary))
			sp_print("    %s%s%s", C_DIM, sp_cpslice(summary, 0, 100), C_RST);
	}

	sp_print("  (%zu skills in %s)\n", skills->len, knowledge_commands_skills_dir());

	return 0;
}

/**
 * @brief Runs /trajectory: inspects or searches the recorded trajectories.
 *
 * @param query  What follows "/trajectory", stripped.
 */

static void trajectory_command(const char *query)
{
	struct episode_store *store = learning_episode_store();
	const char *root = session_workspace_project_root();
	char *text = NULL;

	if (store) {
		if (query[0]) {
			text = episode_store_recall(store, root, query);

			if (text && !text[0])
				text = (char*)"(no similar recorded trajectories)";
		} else {
			text = episode_store_inspect(store, root, 5);
		}
	}

	if (text) {
		sp_print("%s", text);
	} else {
		sp_print("Trajectory memory unavailable (%s)",
			 sp_err() ? sp_err_type()->name : "Exception");
		sp_err_clear();
	}

	sp_print("%s", "");
}

/**
 * @brief Runs /recall: adds a rule every corpus and every request carries.
 *
 * @param note  What follows "/recall", stripped.
 * @return 0, or -1 with a pending error.
 */

static int recall_command(const char *note)
{
	const char *learned_file = chat_settings_learned_rules_file();
	char *rules, *text;
	size_t size;

	if (note[0]) {
		if (turn_context_save_learned_rule(note) < 0)
			return -1;

		rules = turn_context_load_rules();

		if (!rules)
			return -1;

		size = sp_cplen(rules);
		sp_print("Recalled into %s — every corpus, every request.",
			 sp_path_basename(learned_file));

		if (size > CHAT_SETTINGS_RULES_BUDGET)
			sp_print("%s  rules are now %zu chars, injected on every request (soft "
				 "limit %d). Trim %s or move a long one into a corpus map.%s",
				 C_WARN, size, CHAT_SETTINGS_RULES_BUDGET, learned_file, C_RST);

		sp_print("%s", "");
	} else if (sp_fs_is_file(learned_file)) {
		text = sp_fs_read_text(learned_file);

		if (!text)
			return -1;

		sp_print("%s", text);
	} else {
		sp_print("(nothing recalled yet — usage: /recall <rule>)\n");
	}

	return 0;
}

/**
 * @brief Tells whether the history ends with a complete exchange.
 *
 * @param history  The conversation.
 * @return true when it ends with a user message and the assistant's answer.
 */

static bool complete_exchange(const sp_val *history)
{
	return spv_len(history) >= 2 &&
	       sp_streq(spv_get_str(spv_at(history, -1), "role"), "assistant") &&
	       sp_streq(spv_get_str(spv_at(history, -2), "role"), "user");
}

/**
 * @brief Runs /good or /bad: rates the last exchange.
 *
 * @param s           The session.
 * @param user_input  "/good" or "/bad".
 * @return 0, or -1 with a pending error.
 */

static int rate_command(struct session *s, const char *user_input)
{
	struct training_store *store = chat_settings_training_store();
	const char *verdict = user_input + 1;
	const char *q, *a, *where;
	bool recorded = false;
	int64_t n;

	if (!complete_exchange(s->history)) {
		sp_print("No complete exchange to rate.\n");

		return 0;
	}

	q = sp_split_n(spv_str_or(spv_get(spv_at(s->history, -2), "content"), ""),
		       "\n\n[Tools executed during this turn", 1)->items[0];
	a = spv_str_or(spv_get(spv_at(s->history, -1), "content"), "");

	if (session_history_archive_entry(spv_dict_of("role", spv_str("feedback"),
						      "verdict", spv_str(verdict),
						      "question", spv_str(sp_cpslice(q, 0, 500)),
						      NULL)) < 0)
		return -1;

	/* The verdict goes beside the captured episode, never as a positive by default. */

	if (store) {
		const char *episode_id = rag_chat_exchange_episode(store, s->history,
								   s->last_session_id);

		if (episode_id && training_store_record_verdict(store, episode_id, verdict) == 0)
			recorded = true;

		sp_err_clear();
	}

	where = recorded ? " and on its training episode" : "";

	if (sp_streq(user_input, "/good")) {
		n = session_history_save_experience(q, a);

		if (n < 0)
			return -1;

		sp_print("Saved as fine-tuning sample (%lld in experience.jsonl)%s\n",
			 (long long)n, where);
	} else {
		sp_print("Noted as bad (archived, not used for training)%s\n", where);
	}

	return 0;
}

/**
 * @brief Runs /fix: the operator's corrected answer to the last exchange.
 *
 * Kept beside its training episode, and put in the history in place of the
 * answer, which would otherwise be imitated.
 *
 * @param s           The session.
 * @param user_input  The line.
 * @return 0, or -1 with a pending error.
 */

static int fix_command(struct session *s, const char *user_input)
{
	struct training_store *store = chat_settings_training_store();
	const char *episode_id = NULL;
	char *text = sp_strip(user_input + 4);

	if (text[0] == '@') {
		char *name = sp_strip(text + 1);
		char *read = sp_fs_read_text(sp_path_expanduser(name));

		if (!read) {
			if (!sp_err_is(&OSError))
				return -1;

			sp_print("%s/fix: cannot read %s: %s%s\n", C_ERR, name, sp_err_msg(), C_RST);
			sp_err_clear();

			return 0;
		}

		text = sp_strip(read);
	}

	if (!text[0]) {
		sp_print("usage: /fix <the corrected answer>  or  /fix @<file holding it>\n");

		return 0;
	}

	if (!complete_exchange(s->history)) {
		sp_print("No complete exchange to correct.\n");

		return 0;
	}

	if (store) {
		episode_id = rag_chat_exchange_episode(store, s->history, s->last_session_id);

		if (episode_id && training_store_record_correction(store, episode_id, text) < 0)
			episode_id = NULL;

		if (sp_err()) {
			sp_print("%s/fix: not recorded: %s%s\n", C_ERR, sp_err_msg(), C_RST);
			sp_err_clear();

			return 0;
		}
	}

	spv_set_str(spv_at(s->history, -1), "content", text);

	if (session_history_save_history(s->history) < 0)
		return -1;

	if (session_history_archive_entry(spv_dict_of(
		    "role", spv_str("feedback"), "verdict", spv_str("fix"), "question",
		    spv_str(sp_cpslice(spv_str_or(spv_get(spv_at(s->history, -2), "content"), ""),
				       0, 500)),
		    NULL)) < 0)
		return -1;

	if (episode_id)
		sp_print("Correction recorded on its training episode (a target, and a preference "
			 "pair against the answer given); the history now holds it.\n");
	else
		sp_print("No training episode for this exchange: the history holds the "
			 "correction, nothing else does.\n");

	return 0;
}

/**
 * @brief Runs /undo: removes the last exchange.
 *
 * A bad answer left in history is a few-shot example the model imitates.
 *
 * @param s  The session.
 * @return 0, or -1 with a pending error.
 */

static int undo_command(struct session *s)
{
	int removed = 0;

	if (spv_len(s->history) &&
	    sp_streq(spv_get_str(spv_at(s->history, -1), "role"), "assistant")) {
		spv_pop(s->history, -1);
		removed++;
	}

	if (spv_len(s->history) && sp_streq(spv_get_str(spv_at(s->history, -1), "role"), "user")) {
		spv_pop(s->history, -1);
		removed++;
	}

	if (!removed) {
		sp_print("Nothing to undo.\n");

		return 0;
	}

	if (session_history_save_history(s->history) < 0)
		return -1;

	sp_print("Last exchange removed (%d message(s)). %zu messages left.\n", removed,
		 spv_len(s->history));

	return 0;
}

/**
 * @brief Runs /tools: lists the direct and operator commands.
 */

static void tools_command(void)
{
	sp_print("\n"
		 C_BOLD "Direct commands (no LLM):" C_RST "\n"
		 "  !read <path>        Read a file\n"
		 "  !ls [path]          List a directory\n"
		 "  !grep <pat> [path]  Search BitBake files\n"
		 "  !find <pattern>     Find files by name\n"
		 "  !edit               Edit a file (interactive)\n"
		 "  !run <cmd>          Run a shell command\n"
		 "  !web <query>        Search the internet (DuckDuckGo)\n"
		 "\n"
		 C_BOLD "LLM questions:" C_RST "\n"
		 "  Type in natural language. The system auto-detects when a tool\n"
		 "  is needed (read, grep, ...) and runs it before handing the\n"
		 "  question to the LLM together with the result.\n"
		 "\n"
		 C_BOLD "Operator task focus (one-shot, advisory only):" C_RST "\n"
		 "  /scope <JSON>       Set objective, focus paths and non-goals for next task\n"
		 "  /scope off          Clear the pending focus\n"
		 "\n"
		 C_BOLD "Operator task contract (one-shot, never sent to the model):" C_RST "\n"
		 "  /contract <JSON>    Bind scoped checks to the next task in this project\n"
		 "  /contract off       Clear the pending contract\n"
		 "\n"
		 C_BOLD "Turn bound:" C_RST "\n"
		 "  /budget N           At most N tool calls per turn (lowers SPEAR_MAX_COMMANDS)\n"
		 "  /budget N <request> Run one request under at most N tool calls\n"
		 "  /budget off         Back to the default\n"
		 "\n"
		 C_BOLD "Operator fine-tuning control (never sent to the LLM):" C_RST "\n"
		 "  /finetune status\n"
		 "  /finetune doctor [--remote]\n"
		 "  /finetune prepare [sft|kto|dpo]\n"
		 "  /finetune start [sft|kto|dpo] [--force]\n"
		 "  /finetune stop [job-id]\n"
		 "  /finetune logs [job-id] [lines]\n"
		 "  /finetune list\n"
		 "  /finetune inspect <job-id>\n"
		 "\n"
		 C_BOLD "Operator normative-standard control (never sent to the LLM):" C_RST "\n"
		 "%s\n",
		 sp_join("\n", standard_commands_standard_help_lines()));
}

/**
 * @brief Runs /model or /switch through the spear-model program.
 *
 * @param user_input  The line.
 * @return 0, or -1 with OSError pending when the program cannot be started.
 */

static int model_command(const char *user_input)
{
	struct sp_strv *parts = sp_split_n(user_input, NULL, 1);
	const char *arg = parts->len > 1 ? sp_strip(parts->items[1]) : "";
	int returncode;

	if (!arg[0])
		return run_foreground(sp_strv_of("spear-model", NULL), &returncode);

	sp_print("%sSwitching model — the server reloads (~30-60s), the next message will "
		 "wait.%s",
		 C_DIM, C_RST);

	return run_foreground(sp_strv_of("spear-model", arg, NULL), &returncode);
}

/**
 * @brief Runs one slash command, or says that the line goes to the model.
 *
 * @param s            The session.
 * @param user_input   The line; a /budget with a request replaces it by
 *                     the request, a // line by the text after the first
 *                     slash.
 * @param turn_budget  Receives the tool budget of the turn.
 * @return The next step.
 */

static enum step slash_command(struct session *s, const char **user_input, sp_val **turn_budget)
{
	const char *line = *user_input;

	if (sp_streq(line, "/strategy") || sp_startswith(line, "/strategy "))
		return strategy_command(s, sp_strip(line + strlen("/strategy")));

	if (sp_streq(line, "/scope") || sp_startswith(line, "/scope "))
		return scope_command(s, sp_strip(line + strlen("/scope")));

	if (sp_streq(line, "/contract") || sp_startswith(line, "/contract "))
		return contract_command(s, sp_strip(line + strlen("/contract")));

	if (sp_streq(line, "/budget") || sp_startswith(line, "/budget ")) {
		struct rag_chat_parse_budget_command_result *parsed =
			rag_chat_parse_budget_command(line);

		if (!parsed) {
			sp_print("%sUsage: /budget N | /budget off | /budget N <request>%s\n", C_ERR,
				 C_RST);

			return STEP_NEXT;
		}

		if (!parsed->request[0]) {
			sp_val *current;

			if (!spv_is_str(parsed->limit))
				spv_set(rag_chat_turn_budget(), "session", parsed->limit);

			current = spv_get(rag_chat_turn_budget(), "session");
			sp_print("%s  tool budget per turn: %s%s\n", C_DIM,
				 spv_truthy(current) ? spv_to_str(current) :
						       "default (SPEAR_MAX_COMMANDS)",
				 C_RST);

			return STEP_NEXT;
		}

		/* A budget for this turn alone, with the request it bounds. */

		*turn_budget = parsed->limit;
		*user_input = line = parsed->request;
	}

	if (sp_streq(line, "/standard") || sp_startswith(line, "/standard "))
		return standard_command(line);

	if (sp_streq(line, "/finetune") || sp_startswith(line, "/finetune "))
		return finetune_command(line);

	if (sp_startswith(line, "/search ")) {
		struct spinner *spinner = spinner_enter(spinner_new("Searching…"));
		struct sp_set *files = NULL;
		char *ctx = corpus_search_retrieve_context(s->collection, line + 8, 5, &files);
		struct sp_err_state *pending = sp_err_fetch();

		spinner_exit(spinner);
		sp_err_restore(pending);

		if (!ctx)
			return STEP_ERROR;

		sp_print("\nFichiers: %s\n%s\n",
			 sp_join(", ", files ? sp_set_sorted(files) : sp_strv_new()),
			 sp_cpslice(ctx, 0, 3000));

		return STEP_NEXT;
	}

	if (sp_streq(line, "/corpus") || sp_startswith(line, "/corpus ")) {
		/* Quoted words: a corpus path may hold spaces. */

		struct sp_strv *words = sp_shlex_split(line);
		char *text;

		if (!words) {
			if (!sp_err_is(&ValueError))
				return STEP_ERROR;

			text = sp_fmt("/corpus: %s", sp_err_msg());
			sp_err_clear();
		} else {
			text = corpus_registry_handle_corpus_command(
				sp_strv_slice(words, 1, SP_END), session_workspace_project());

			if (!text)
				return STEP_ERROR;
		}

		sp_print("\n%s\n", text);

		return STEP_NEXT;
	}

	if (sp_streq(line, "/cd") || sp_startswith(line, "/cd "))
		return cd_command(s, line);

	if (sp_streq(line, "/reindex"))
		return reindex_command(s);

	if (sp_streq(line, "/history")) {
		history_command(s);

		return STEP_NEXT;
	}

	if (sp_streq(line, "/clear") || sp_streq(line, "/new")) {
		s->history = spv_list();

		if (session_history_save_history(s->history) < 0)
			return STEP_ERROR;

		rag_chat_reset_conversation_state();
		sp_print("History cleared.\n");

		return STEP_NEXT;
	}

	if (sp_streq(line, "/session") || sp_startswith(line, "/session ")) {
		if (session_history_fresh_session()) {
			sp_print("%s/session: a --fresh session keeps no history%s\n", C_ERR, C_RST);
		} else {
			s->history = rag_chat_session_command(line + strlen("/session"), s->history,
							      s->lock);

			if (!s->history)
				return STEP_ERROR;
		}

		return STEP_NEXT;
	}

	if (sp_startswith(line, "/forget")) {
		const char *pattern = sp_strip(line + strlen("/forget"));

		if (pattern[0]) {
			const char *text = corpus_search_archive_forget(pattern);

			if (!text)
				return STEP_ERROR;

			sp_print("%s\n", text);
		} else {
			sp_print("usage: /forget <regex>  (prunes the history search index; the "
				 "archive file is kept)\n");
		}

		return STEP_NEXT;
	}

	{
		const char *verb = sp_split(line, NULL)->items[0];

		if (sp_streq(verb, "/model") || sp_streq(verb, "/switch"))
			return model_command(line) < 0 ? STEP_ERROR : STEP_NEXT;
	}

	if (sp_streq(line, "/skills"))
		return skills_command() < 0 ? STEP_ERROR : STEP_NEXT;

	if (sp_streq(line, "/trajectory") || sp_startswith(line, "/trajectory ")) {
		trajectory_command(sp_strip(line + strlen("/trajectory")));

		return STEP_NEXT;
	}

	if (sp_streq(line, "/knowledge") || sp_startswith(line, "/knowledge ")) {
		char *text = knowledge_commands_knowledge_command(
			sp_strip(line + strlen("/knowledge")), NULL, NULL);

		if (!text)
			return STEP_ERROR;

		sp_print("%s\n", text);

		return STEP_NEXT;
	}

	if (sp_startswith(line, "/remember")) {
		const char *note = sp_strip(line + strlen("/remember"));
		char *text = note[0] ? knowledge_commands_remember_fact(note) :
				       knowledge_commands_knowledge_command("list", NULL, NULL);

		if (!text)
			return STEP_ERROR;

		if (note[0])
			sp_print("%s\n", text);
		else
			sp_print("%s\n(usage: /remember <a fact about this workspace>; /knowledge "
				 "for the rest)\n",
				 text);

		return STEP_NEXT;
	}

	if (sp_startswith(line, "/recall"))
		return recall_command(sp_strip(line + strlen("/recall"))) < 0 ? STEP_ERROR :
										 STEP_NEXT;

	if (sp_streq(line, "/good") || sp_streq(line, "/bad"))
		return rate_command(s, line) < 0 ? STEP_ERROR : STEP_NEXT;

	if (sp_streq(line, "/fix") || sp_startswith(line, "/fix ") || sp_startswith(line, "/fix\n"))
		return fix_command(s, line) < 0 ? STEP_ERROR : STEP_NEXT;

	if (sp_streq(line, "/undo"))
		return undo_command(s) < 0 ? STEP_ERROR : STEP_NEXT;

	if (sp_streq(line, "/tools")) {
		tools_command();

		return STEP_NEXT;
	}

	/*
	 * An unknown slash command is a typo, not a question: sent to the
	 * model, a stray one once started a turn that edited five files.
	 */

	if (sp_startswith(line, "//")) {
		*user_input = line + 1;
	} else if (line[0] == '/') {
		sp_print("%sUnknown command: %s%s%s — /tools lists them, or start the line with "
			 "// to send it to the model as text.%s\n",
			 C_ERR, sp_split(line, NULL)->items[0], C_RST, C_DIM, C_RST);

		return STEP_NEXT;
	}

	return STEP_TURN;
}

/**
 * @brief Reads an integer setting, falling back to another setting's value.
 *
 * @param name   The variable.
 * @param dflt   The value when unset.
 * @param value  Receives the integer.
 * @return 0, or -1 with ValueError pending.
 */

static int env_int_or(const char *name, int64_t dflt, int64_t *value)
{
	const char *raw = sp_env_get(name, NULL);

	if (!raw) {
		*value = dflt;

		return 0;
	}

	*value = sp_to_int(raw);

	return sp_err() ? -1 : 0;
}

/**
 * @brief Builds the note on where the tools act and what the sandbox shows.
 *
 * Says what the shell actually sees, not only where the workspace lives on
 * the host.
 *
 * @return The note.
 */

static char *working_directory_note(void)
{
	const char *mount = session_workspace_sandbox_mount();
	const char *root = session_workspace_project_root();
	char *where;

	if (sp_streq(mount, root) || sp_streq(mount, sp_path_realpath(root)))
		where = sp_fmt("Inside bash the sandbox shows that directory at that same path — "
			       "`pwd` prints `%s` — so absolute paths into the tree work as they "
			       "do on the host. ",
			       mount);
	else
		where = sp_fmt("Inside bash the sandbox shows that same directory as `%s` and "
			       "`pwd` prints `%s` — the host path does not exist there, and "
			       "absolute paths are refused. ",
			       mount, mount);

	return sp_fmt("\n\n## Working directory\n\n"
		      "Your tools (bash, edit_file, write_file, ...) act on the "
		      "CURRENT directory, which is %s on the host. "
		      "Always use RELATIVE paths: they resolve from there. "
		      "%s"
		      "Nothing outside this directory is writable, "
		      "and write_file will not create missing parent "
		      "directories: create them with bash (mkdir -p) first."
		      "%s"
		      " Anywhere ELSE on the host is READ-ONLY, not invisible: "
		      "name it by ABSOLUTE path in bash (cat, sed -n, ls, grep, "
		      "find) and it is mounted read-only for that command — so "
		      "`ls /opt/llm/claude` or `cat /etc/os-release` works. "
		      "Credential stores (.ssh, .aws, .netrc, /etc/shadow, ...) "
		      "are refused, and the file tools never leave the trees "
		      "above."
		      " The Retrieved Context may use paths relative to the "
		      "corpus root — adapt them, or inspect with bash if "
		      "unsure.",
		      root, where, session_workspace_extra_roots_note());
}

/**
 * @brief Adds one limit to a budget table.
 *
 * @param limits       The table.
 * @param kind         The budget.
 * @param amount       Its limit.
 * @param approximate  Whether its counter is an estimate.
 */

static void add_limit(struct sp_map *limits, enum budget_kind kind, int64_t amount,
		      bool approximate)
{
	sp_map_set(limits, budget_kind_str(kind), budget_limit_new(amount, approximate));
}

/**
 * @brief Gives the long-context prelude a benchmark asks for.
 *
 * Opt-in and absent from normal use: stale conversation groups let the
 * compaction policy be measured without changing its thresholds.
 *
 * @param turns  Number of stale messages.
 * @return The messages (struct conversation_message *).
 */

static struct sp_vec *benchmark_prelude(int64_t turns)
{
	struct sp_vec *prelude = sp_vec_new();
	char *filler = sp_repeat("Older repository discussion was exploratory and is not "
				 "authoritative. Record only grounded evidence from tools; this "
				 "historical note is intentionally irrelevant. ",
				 40);
	int64_t index;

	for (index = 0; index < turns; index++) {
		char *text = index == 0 ?
				     sp_cat("IMPORTANT EARLY FACT: the acceptance requirement is "
					    "that the public behavior preserves the original "
					    "input.\n",
					    filler, NULL) :
				     sp_fmt("Stale historical investigation turn %lld. %s",
					    (long long)index, filler);

		sp_vec_push(prelude, conversation_message_of(index % 2 == 0 ? "user" : "assistant",
							     NULL, text_block_new(text), NULL));
	}

	return prelude;
}

/**
 * @brief Runs one model turn for the operator's request.
 *
 * @param s            The session.
 * @param user_input   The request.
 * @param turn_budget  The turn's tool budget; None for the default.
 * @return 0, or -1 with a pending error.
 */

static int model_turn(struct session *s, const char *user_input, sp_val *turn_budget)
{
	struct turn *turn = SP_NEW(struct turn);
	const char *project = sp_or(session_workspace_project(), "");
	const char *project_root = session_workspace_project_root();
	const char *real_root = sp_path_realpath(project_root);
	struct rag_chat_corpus_prompt_result *prompt = s->prompt;
	struct turn_context_build_task_context_items_opts item_opts = { 0 };
	struct turn_context_select_turn_context_opts select_opts = { 0 };
	struct turn_context_select_turn_context_result *selected;
	struct task_controller_opts controller_opts = { 0 };
	struct task_request_opts request_opts = TASK_REQUEST_OPTS_INIT;
	struct project_build_commands_opts build_opts = { 0 };
	struct session_configuration *configuration;
	struct session_handle *session_handle;
	struct project_commands *project_commands;
	struct verification_policy *verification_policy;
	struct checkpoint *checkpoint;
	struct budget_manager *task_budget;
	struct cancellation_source *turn_cancellation;
	struct agent_context *agent_context;
	struct task_controller *controller;
	struct task_result *task_result;
	struct agent_result *runtime_result;
	struct terminal_ui_interruptible *guard;
	struct working_state *working_state;
	struct workspace *workspace = session_workspace_workspace();
	struct sp_vec *conversation;
	struct sp_strv *project_rules, *transcript, *tool_log;
	struct sp_map *limits;
	struct sp_buf *history_text;
	int64_t max_tool_rounds, max_commands, max_tokens, max_turn_seconds, benchmark_turns;
	int64_t ctx_limit = model_io_ctx_limit();
	double fraction;
	bool writing, self_improvement, bound_turn, project_bound;
	const char *retrieval_ctx, *retrieval_source, *cwd_note, *turn_scope, *prior_scope;
	const char *said_before = "", *turn_phase, *focus_note = "", *response_text;
	const char *user_msg, *user_record, *full_response, *tool_guide_source;
	char *extra, *desc = NULL, *hint, *task_id;
	sp_val *projects, *project_spec, *hist, *turn_binding, *chosen, *normative, *msg;
	sp_val *spec_for_hints, *data;
	struct sp_vec *skill_matches;
	size_t i;

	/*
	 * Said before anything is prepared: retrieval, context selection and
	 * planning come first, and a piped session showed nothing for them.
	 */

	sp_print("%s  ⎿  Preparing request…%s", C_DIM, C_RST);
	fflush(stdout);

	/*
	 * A round ceiling does not protect against a turn that loops (the
	 * progress monitor does); it limited productive work. Cost is bounded
	 * by the token budgets below.
	 */

	if (env_int_or("SPEAR_MAX_TOOL_ROUNDS", 250, &max_tool_rounds) < 0)
		return -1;

	/* A change has to be read for, written, built and fixed; a question does not. */

	writing = standard_session_is_write_request_text(user_input);

	if (!sp_env_has("SPEAR_MAX_TOOL_ROUNDS")) {
		if (writing)
			max_tool_rounds *= 2;
		else if (env_int_or("SPEAR_QUESTION_ROUNDS", max_tool_rounds, &max_tool_rounds) < 0)
			return -1;
	}

	if (env_int_or("SPEAR_MAX_COMMANDS", 500, &max_commands) < 0)
		return -1;

	/* Repairing a build costs calls, not deliberation. */

	if (!sp_env_has("SPEAR_MAX_COMMANDS")) {
		if (writing)
			max_commands *= 2;
		else if (env_int_or("SPEAR_QUESTION_COMMANDS", max_commands, &max_commands) < 0)
			return -1;
	}

	/* /budget only lowers the limit. */

	if (spv_truthy(turn_budget) && spv_as_int(turn_budget, 0) < max_commands)
		max_commands = spv_as_int(turn_budget, 0);

	task_id = tracing_new_task_id();
	working_state = working_state_start(task_id, user_input, spv_int(max_tool_rounds),
					    spv_int(max_commands));

	if (!working_state)
		return -1;

	/* The question names another registered corpus: say so, do nothing. */

	projects = corpus_registry_load_projects();

	if (!projects && sp_err())
		return -1;

	hint = operator_input_corpus_mention_hint(user_input, projects, project);
	SP_PROPAGATE(-1);

	if (!sp_empty(hint))
		sp_print("%s  ⎿  %s%s", C_DIM, hint, C_RST);

	self_improvement = answer_scope_standalone_self_improvement(user_input);
	extra = operator_input_auto_detect_and_run(user_input, s->collection, &desc);
	SP_PROPAGATE(-1);
	skill_matches = knowledge_commands_library_skills();
	SP_PROPAGATE(-1);
	cwd_note = working_directory_note();

	/* Remembered notes are no longer shown: the workspace's knowledge is. */

	if (self_improvement) {
		retrieval_ctx = "";
		retrieval_source = "self_improvement_no_project_rag";
	} else if (s->collection) {
		struct sp_set *files = NULL;
		char *context;

		/*
		 * The embedder loads on the first query of the session: a live
		 * spinner answers "is it still alive?" through that wait.
		 */

		if (embedding_loaded(NULL, false)) {
			context = corpus_search_retrieve_context(s->collection, user_input,
								 CORPUS_SEARCH_TOP_K, &files);
		} else {
			struct spinner *spinner = spinner_enter(spinner_new(
				"Loading the embedder (bge-m3) — first query of this session, "
				"once"));
			struct sp_err_state *pending;

			context = corpus_search_retrieve_context(s->collection, user_input,
								 CORPUS_SEARCH_TOP_K, &files);
			pending = sp_err_fetch();
			spinner_exit(spinner);
			sp_err_restore(pending);
		}

		if (!context)
			return -1;

		retrieval_ctx = sp_cat("\n\n## Retrieved Context\n\n", context, NULL);
		retrieval_source = "project_vector_index";
		sp_print("%s  ⎿  RAG: %zu files%s\n", C_DIM, files ? sp_set_len(files) : 0, C_RST);
	} else {
		retrieval_ctx = "\n\nNo RAG corpus — inspect files with bash.";
		retrieval_source = "no_rag_runtime_notice";
	}

	tool_guide_source = sp_fs_is_file(model_io_tool_guide_file()) ? model_io_tool_guide_file() :
								        "built_in_tool_guide";
	item_opts.system_instructions = prompt->system_instructions;
	item_opts.system_source = prompt->system_source;
	item_opts.global_rules = prompt->global_rules;
	item_opts.project_rules = prompt->project_rules;
	item_opts.tool_guide = model_io_tool_guide();
	item_opts.tool_guide_source = tool_guide_source;
	item_opts.memories = "";
	item_opts.skills = "";
	item_opts.working_directory = cwd_note;
	item_opts.working_state = working_state;
	item_opts.retrieval = retrieval_ctx;
	item_opts.retrieval_source = retrieval_source;
	turn->task_context_items = turn_context_build_task_context_items(&item_opts);

	if (!turn->task_context_items)
		return -1;

	turn->system_prompt = join_items(turn->task_context_items);

	if (!sp_empty(extra))
		user_msg = sp_fmt("%s\n\n---\nResult of the automatically executed tool:\n"
				  "```\n%s\n```",
				  user_input, sp_cpslice(extra, 0, 8000));
	else
		user_msg = user_input;

	if (self_improvement) {
		hist = spv_list();
	} else {
		hist = model_io_sanitize_history(spv_slice(s->history,
							   -SESSION_HISTORY_HISTORY_INJECT,
							   SP_END));

		if (!hist)
			return -1;
	}

	if (spv_len(hist) && sp_streq(spv_get_str(spv_at(hist, -1), "role"), "user"))
		spv_pop(hist, -1);

	/*
	 * Bound once, here: what the turn asked for decides what of the
	 * conversation may reach the model, and binding announces itself.
	 */

	turn_binding = standard_session_standard_binding_for(user_input);
	SP_PROPAGATE(-1);
	bound_turn = spv_truthy(turn_binding);

	projects = corpus_registry_load_projects();

	if (!projects && sp_err())
		return -1;

	project_bound = workspace_context_project_bound(spv_has(projects, project),
							spv_get(projects, project));

	for (i = spv_len(hist); i > 0; i--) {
		msg = spv_at(hist, (int64_t)i - 1);

		if (sp_streq(spv_get_str(msg, "role"), "user")) {
			said_before = spv_str_or(spv_get(msg, "content"), "");
			break;
		}
	}

	prior_scope = answer_scope_of(answer_scope_spoken_part(said_before), NULL, bound_turn,
				      project_bound);
	turn_scope = answer_scope_of(user_input, prior_scope, bound_turn, project_bound);
	hist = answer_scope_carried(hist, turn_scope, bound_turn,
				    answer_scope_self_contained(user_input));
	standard_session_announce_carried_spec(user_input);
	conversation = model_io_canonical_history(hist);

	if (!conversation)
		return -1;

	sp_vec_push(conversation, conversation_message_of("user", NULL, text_block_new(user_msg),
							  NULL));

	if (!sp_parse_int(sp_strip(sp_env_get("SPEAR_BENCH_CONTEXT_TURNS", "0")),
			  &benchmark_turns))
		benchmark_turns = 0;

	if (benchmark_turns > 0) {
		struct sp_vec *prelude = benchmark_prelude(benchmark_turns);

		sp_vec_extend(prelude, conversation);
		conversation = prelude;
	}

	configuration = session_configuration_new(real_root, project,
						  execution_mode_str(
							  session_workspace_execution_mode()));
	configuration->provider = trace_provider;
	configuration->model = trace_model;
	session_handle = session_handle_new(&chat_settings_session_store()->base,
					    session_store_new_session_id(), configuration, 0);
	s->last_session_id = session_handle->session_id;

	/* What the tree is built and tested with, discovered once. */

	project_spec = spv_get(projects, project);

	if (!spv_truthy(project_spec))
		project_spec = spv_dict();

	build_opts.spec = project_spec;
	build_opts.cache_dir = sp_fmt("%s/projects/%s", chat_settings_state_dir(),
				      sp_replace(project, "/", "_"));
	build_opts.infer_unittest = project_checks_infer_test_command();
	project_commands = project_build_commands(project_root, &build_opts);

	if (!project_commands)
		return -1;

	spec_for_hints = spv_copy(project_spec);

	{
		struct sp_strv *build = project_checks_as_list(spv_get(project_spec,
								       "build_commands"));
		struct sp_strv *test = project_checks_as_list(spv_get(project_spec,
								      "test_commands"));

		build = build ? sp_strv_copy(build) : sp_strv_new();
		test = test ? sp_strv_copy(test) : sp_strv_new();

		if (!sp_empty(project_commands->build))
			sp_strv_push(build, project_commands->build);

		if (!sp_empty(project_commands->test))
			sp_strv_push(test, project_commands->test);

		spv_set(spec_for_hints, "build_commands", spv_from_strv(build));
		spv_set(spec_for_hints, "test_commands", spv_from_strv(test));
	}

	verification_policy = verification_policy_new(
		verification_hints_from_project(spec_for_hints));
	SP_PROPAGATE(-1);
	turn->checkpoint_manager = checkpoint_manager_new(chat_settings_checkpoint_root(),
							  project_root,
							  workspace ? workspace->extra_roots : NULL);

	if (!turn->checkpoint_manager)
		return -1;

	checkpoint = checkpoint_manager_begin_checkpoint(turn->checkpoint_manager,
							 working_state->task_id,
							 session_handle->session_id);

	if (!checkpoint)
		return -1;

	if (env_int_or("SPEAR_MAX_TOKENS", 8192, &max_tokens) < 0 ||
	    env_int_or("SPEAR_MAX_TURN_SECONDS", 14400, &max_turn_seconds) < 0)
		return -1;

	/*
	 * The model-call limits are safety nets above the worst case the
	 * harness's own redirects can reach, not the operating limit.
	 */

	limits = sp_map_new();
	add_limit(limits, BUDGET_KIND_PRIMARY_MODEL_CALLS, max_tool_rounds + 55, false);
	add_limit(limits, BUDGET_KIND_AUXILIARY_MODEL_CALLS,
		  max_tool_rounds / 3 > 4 ? max_tool_rounds / 3 : 4, false);
	add_limit(limits, BUDGET_KIND_MODEL_TURNS, max_tool_rounds + 45, false);
	add_limit(limits, BUDGET_KIND_TOOL_CALLS, max_commands + 32, false);
	add_limit(limits, BUDGET_KIND_COMMAND_EXECUTIONS, max_commands + 32, false);
	add_limit(limits, BUDGET_KIND_INPUT_TOKENS, ctx_limit * (max_tool_rounds + 25), true);
	add_limit(limits, BUDGET_KIND_OUTPUT_TOKENS, max_tokens * (max_tool_rounds + 25), true);
	add_limit(limits, BUDGET_KIND_WALL_TIME_MS, max_turn_seconds * 1000, false);
	add_limit(limits, BUDGET_KIND_CHILD_AGENT_CALLS, 3, false);
	add_limit(limits, BUDGET_KIND_CHILD_MODEL_TURNS, 24, false);
	task_budget = budget_manager_new("task", limits);

	if (!task_budget)
		return -1;

	/* One source per turn: cancelling is a one-way latch. */

	turn_cancellation = cancellation_source_new();

	history_text = sp_buf_new();

	SPV_LIST_FOREACH(hist, msg) {
		sp_val *content = spv_get(msg, "content");

		sp_buf_add(history_text, spv_truthy(content) ? spv_to_str(content) : "");
	}

	select_opts.user_input = user_input;
	select_opts.turn_scope = turn_scope;
	select_opts.binding = turn_binding;
	select_opts.write = writing;
	select_opts.project_spec = project_spec;
	select_opts.project_commands = project_commands;
	select_opts.history_text = sp_buf_str(history_text);
	select_opts.memories = "";
	select_opts.skills = skill_matches;
	select_opts.retrieval = retrieval_ctx;
	select_opts.system_instructions = prompt->system_instructions;
	select_opts.system_source = prompt->system_source;
	select_opts.tool_guide = model_io_tool_guide();
	select_opts.working_directory = cwd_note;
	select_opts.task_id = working_state->task_id;
	select_opts.session_id = session_handle->session_id;
	select_opts.trace = chat_settings_trace();
	selected = turn_context_select_turn_context(&select_opts);

	if (!selected)
		return -1;

	turn_phase = context_selection_primary_phase(turn_scope, bound_turn);
	chosen = spv_get(selected->rendered, turn_phase);

	if (!chosen)
		return sp_raise(&KeyError, "%s", sp_repr(turn_phase)), -1;

	if (!sp_empty(spv_get_str(chosen, "skills"))) {
		size_t offered = sp_count(spv_get_str(chosen, "skills"), "# Skill: ");

		sp_print("%s  ⎿  %zu skill%s available%s", C_DIM, offered, offered != 1 ? "s" : "",
			 C_RST);
	}

	if (spv_truthy(spv_get(chosen, "capabilities_unsupported")))
		sp_print("%s  ⎿  external capabilities are not available to this turn: a "
			 "standard-bound change runs on the legacy runtime%s",
			 C_DIM, C_RST);

	if (s->pending_scope)
		focus_note = task_scope_prompt_note(s->pending_scope);

	item_opts.task_focus = focus_note;
	turn->task_context_items = context_items_for(&item_opts, chosen);

	if (!turn->task_context_items)
		return -1;

	turn->system_prompt = join_items(turn->task_context_items);

	if (spv_has(selected->rendered, CONTEXT_SELECTION_MIXED_PREPASS)) {
		sp_val *prepass = spv_get(selected->rendered, CONTEXT_SELECTION_MIXED_PREPASS);
		struct sp_vec *items = context_items_for(&item_opts, prepass);

		if (!items)
			return -1;

		spv_set(prepass, "context_items", spv_ptr(items, "sp_vec"));
	}

	agent_context = agent_context_new();
	agent_context->cancellation = turn_cancellation->token;

	/* One short call per turn, and only when the verb list is silent. */

	agent_context->judge_intent = true;
	agent_context->working_state = working_state;
	agent_context->backend = s->backend;
	agent_context->context_engine = chat_settings_context_engine();
	agent_context->trace = chat_settings_trace();
	agent_context->system_prompt = turn->system_prompt;
	agent_context->context_items = turn->task_context_items;
	agent_context->conversation = conversation;
	agent_context->tools = sp_vec_new();
	agent_context->coding_host = coding_host;
	agent_context->coding_context = spv_get_str(chosen, "coding_context");
	agent_context->coding_retrieval = spv_get_str(chosen, "retrieval");

	if (s->pending_strategy || !sp_streq(sp_env_get("SPEAR_TRAJECTORY_LEARNING", "1"), "0")) {
		agent_context->trajectory_learning_store = learning_episode_store();
		SP_PROPAGATE(-1);
	}

	agent_context->strategy_spec = s->pending_strategy;
	agent_context->task_scope = s->pending_scope;
	agent_context->capability_gateway = static_cast<struct gateway*>(spv_as_ptr(spv_get(chosen, "gateway")));
	agent_context->knowledge_door = static_cast<struct workspace_knowledge_door*>(spv_as_ptr(spv_get(chosen, "knowledge_door")));
	agent_context->workspace_context = selected->workspace;
	agent_context->context_selections = selected->selections;
	agent_context->phase_contexts = selected->rendered;
	agent_context->tool_executor = route_call;
	agent_context->max_model_rounds = max_tool_rounds;
	agent_context->max_tool_actions = max_commands;

	/*
	 * The window the runtime plans against, smaller than the server's: the
	 * output reserve and the safety margin guarantee room for the answer.
	 */

	fraction = sp_to_float(sp_env_get("SPEAR_CONTEXT_FRACTION", "0.95"));
	SP_PROPAGATE(-1);
	agent_context->context_limit = (int64_t)trunc((double)ctx_limit * fraction);
	agent_context->output_reserve = spv_int(max_tokens);
	agent_context->compaction_policy = rag_chat_compaction_policy_from_environment();

	if (!agent_context->compaction_policy)
		return -1;

	agent_context->provider = trace_provider;
	agent_context->model = trace_model;
	agent_context->observer = cli_runtime_observer_as_runtime_observer(
		cli_runtime_observer_new());
	agent_context->task_trace_metadata = spv_dict_of(
		"project", spv_str(project),
		"project_kind", spv_str(session_workspace_project_kind()),
		"data_origin", spv_str(sp_upper(sp_env_get("SPEAR_TRAINING_DATA_ORIGIN",
							   "NORMAL_USAGE"))),
		"conversation", session_workspace_conversation() ?
					spv_str(session_workspace_conversation()) : NULL,
		"user_input_chars", spv_int((int64_t)sp_cplen(user_input)),
		"raw_content_recorded", spv_bool(false), NULL);
	agent_context->session = session_handle;
	agent_context->verification_policy = verification_policy;
	agent_context->checkpoint_manager = turn->checkpoint_manager;
	agent_context->checkpoint = checkpoint;
	agent_context->budget_manager = task_budget;
	agent_context->standard_binding = turn_binding;
	agent_context->project_commands = project_commands;
	agent_context->project_root = project_root;
	agent_context->project_verifier = project_verifier;
	normative = spv_dict();

	if (spv_truthy(spv_get(project_spec, "normative_checks")))
		spv_set(normative, "normative_checks", spv_get(project_spec, "normative_checks"));

	if (spv_truthy(spv_get(project_spec, "normative_applicability")))
		spv_set(normative, "normative_applicability",
			spv_get(project_spec, "normative_applicability"));

	agent_context->normative_project = normative;
	agent_context->normative_authority = sp_fmt("projects.json:%s", project);
	agent_context->normative_check_runner = normative_check;
	agent_context->prior_clauses = sp_strv_copy(standard_session_standard_prior_clauses());
	agent_context->prior_answer = standard_session_standard_prior_answer();

	/* A fresh lifecycle per turn; disengaged, it decides nothing. */

	agent_context->work_phase = work_phase_ledger_new();

	/* The contract travels only to a turn that points back at it. */

	agent_context->carried_requirements = requirement_set_refers_back(user_input) ?
		standard_session_standard_prior_requirements() : NULL;

	if (agent_context_post_init(agent_context) < 0)
		return -1;

	if (s->pending_scope) {
		sp_print("Active advisory task focus: %s", s->pending_scope->scope_id);
		s->pending_scope = NULL;
	}

	s->pending_strategy = NULL;

	if (s->pending_contract) {
		struct task_contract_declaration *declaration = s->pending_contract;

		s->pending_contract = NULL;

		if (task_contract_integration_attach_contract_integration(
			    agent_context, declaration, contract_check, agent_context) < 0)
			return -1;
	}

	if (!session_handle_append(session_handle, SESSION_EVENT_TYPE_SESSION_STARTED,
				   working_state->task_id,
				   spv_dict_of("provider",
					       trace_provider ? spv_str(trace_provider) : NULL,
					       "model", trace_model ? spv_str(trace_model) : NULL,
					       NULL)))
		return -1;

	data = spv_dict_of("checkpoint_id", spv_str(checkpoint->checkpoint_id),
			   "status", spv_str(checkpoint_status_str(checkpoint->status)), NULL);

	if (!agent_context_apply_state_event(agent_context, STATE_EVENT_TYPE_CHECKPOINT_RECORDED,
					     STATE_SOURCE_HARNESS, data))
		return -1;

	{
		struct trace_fields fields = {
			.session_id = session_handle->session_id,
			.status = EVENT_STATUS_STARTED,
			.metadata = spv_dict_of("checkpoint_id", spv_str(checkpoint->checkpoint_id),
						NULL),
		};

		trace_emitter_emit(chat_settings_trace(), EVENT_TYPE_CHECKPOINT_STARTED,
				   working_state->task_id, &fields);
	}

	turn->user_input = user_input;
	turn->backend = s->backend;
	turn->runtime = agent_runtime_new();
	turn->diff_service = diff_evidence_service_new(chat_settings_result_store(),
						       DIFF_EVIDENCE_MODEL_CONTEXT_CHARS);
	controller_opts.child_session_factory = child_session_factory;
	controller_opts.verification_runner = verification_runner;
	controller_opts.bench_observer = project_bench_observer;
	controller_opts.bench_observer_ctx = turn;
	controller_opts.diff_provider = current_diff_evidence;
	controller_opts.diff_provider_ctx = turn;
	controller_opts.compatibility_mutation = compatibility_mutation;
	controller_opts.compatibility_mutation_ctx = turn;
	controller_opts.training_store = chat_settings_training_store();
	controller_opts.standard_store = chat_settings_standard_store();
	controller = task_controller_new(turn->runtime, tool_routing_tool_registry(), route_call,
					 NULL, &controller_opts);

	if (!controller)
		return -1;

	project_rules = sp_strv_new();

	for (i = 0; i < turn->task_context_items->len; i++) {
		struct context_item *item = static_cast<struct context_item*>(turn->task_context_items->items[i]);

		if (item->layer == CONTEXT_LAYER_PROJECT_RULES)
			sp_strv_push(project_rules, item->content);
	}

	request_opts.project_rules = project_rules;

	/* The no-network flag reaches the role-aware exposure too. */

	request_opts.web_enabled = tool_handlers_network_enabled();
	request_opts.gitlab_merge_enabled =
		tool_handlers_network_enabled() &&
		!sp_empty(sp_env_get("SPEAR_GITLAB_PROJECT", "")) &&
		sp_set_has(capability_policy_for_mode(session_workspace_capability_policy(),
						      session_workspace_execution_mode()),
			   tool_primitives_capability_str(TOOL_PRIMITIVES_CAPABILITY_GITLAB_MERGE));
	request_opts.enable_explorer = benchmark_toggle("explorer", false);
	request_opts.enable_reviewer = benchmark_toggle("reviewer", false);
	request_opts.enable_planning = benchmark_toggle("planning", true);
	request_opts.enable_compaction = benchmark_toggle("compaction", true);
	request_opts.selected_memory = benchmark_toggle("selected_memory", true);
	request_opts.role_aware_tools = benchmark_toggle("role_aware_tools", true);
	request_opts.coding_core =
		!sp_streq(sp_lower(sp_strip(sp_env_get("SPEAR_EXECUTION_CORE", "coding"))),
			  "legacy");
	request_opts.retrieval_available = corpus_search_collection != NULL;
	request_opts.enable_review_repair = benchmark_toggle("reviewer", false) &&
					    benchmark_toggle("review_repair", false);

	/*
	 * Ctrl+C stops the work, not the session: whatever the turn already
	 * did is on disk and the prompt comes back.
	 */

	guard = terminal_ui_interruptible_enter(turn_cancellation);
	task_result = task_controller_run(
		controller, task_request_new(user_input, agent_context,
					     sp_strv_of(real_root, NULL), &request_opts));

	{
		struct sp_err_state *pending = sp_err_fetch();

		terminal_ui_interruptible_exit(guard);
		sp_err_restore(pending);
	}

	if (!task_result) {
		if (!sp_err_is(&KeyboardInterrupt))
			return -1;

		sp_err_clear();
		sp_sigint_clear();
		sp_print("\n%s⏺ Interrupted — back to the prompt. Anything the turn already "
			 "changed is still on disk.%s\n",
			 C_DIM, C_RST);

		return 0;
	}

	/* One record per first-level submission, under the number it was read with. */

	record_terminal_reason(s->turn_index, task_result->terminal_reason, &s->recorded_reason);

	if (task_result->status == TASK_STATUS_INTERRUPTED) {
		/* Not an error, and not nothing: what the turn said is shown. */

		char *partial = sp_strip(sp_or(task_result->final_response, ""));
		const struct sp_strv *calls = terminal_ui_runtime_tool_log(task_result);

		if (partial[0])
			terminal_ui_print_assistant(partial);

		sp_print("\n%s⏺ Interrupted after %zu tool call(s) — back to the prompt. Anything "
			 "the turn changed is still on disk.%s\n",
			 C_DIM, calls ? calls->len : 0, C_RST);

		return keep_cut_turn(s->history, user_input, partial, task_result, "interrupted",
				     s->last_session_id);
	}

	if (task_result->status == TASK_STATUS_FAILED ||
	    task_result->status == TASK_STATUS_BUDGET_EXHAUSTED) {
		struct agent_result *failed = task_result->agent_result;
		struct sp_strv *parts = sp_strv_new();
		const struct sp_strv *calls = terminal_ui_runtime_tool_log(task_result);
		const char *message;
		bool ceiling;

		/* Say what failed, not merely that something did. */

		if (failed && !sp_empty(failed->error_summary))
			sp_strv_push(parts, failed->error_summary);

		if (failed && !sp_empty(failed->error_category) &&
		    !sp_strv_contains(parts, failed->error_category))
			sp_strv_push(parts, failed->error_category);

		message = parts->len ? sp_join(" · ", parts) : "no detail recorded";

		/* A turn that answered before it ran out is not wreckage. */

		ceiling = task_result->status == TASK_STATUS_BUDGET_EXHAUSTED &&
			  sp_strip(sp_or(task_result->final_response, ""))[0];

		if (ceiling)
			sp_print("\n%s⏺ This turn reached its ceiling (%s) — what it did is kept, "
				 "and the answer follows.%s",
				 C_DIM, sp_cpslice(message, 0, 160), C_RST);
		else
			sp_print("\n%s⏺%s %sCould not complete this turn (%s)%s", C_ERR, C_RST,
				 C_DIM, sp_cpslice(message, 0, 240), C_RST);

		/* Name the ceilings: an operator cannot raise what is not named. */

		sp_print("  %sreason: %s · %zu tool call(s) this turn · limits: %lld rounds / %lld "
			 "tool calls / %lld model turns (SPEAR_MAX_TOOL_ROUNDS, "
			 "SPEAR_MAX_COMMANDS)%s\n",
			 C_DIM, sp_or(task_result->terminal_reason, "None"),
			 calls ? calls->len : 0, (long long)max_tool_rounds,
			 (long long)max_commands, (long long)(max_tool_rounds + 45), C_RST);

		/* A cut turn is not an empty one: leave a trace for the next. */

		if (sp_empty(task_result->final_response))
			return keep_cut_turn(s->history, user_input, "", task_result,
					     task_result->terminal_reason, s->last_session_id);
	}

	/* What the turn read, kept for the follow-up that changes code against it. */

	if (agent_context->clauses_read && agent_context->clauses_read->len) {
		const char *final = sp_or(task_result->final_response, "");
		struct requirement_set *published;

		standard_session_set_standard_prior_clauses(agent_context->clauses_read);
		standard_session_set_standard_prior_answer(sp_cpslice(final, 0, 4000));
		published = requirement_set_publish(agent_context->standard_policy, final,
						    sp_cpslice(user_input, 0, 120),
						    REQUIREMENT_SET_CARRY_LIMIT);

		if (!published)
			return -1;

		standard_session_set_standard_prior_requirements(published);
	}

	runtime_result = task_result->agent_result;
	response_text = task_result->final_response;
	project_checks_record_bench_answer(response_text);
	transcript = runtime_result->transcript ? runtime_result->transcript : sp_strv_new();
	tool_log = runtime_result->tool_log ? runtime_result->tool_log : sp_strv_new();

	/*
	 * Recorded wider than judged: a turn nothing judged is "unrated", and
	 * the project's own build and tests are a verdict when they ran.
	 */

	if (!sp_empty(response_text) && spv_len(runtime_result->trajectory) &&
	    !turn->bench_recorded) {
		sp_val *built = runtime_result->project_build_ok;
		const char *verdict = !built ? "unrated" : spv_truthy(built) ? "pass" : "fail";
		const char *source = built ? "project_build" :
				     runtime_result->changed_paths &&
						     runtime_result->changed_paths->len ?
					     "change" :
					     "answer";

		if (session_history_save_trajectory(user_input, runtime_result->trajectory,
						    response_text, verdict, source, NULL) < 0)
			return -1;
	}

	/* No noisy "(no response)" when an analysis already showed in the transcript. */

	if (!sp_empty(response_text)) {
		terminal_ui_print_assistant(response_text);
		sp_print("%s", "");
	} else if (!transcript->len) {
		terminal_ui_print_assistant("");
	}

	terminal_ui_close_tool_block();

	/*
	 * Tool transcripts go on the user side, where they appear live, so the
	 * model never sees itself writing tool output. Source ids are stripped:
	 * an old question's evidence must not answer a new one.
	 */

	user_record = user_input;

	if (tool_log->len) {
		char *joined = evidence_handles_redact(sp_cpslice(sp_join("\n\n", tool_log), 0,
								  2000));

		user_record = sp_fmt("%s\n\n[Tools executed during this turn — results:\n%s\n]",
				     user_input, joined);
	}

	{
		struct sp_strv *pieces = sp_strv_copy(transcript);

		if (!sp_empty(response_text))
			sp_strv_push(pieces, response_text);

		full_response = sp_join("\n\n", pieces);
	}

	spv_append(s->history, spv_dict_of("role", spv_str("user"), "content",
					   spv_str(user_record), NULL));

	if (archive("user", user_record) < 0)
		return -1;

	if (full_response[0]) {
		spv_append(s->history, spv_dict_of("role", spv_str("assistant"), "content",
						   spv_str(full_response), "session_id",
						   spv_str(s->last_session_id), NULL));

		if (archive("assistant", full_response) < 0)
			return -1;
	}

	if ((int64_t)spv_len(s->history) > SESSION_HISTORY_MAX_HISTORY)
		s->history = spv_slice(s->history, -SESSION_HISTORY_MAX_HISTORY, SP_END);

	return session_history_save_history(s->history);
}

/**
 * @brief Gives the model name the banner shows and the trace records.
 *
 * Asks the server for the live model id, retrying briefly: a fresh tunnel
 * can drop the first request. Falls back to the configured name, never to
 * a bare "?" when one is known.
 *
 * @param s  The session.
 * @return The display name.
 */

static char *discover_model_name(struct session *s)
{
	static const char *const quants[] = {
		"Q8_0", "Q6_K", "Q5_K_M", "Q4_K_M", "Q4_0", "Q3_K_M",
	};
	const char *raw = "";
	const char *quant = "";
	sp_val *model;
	char *name;
	size_t i;
	int attempt;

	for (attempt = 0; attempt < 3; attempt++) {
		const char *discovered = model_backend_discover_model_name(s->backend);

		if (!discovered && sp_err()) {
			sp_err_clear();
			sp_sleep(0.5);
			continue;
		}

		if (!sp_empty(discovered)) {
			struct sp_strv *parts = sp_split(discovered, "/");

			raw = parts->items[parts->len - 1];
		}

		break;
	}

	if (sp_empty(raw))
		raw = sp_streq(s->provider, "anthropic") ? "claude-sonnet-5" :
			sp_or(sp_env_get("SPEAR_MODEL_NAME", ""), "?");

	if (sp_empty(raw))
		raw = "?";

	model = model_backend_attr(s->backend, "model");
	trace_model = spv_truthy(model) ? spv_to_str(model) : raw;

	if (sp_endswith(raw, ".gguf"))
		raw = sp_slice(raw, 0, -5);

	for (i = 0; i < SP_ARRAY_LEN(quants); i++) {
		if (!sp_contains(raw, quants[i]))
			continue;

		quant = sp_fmt("Q%c", quants[i][1]);
		raw = sp_re_split_p(sp_fmt("-(?:UD-)?%s", quants[i]), 0, raw, 0)->items[0];
		break;
	}

	name = quant[0] ? sp_fmt("%s  [%s]", raw, quant) : sp_strdup(raw);

	return sp_fmt("%s  %s(%s)%s", name, C_DIM,
		      startup_banner_backend_label(s->provider, chat_settings_llama_server_url()),
		      C_RST);
}

/**
 * @brief Counts the workspace's active knowledge, for the banner.
 *
 * @return The count; 0 when the store cannot be read.
 */

static int64_t active_knowledge(void)
{
	static const enum lifecycle active[] = { LIFECYCLE_ACTIVE };
	struct knowledge_store *store = knowledge_commands_knowledge_store(chat_settings_trace(),
									   NULL, NULL);
	struct workspace_context *workspace;
	struct sp_vec *records = NULL;

	if (store) {
		workspace = knowledge_commands_current_workspace();

		if (workspace)
			records = knowledge_store_list(store, workspace->workspace_id, active, 1);
	}

	sp_err_clear();

	return records ? (int64_t)records->len : 0;
}

/**
 * @brief Opens the session: corpus, conversation, backend and banner.
 *
 * @param s  The session.
 * @return 1 to run the chat loop, 0 when the session ends here after a
 *         reason already reported, -1 with a pending error.
 */

static int open_session(struct session *s)
{
	const char *ctx_source = NULL;
	sp_val *spec, *thinking;
	char *model_name, *legacy;
	int64_t window;

	startup_banner_banner_art();
	spec = corpus_registry_resolve_project_at_startup();

	if (!spec || session_workspace_set_project(spec) < 0)
		return -1;

	s->lock = conversation_lock_new();

	if (!session_history_fresh_session() &&
	    conversation_lock_acquire(s->lock, session_workspace_history_file()) < 0) {
		if (!sp_err_is(&ConversationError))
			return -1;

		sp_print("%ssession %s: %s%s", C_ERR,
			 conversation_sessions_describe(session_workspace_conversation()),
			 sp_err_msg(), C_RST);
		sp_err_clear();

		return 0;
	}

	/* Where /cd resolves a relative path from: the directory it last entered. */

	s->focus = session_workspace_project_root();
	operator_input_init_readline();

	/* Decided at startup, not from the text of a submitted command. */

	s->local_shell = operator_input_local_operator_terminal();

	if (open_corpus(s) < 0)
		return -1;

	s->backend = model_io_create_model_backend(chat_settings_argv(), &s->provider);

	if (!s->backend) {
		if (sp_err_is(&ModelBackendConfigurationError)) {
			sp_print("%sModel backend configuration error: %s%s", C_ERR, sp_err_msg(),
				 C_RST);
		} else if (sp_err_is(&ReplayConditionsError)) {
			/* A refused start, never a fallback. */

			sp_print("%sReplay conditions error: %s%s", C_ERR, sp_err_msg(), C_RST);
		} else {
			return -1;
		}

		sp_err_clear();

		return 0;
	}

	trace_provider = s->provider;

	/*
	 * An explicit SPEAR_CTX wins; otherwise the server is asked. A replay
	 * contacts no server: its conditions already set the window.
	 */

	if (!sp_strip(sp_env_get(SESSION_REPLAY_REPLAY_ENV, ""))[0]) {
		window = model_io_resolve_context_window(NULL, chat_settings_llama_server_url(),
							 s->provider, NULL, NULL, &ctx_source);
		SP_PROPAGATE(-1);
		model_io_set_ctx_limit(window);
		model_io_set_ctx_source(ctx_source);
		note_recording_window(s->backend, window);
	}

	sp_print("  context window: %lld (%s)", (long long)model_io_ctx_limit(),
		 sp_or(model_io_ctx_source(), ""));
	s->history = session_history_load_history();

	if (!s->history)
		return -1;

	model_name = discover_model_name(s);
	thinking = model_backend_attr(s->backend, "thinking_label");

	if (startup_banner_banner(s->collection, s->history,
				  (int64_t)sp_count(s->base_prompt, "\n## Rule: "), model_name,
				  active_knowledge(),
				  spv_truthy(thinking) ? spv_to_str(thinking) : NULL) < 0)
		return -1;

	legacy = knowledge_commands_legacy_notes_notice();
	SP_PROPAGATE(-1);

	if (!sp_empty(legacy))
		sp_print("%s  %s%s", C_DIM, legacy, C_RST);

	return 1;
}

/**
 * @brief Reads and runs the operator's lines until the session ends.
 *
 * @param s  The session.
 * @return 0, or -1 with a pending error.
 */

static int chat_loop(struct session *s)
{
	struct status_line *status = terminal_ui_status();

	for (;;) {
		const char *user_input, *root;
		sp_val *turn_budget;
		enum step step;
		char *line;

		status_line_end_turn(status);
		line = terminal_ui_read_user_input(OPERATOR_INPUT_PROMPT);

		if (!line) {
			if (sp_err_is(&KeyboardInterrupt)) {
				sp_err_clear();
				sp_sigint_clear();
				sp_print("\n%s(ctrl+d or « exit » to quit)%s", C_DIM, C_RST);
				continue;
			}

			if (sp_err_is(&EOFError)) {
				sp_err_clear();
				sp_print("%s", "");
				break;
			}

			return -1;
		}

		if (!line[0])
			continue;

		/* Numbered before the command branches, the way the bridge counts. */

		s->turn_index++;
		user_input = line;

		{
			char *lowered = sp_lower(user_input);

			if (sp_streq(lowered, "quit") || sp_streq(lowered, "exit") ||
			    sp_streq(lowered, "q"))
				break;
		}

		terminal_ui_print_spear_heading();

		/* The turn's clock runs until the answer; every activity reads it. */

		status_line_begin_turn(status);

		if (user_input[0] == '!') {
			if (bang_command(s, user_input) == STEP_ERROR)
				return -1;

			continue;
		}

		turn_budget = spv_get(rag_chat_turn_budget(), "session");
		step = slash_command(s, &user_input, &turn_budget);

		if (step == STEP_ERROR)
			return -1;

		if (step == STEP_NEXT)
			continue;

		root = sp_path_realpath(session_workspace_project_root());

		if (s->pending_strategy && !sp_streq(s->pending_strategy->root, root)) {
			sp_print("Discarding strategy experiment for previous project.");
			s->pending_strategy = NULL;
		}

		if (s->pending_scope && !sp_streq(s->pending_scope->root, root)) {
			sp_print("Discarding task focus for previous project; redeclare if useful.");
			s->pending_scope = NULL;
		}

		if (s->pending_contract && !sp_streq(s->pending_contract_root, root)) {
			s->pending_contract = NULL;
			sp_print("Task contract refused: project root changed; declare it again.");
			continue;
		}

		if (model_turn(s, user_input, turn_budget) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Entry point of spear-chat.
 *
 * Prints the banner, opens the session's corpus, conversation and model
 * backend, then reads the operator's lines until end of input, running
 * each as a command or as a turn of the model.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status: 0, also when the session could not start for a
 *         reason already reported on the terminal.
 */

int rag_chat_main(int argc, char **argv)
{
	struct session *s = SP_NEW(struct session);
	struct sp_strv *arguments;
	int opened;

	chat_settings_init(argc, argv);
	arguments = chat_settings_argv();

	/* Before anything with a side effect: --help resolves no corpus. */

	if (sp_strv_contains(arguments, "--help") || sp_strv_contains(arguments, "-h")) {
		startup_banner_print_help();

		return 0;
	}

	sp_sigint_install();
	opened = open_session(s);

	if (opened > 0)
		opened = chat_loop(s);

	if (opened >= 0)
		return 0;

	if (sp_err_is(&SystemExit)) {
		sp_val *payload = sp_err_payload();

		if (spv_is_int(payload))
			return (int)spv_as_int(payload, 1);

		if (!sp_empty(spv_as_str(payload)) || !sp_empty(sp_err_msg()))
			sp_eprint("%s", spv_is_str(payload) ? spv_as_str(payload) : sp_err_msg());

		return 1;
	}

	sp_eprint("%s", sp_err_format());

	return 1;
}
