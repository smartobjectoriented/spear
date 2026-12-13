/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Implementation turns, run by the agent core and recorded by SPEAR.
 */

#include <client/agent/integration/agent_core_turn.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>

#include <client/agent/host.h>
#include <client/agent/integration/agent_notes.h>
#include <client/agent/loop.h>
#include <client/agent/prompt.h>
#include <client/completion/agent_finalization.h>
#include <client/completion/verdict.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/agent_verification.h>
#include <client/evidence/verification.h>
#include <client/exploration/exploration_monitor.h>
#include <client/exploration/progress_monitor.h>
#include <client/exploration/progress_review.h>
#include <client/exploration/task_scope.h>
#include <client/harness/control_plane.h>
#include <client/harness/observation_ledger.h>
#include <client/harness/safeguards/mutation_boundary.h>
#include <client/harness/safeguards/refusal_breaker.h>
#include <client/harness/safeguards/repeat_breaker.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <client/learning/causal_review.h>
#include <client/learning/strategy_learning.h>
#include <client/learning/trajectory_learning.h>
#include <client/models/model_backend.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/failure_policy.h>
#include <client/state/session_replay.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/classification/answer_scope.h>
#include <client/task/task_contract_integration.h>
#include <client/task/working_state.h>
#include <client/training/training_data.h>

/**
 * @brief The most one model response may generate, reasoning included.
 *
 * Read once from SPEAR_RESPONSE_MAX_TOKENS, 49152 when unset. It stays below
 * the core's reservation; a response cut here ends as truncated, which the
 * core retries and reports.
 *
 * @return The cap in tokens.
 * @exception ValueError when the variable is not an integer; test with sp_err().
 */

int64_t agent_core_turn_response_max_tokens(void)
{
	static int64_t value;
	static bool loaded;
	int64_t parsed;

	if (loaded)
		return value;

	parsed = sp_to_int(sp_env_get("SPEAR_RESPONSE_MAX_TOKENS", "49152"));

	if (sp_err())
		return 0;

	value = parsed;
	loaded = true;

	return value;
}

/**
 * @brief The provider timings and throughput of one call.
 *
 * On a replayed call they describe the live call the recording captured, so
 * they enter a replayed span only under one name that says they were
 * recorded.
 *
 * @return The field names; not to be modified.
 */

const struct sp_set *agent_core_turn_provider_timing_fields(void)
{
	static struct sp_set *fields;

	if (!fields)
		fields = sp_set_of("ttft_ms", "prefill_ms", "generation_ms", "wall_ms", "started",
				   "ended", "prompt_tokens_per_s", "generation_tokens_per_s", NULL);

	return fields;
}

/**
 * @brief The metric fields the harness measures one call by.
 *
 * A recording's metrics may carry anything, so a replayed span takes only
 * these, and none of them is a prompt or a reasoning text.
 *
 * @return The field names; not to be modified.
 */

const struct sp_set *agent_core_turn_core_metric_fields(void)
{
	static struct sp_set *fields;
	const struct sp_strv *metrics;
	size_t i;

	if (fields)
		return fields;

	fields = sp_set_new();
	metrics = model_backend_call_metrics();

	for (i = 0; i < metrics->len; i++)
		sp_set_add(fields, metrics->items[i]);

	sp_set_update(fields, sp_set_of("started", "ended", "wall_ms", "finish_reason", "attempts",
					"cancelled", "timed_out", "error", "thinking",
					"reasoning_budget_reached", "unavailable", NULL));

	return fields;
}

/**
 * @brief The per-call cap one model call sends.
 *
 * The backend's own validated cap when it carries one -- a replay runs under
 * its recording's cap -- and the process-wide one otherwise.
 *
 * @param backend  Backend of the turn.
 * @return The cap; 0 with a pending error when the process-wide one cannot be read.
 */

static int64_t effective_cap(struct model_backend *backend)
{
	struct replay_backend *replay = replay_backend_cast(backend);
	sp_val *cap = replay ? replay_backend_response_cap(replay)
			     : model_backend_attr(backend, "response_cap");

	return spv_is_int(cap) ? spv_as_int(cap, 0) : AGENT_CORE_TURN_RESPONSE_MAX_TOKENS;
}

/**
 * @brief A metadata value as text, the way an absent or empty value reads as "".
 *
 * @param meta  Metadata dict.
 * @param key   Field to read.
 * @return The field's text, or "" when it is absent or falsy.
 */

static const char *meta_text(const sp_val *meta, const char *key)
{
	sp_val *value = spv_get(meta, key);

	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief Tells whether an effect is partial, unverified or failed.
 *
 * @param effect  Wire value of the effect.
 * @return true for those three.
 */

static bool unverified_effect(const char *effect)
{
	return sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_PARTIAL)) ||
	       sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_UNVERIFIED)) ||
	       sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_FAILED));
}

/**
 * @brief An agent-core call as the working state and the evidence record it.
 *
 * Reports what was observed, not what the tool claimed: a mutation whose
 * effect was partial, unverified or a recovery failure is not a success,
 * and the observed effect travels as the affected paths.
 *
 * @param record  The call as the core's host reported it.
 * @return The envelope.
 */

struct tool_result_envelope *agent_core_turn_core_envelope(const struct tool_record *record)
{
	struct tool_result_envelope *envelope = tool_result_envelope_new();
	sp_val *meta = record->metadata ? spv_copy(record->metadata) : spv_dict();
	const char *effect = meta_text(meta, "mutation_effect");
	bool failed = unverified_effect(effect) ||
		      spv_truthy(spv_get(meta, "mutation_recovery_failed"));
	bool observed = spv_truthy(spv_get(meta, "mutation_observed"));
	enum tool_result_status status;
	const char *text = record->result ? record->result : "";
	struct sp_strv *paths;

	if (record->refused)
		status = TOOL_RESULT_STATUS_DENIED;
	else if (record->timed_out)
		status = TOOL_RESULT_STATUS_TIMEOUT;
	else if (record->ok && !failed)
		status = TOOL_RESULT_STATUS_OK;
	else
		status = TOOL_RESULT_STATUS_FAILED;

	/*
	 * A NOOP names no path: nothing was observed to change, so nothing is
	 * counted as changed. An observed effect of a failed mutation keeps
	 * its path -- the tree moved, and recovery and the evidence must see it.
	 */

	if (sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_NOOP))) {
		paths = sp_strv_new();
	} else if (failed || observed) {
		paths = sp_strv_copy(record->changed_paths);

		if (!paths->len && spv_truthy(spv_get(meta, "mutation_path")))
			sp_strv_push(paths, spv_to_str(spv_get(meta, "mutation_path")));
	} else {
		paths = sp_strv_copy(record->changed_paths);
	}

	envelope->tool_call_id = record->call_id;
	envelope->action_id = tracing_new_action_id(record->name);
	envelope->tool_name = record->name;
	envelope->success = record->ok && !failed;
	envelope->status = status;
	envelope->text = text;
	envelope->model_content = text;
	envelope->category = sp_set_has(tool_registry_command_tools(), record->name) ? "command"
										     : "file";
	envelope->duration_seconds = 0.0;
	envelope->output_bytes = (int64_t)strlen(text);
	envelope->exit_code = record->exit_code;
	envelope->metadata = meta;
	envelope->mutation = paths->len > 0;
	envelope->affected_paths = paths;
	envelope->read_paths = sp_strv_copy(record->read_paths);
	envelope->error_category = status == TOOL_RESULT_STATUS_OK ? NULL
								   : tool_result_status_str(status);
	envelope->error_summary = status == TOOL_RESULT_STATUS_OK ? NULL : sp_cpslice(text, 0, 240);

	return envelope;
}

/**
 * @brief Whether one core record's observed effect changed a file.
 *
 * Read from the effect verdict the host ports attach, never from the tool's
 * own claim: a NOOP changed nothing, a failure with nothing observed changed
 * nothing, and a partial, unverified or recovery-failed mutation that was
 * seen to move the file did change it.
 *
 * @param item  The call.
 * @return true when a file was observed to change.
 */

static bool record_observed_change(const struct tool_record *item)
{
	const char *effect = meta_text(item->metadata, "mutation_effect");

	if (*effect) {
		if (sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_NOOP)))
			return false;

		if (sp_streq(effect, mutation_effect_str(MUTATION_EFFECT_CHANGED)))
			return !spv_truthy(spv_get(item->metadata, "mutation_recovery_failed"));

		return spv_truthy(spv_get(item->metadata, "mutation_observed"));
	}

	return item->changed_paths && item->changed_paths->len > 0;
}

/**
 * @brief The verdict of a mutation whose effect is not a verified completion.
 *
 * Empty for everything that is not a file mutation, for a NOOP, and for a
 * fully recorded CHANGED effect. Partial, unverified, failed and a checkpoint
 * that could not record an observed change all name themselves.
 *
 * @param item  The call.
 * @return The effect's name, "recovery_failed", or "".
 */

static const char *failed_effect(const struct tool_record *item)
{
	const char *effect = meta_text(item->metadata, "mutation_effect");

	if (unverified_effect(effect))
		return effect;

	if (spv_truthy(spv_get(item->metadata, "mutation_recovery_failed")))
		return "recovery_failed";

	return "";
}

/**
 * @brief Earlier turns as plain {"role", "content"} messages, and the request.
 *
 * @param conversation  The task's conversation, struct conversation_message *.
 * @param request       Receives the last user message, or "".
 * @return The earlier turns, a list of dicts.
 */

static sp_val *core_history(const struct sp_vec *conversation, const char **request)
{
	sp_val *turns = spv_list();
	size_t i, j;

	for (i = 0; conversation && i < conversation->len; i++) {
		struct conversation_message *message =
			SP_VEC_AT(struct conversation_message, conversation, i);
		struct sp_buf *text = sp_buf_new();
		char *content;

		for (j = 0; j < message->content->len; j++) {
			struct content_block *block =
				SP_VEC_AT(struct content_block, message->content, j);

			if (block->kind == CONTENT_BLOCK_TEXT)
				sp_buf_add(text, ((struct text_block *)block)->text);
		}

		content = sp_strip(sp_buf_str(text));

		if (*content && (sp_streq(message->role, "user") ||
				 sp_streq(message->role, "assistant")))
			spv_append(turns, spv_dict_of("role", spv_str(message->role), "content",
						      spv_str(content), NULL));
	}

	*request = "";

	if (spv_len(turns) &&
	    sp_streq(spv_get_str(spv_at(turns, -1), "role"), "user"))
		*request = spv_get_str(spv_pop(turns, -1), "content");

	return turns;
}

/**
 * @brief Maps the core's stop to the runtime's terminal reason.
 *
 * @param stop    Why the core stopped.
 * @param reason  Receives the terminal reason.
 * @return 0, or -1 with a pending error.
 * @exception KeyError for a stop the core does not report.
 */

static int stop_reason(const char *stop, enum runtime_terminal_reason *reason)
{
	static const struct {
		const char *stop;
		enum runtime_terminal_reason reason;
	} table[] = {
		{ "completed", RUNTIME_TERMINAL_REASON_COMPLETED },
		{ "iterations", RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED },
		{ "tool_budget", RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED },
		{ "context", RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED },
		{ "halted", RUNTIME_TERMINAL_REASON_STALLED },
		{ "truncated", RUNTIME_TERMINAL_REASON_INVALID_TURN },
		{ "model_error", RUNTIME_TERMINAL_REASON_MODEL_FAILURE },
		{ "cancelled", RUNTIME_TERMINAL_REASON_INTERRUPTED },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(table); i++) {
		if (sp_streq(stop, table[i].stop)) {
			*reason = table[i].reason;

			return 0;
		}
	}

	return SP_RAISE_INT(&KeyError, "%s", sp_repr(sp_or(stop, "None")));
}

/**
 * @brief Decodes a call's JSON arguments, keeping what is not an object under "_raw".
 *
 * @param raw  The arguments as the wire carried them; NULL or "" reads as "{}".
 * @return A dict.
 */

static sp_val *decoded_arguments(sp_val *raw)
{
	sp_val *arguments;

	if (!spv_truthy(raw))
		return spv_dict();

	if (!spv_is_str(raw))
		return spv_dict_of("_raw", raw, NULL);

	arguments = sp_json_loads(spv_as_str(raw));

	if (!arguments && sp_err()) {
		sp_err_clear();

		return spv_dict_of("_raw", raw, NULL);
	}

	return spv_is_dict(arguments) ? arguments : spv_dict_of("_raw", arguments, NULL);
}

/**
 * @brief A dict field as text: "" when absent, its text form otherwise.
 *
 * @param d    Dict to read.
 * @param key  Field.
 * @return The text.
 */

static const char *field_text(const sp_val *d, const char *key)
{
	return spv_has(d, key) ? spv_to_str(spv_get(d, key)) : "";
}

/**
 * @brief Tells whether every block of a list is a tool result.
 *
 * @param blocks  struct content_block *.
 * @return true for tool results only, an empty list included.
 */

static bool all_tool_results(const struct sp_vec *blocks)
{
	size_t i;

	for (i = 0; i < blocks->len; i++) {
		if (SP_VEC_AT(struct content_block, blocks, i)->kind != CONTENT_BLOCK_TOOL_RESULT)
			return false;
	}

	return true;
}

/**
 * @brief Appends blocks to a canonical conversation, grouping tool results.
 *
 * @param conversation  Messages built so far, struct conversation_message *.
 * @param role          Role of the blocks.
 * @param blocks        struct content_block *.
 * @return 0, or -1 with a pending error.
 */

static int add_blocks(struct sp_vec *conversation, const char *role, struct sp_vec *blocks)
{
	struct conversation_message *last = static_cast<struct conversation_message*>(conversation->len
						    ? conversation->items[conversation->len - 1]
						    : NULL);
	struct conversation_message *message;

	if (last && sp_streq(last->role, role) && sp_streq(role, "user") &&
	    all_tool_results(blocks) && all_tool_results(last->content)) {
		struct sp_vec *merged = sp_vec_copy(last->content);

		sp_vec_extend(merged, blocks);
		message = conversation_message_new("user", merged, NULL);

		if (!message)
			return -1;

		conversation->items[conversation->len - 1] = message;

		return 0;
	}

	message = conversation_message_new(role, blocks, NULL);

	if (!message)
		return -1;

	sp_vec_push(conversation, message);

	return 0;
}

/**
 * @brief The core's wire-format messages as the training recorder reads them.
 *
 * Tool results are grouped into the user message that carries them.
 *
 * @param messages      List of {"role", "content", ...} dicts.
 * @param system        Receives the system prompt, its parts joined by a blank line.
 * @param conversation  Receives the messages, struct conversation_message *.
 * @return 0, or -1 with a pending error.
 */

int agent_core_turn_canonical_conversation(const sp_val *messages, const char **system,
					   struct sp_vec **conversation)
{
	struct sp_vec *result = sp_vec_new();
	const char *prompt = "";
	size_t i, j;

	for (i = 0; i < spv_len(messages); i++) {
		sp_val *message = spv_at(messages, (int64_t)i);
		const char *role = spv_as_str(spv_get(message, "role"));
		sp_val *content = spv_get(message, "content");
		const char *text;
		struct sp_vec *blocks = sp_vec_new();
		int rc;

		if (!spv_is_dict(message))
			return SP_RAISE_INT(&AttributeError, "object has no attribute 'get'");

		if (spv_is_str(content)) {
			text = spv_as_str(content);
		} else {
			struct sp_buf *joined = sp_buf_new();

			for (j = 0; spv_is_list(content) && j < spv_len(content); j++) {
				sp_val *part = spv_at(content, (int64_t)j);

				if (spv_is_dict(part))
					sp_buf_add(joined, spv_has(part, "text")
								   ? spv_to_str(spv_get(part, "text"))
								   : "");
			}

			text = sp_buf_str(joined);
		}

		if (sp_streq(role, "system")) {
			prompt = *prompt ? sp_fmt("%s\n\n%s", prompt, text) : text;
			continue;
		}

		if (sp_streq(role, "tool")) {
			sp_vec_push(blocks, tool_result_block_new(field_text(message, "tool_call_id"),
								  text, false));
			rc = add_blocks(result, "user", blocks);
		} else if (sp_streq(role, "assistant")) {
			sp_val *calls = spv_get(message, "tool_calls");

			if (*text)
				sp_vec_push(blocks, text_block_new(text));

			for (j = 0; spv_truthy(calls) && j < spv_len(calls); j++) {
				sp_val *call = spv_at(calls, (int64_t)j);
				sp_val *function = spv_get(call, "function");

				if (!spv_truthy(function))
					function = spv_dict();

				sp_vec_push(blocks, tool_use_block_new(
							    field_text(call, "id"),
							    field_text(function, "name"),
							    decoded_arguments(spv_get(function, "arguments"))));
			}

			rc = add_blocks(result, "assistant", blocks);
		} else {
			sp_vec_push(blocks, text_block_new(text));
			rc = add_blocks(result, "user", blocks);
		}

		if (rc < 0)
			return -1;
	}

	*system = prompt;
	*conversation = result;

	return 0;
}

/**
 * @brief A raw completion in the shape the training recorder stores.
 *
 * Arguments that are not a JSON object are kept under "_raw".
 *
 * @param raw  The completion as the wire returned it.
 * @return The model turn.
 */

struct model_turn *agent_core_turn_model_turn(const struct raw_turn *raw)
{
	struct sp_vec *calls = sp_vec_new();
	enum stop_reason stop;
	size_t i;

	for (i = 0; i < spv_len(raw->calls); i++) {
		sp_val *call = spv_at(raw->calls, (int64_t)i);

		sp_vec_push(calls, model_tool_call_new(field_text(call, "id"),
						       field_text(call, "name"),
						       decoded_arguments(spv_get(call, "arguments"))));
	}

	if (calls->len || sp_streq(raw->finish_reason, "tool_calls"))
		stop = STOP_REASON_TOOL_USE;
	else if (sp_streq(raw->finish_reason, "length"))
		stop = STOP_REASON_MAX_TOKENS;
	else if (!sp_empty(raw->error))
		stop = STOP_REASON_ERROR;
	else
		stop = STOP_REASON_END_TURN;

	return model_turn_new(sp_or(raw->text, ""), calls, stop, raw->usage, raw->error);
}

/**
 * @brief The project validation that failed on the final state, if this turn
 *        may be given one repair pass for it.
 *
 * Only a standalone implementation turn that finished normally qualifies: a
 * MIXED pass belongs to its orchestrator, a validation that did not run is
 * not a failure, and a turn stopped by its budget, a refusal loop, a
 * truncation or the operator is not resumed.
 *
 * @param context  Task the turn belongs to.
 * @param reason   Why the first pass stopped.
 * @param project  The project's validations of the final state,
 *                 struct project_validation_evidence *; NULL for none.
 * @param verdict  The verdict on the first pass.
 * @param breaker  The turn's refusal breaker.
 * @return The first failed validation, or NULL when no repair is due.
 */

struct project_validation_evidence *agent_core_turn_repairable_failure(
	const struct agent_context *context, enum runtime_terminal_reason reason,
	const struct sp_vec *project, const struct verdict *verdict,
	const struct refusal_breaker *breaker)
{
	size_t i;

	if (context->mixed_record)
		return NULL;

	if (reason != RUNTIME_TERMINAL_REASON_COMPLETED || breaker->tripped ||
	    cancellation_token_is_cancelled(context->cancellation) ||
	    !sp_streq(verdict->state, "UNVERIFIED"))
		return NULL;

	for (i = 0; project && i < project->len; i++) {
		struct project_validation_evidence *run =
			SP_VEC_AT(struct project_validation_evidence, project, i);

		if (sp_streq(run->status, VERDICT_FAILED))
			return run;
	}

	return NULL;
}

/**
 * @brief What a repair pass is told: the failed validation as SPEAR ran it.
 *
 * @param failed  The validation that failed.
 * @param epoch   Source epoch it ran on.
 * @return The request text.
 */

char *agent_core_turn_repair_request(const struct project_validation_evidence *failed,
				     int64_t epoch)
{
	const char *origin, *status = "non-zero";
	char *output, *tail;

	if (sp_streq(failed->origin, "configured"))
		origin = "configured in projects.json";
	else if (sp_streq(failed->origin, "probed"))
		origin = "probed from the tree";
	else
		origin = sp_empty(failed->origin) ? "unknown" : failed->origin;

	output = sp_strip(sp_or(failed->evidence, ""));

	if (sp_endswith(output, ")")) {
		struct sp_strv *lines = sp_splitlines(output, false);
		const char *last = lines->items[lines->len - 1];

		if (sp_contains(last, "(exit status ")) {
			struct sp_strv *parts = sp_rsplit_n(last, "(exit status ", 1);

			status = sp_rstrip_chars(parts->items[1], ")");
		}
	}

	tail = sp_cpslice(output, -AGENT_CORE_TURN_REPAIR_OUTPUT_CHARS, SP_END);

	return sp_fmt("The project's own validation failed on the current state of the tree, "
		      "after your changes.\n\n"
		      "validation: %s (%s)\n"
		      "command: %s\n"
		      "exit status: %s\n"
		      "source epoch: %lld\n\n"
		      "Output, bounded:\n"
		      "%s\n\n"
		      "This is your one repair pass: fix what this output shows, then answer. "
		      "The validation will be run again on the state you leave.",
		      sp_or(failed->validation_kind, "None"), origin,
		      sp_or(failed->command, "None"), status, (long long)epoch,
		      *tail ? tail : "(none)");
}

/**
 * @brief What tells a build's output from delivered source, for one tree.
 */

struct generated_in {
	const char *root;
	struct sp_map *answers; /**< path -> the answer, (void *)1 or (void *)2 */
};

/**
 * @brief Whether a changed path is a build's output rather than delivered source.
 *
 * The control plane's generated trees, or a path the project's git ignores.
 * Tracked files are source whatever the ignore rules say. Each path is asked
 * once.
 *
 * @param ctx   struct generated_in *.
 * @param path  Path to judge.
 * @return true for generated output.
 */

static bool generated(void *ctx, const char *path)
{
	struct generated_in *self = static_cast<struct generated_in*>(ctx);
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	void *known = sp_map_get(self->answers, path);
	bool answer;

	if (known)
		return known == (void *)1;

	if (verdict_generated_path(path)) {
		answer = true;
	} else {
		opts.capture_output = true;
		opts.timeout = 5;
		opts.raise_timeout = true;
		done = sp_proc_run(sp_strv_of("git", "-C", self->root, "check-ignore", "-q", "--",
					      path, NULL),
				   &opts);

		if (!done) {
			if (!sp_err_is(&OSError) && !sp_err_is(&SubprocessError))
				return false;

			sp_err_clear();
			answer = false;
		} else {
			answer = done->returncode == 0;
		}
	}

	sp_map_set(self->answers, path, answer ? (void *)1 : (void *)2);

	return answer;
}

/**
 * @brief Builds the generated-output test of one tree.
 *
 * @param root  The tree's root.
 * @return The test's state, for generated().
 */

static struct generated_in *generated_in(const char *root)
{
	struct generated_in *self = SP_NEW(struct generated_in);

	self->root = root;
	self->answers = sp_map_new();

	return self;
}

/**
 * @brief Names a path relative to the project root when it lies inside it.
 *
 * @param ctx   The root, a const char *.
 * @param path  Path to name.
 * @return The relative path, or the path as it is.
 */

static const char *relative_label(void *ctx, const char *path)
{
	const char *root = static_cast<const char*>(ctx);
	char *relative;

	if (!sp_startswith(path, sp_cat(sp_rstrip_chars(root, "/"), "/", NULL)))
		return path;

	relative = sp_path_relpath(path, root);

	if (!relative) {
		sp_err_clear();

		return path;
	}

	return relative;
}

/**
 * @brief The project root, or the working directory when the task names none.
 *
 * @param context  The task.
 * @return The directory; NULL with a pending error.
 */

static const char *project_root(const struct agent_context *context)
{
	return sp_empty(context->project_root) ? sp_fs_getcwd() : context->project_root;
}

/**
 * @brief Adds a metric to a running total, an absent or falsy one as 0.
 *
 * @param totals  Dict of totals.
 * @param name    Total to raise.
 * @param value   The metric.
 */

static void add_total(sp_val *totals, const char *name, const sp_val *value)
{
	sp_val *total = spv_get(totals, name);

	if (!spv_truthy(value))
		return;

	if (spv_is_float(value) || spv_is_float(total))
		spv_set_float(totals, name, spv_as_float(total, 0) + spv_as_float(value, 0));
	else
		spv_set_int(totals, name, spv_as_int(total, 0) + spv_as_int(value, 0));
}

/**
 * @brief One core call into the trace, measured: never its text or reasoning.
 *
 * @param context   Task the call belongs to.
 * @param span      The call's span.
 * @param raw       What the call returned.
 * @param totals    The turn's running totals, a dict; updated.
 * @param replayed  Whether the call was replayed from a recording.
 * @return 0.
 */

static int measured(struct agent_context *context, struct trace_span *span,
		    const struct raw_turn *raw, sp_val *totals, bool replayed)
{
	sp_val *metrics = raw->metrics ? spv_copy(raw->metrics) : spv_dict();
	sp_val *usage = raw->usage ? raw->usage : spv_dict();
	struct trace_fields fields = { 0 };
	sp_val *reached, *thinking, *metadata, *tokens;
	int64_t calls = (int64_t)spv_len(raw->calls);
	bool cancelled;

	spv_set_int(totals, "model_calls", spv_get_int(totals, "model_calls", 0) + 1);
	add_total(totals, "generated_tokens", spv_get(metrics, "generated_tokens"));
	add_total(totals, "reasoning_tokens", spv_get(metrics, "reasoning_tokens"));

	reached = spv_get(metrics, "reasoning_budget_reached");
	thinking = spv_get(metrics, "thinking");

	if (!spv_truthy(thinking))
		thinking = spv_dict();

	spv_set_int(totals, "reasoning_budget_reached",
		    spv_get_int(totals, "reasoning_budget_reached", 0) + (spv_truthy(reached) ? 1 : 0));

	if (replayed) {
		/*
		 * A recording is a file, and its metrics may carry anything. Only
		 * the fields the harness itself measures by enter the trace, and
		 * the provider's timings go in under one name that says they were
		 * recorded: they describe the live call the recording captured,
		 * while the span's own duration stays measured here.
		 */

		struct sp_strv *timing = sp_set_sorted(agent_core_turn_provider_timing_fields());
		struct sp_strv *names = spv_keys(metrics);
		sp_val *recorded = spv_dict();
		sp_val *kept = spv_dict();
		size_t i;

		for (i = 0; i < timing->len; i++) {
			if (spv_has(metrics, timing->items[i]))
				spv_set(recorded, timing->items[i], spv_get(metrics, timing->items[i]));
		}

		for (i = 0; i < names->len; i++) {
			if (sp_set_has(agent_core_turn_core_metric_fields(), names->items[i]) &&
			    !spv_has(recorded, names->items[i]))
				spv_set(kept, names->items[i], spv_get(metrics, names->items[i]));
		}

		metrics = kept;
		metadata = spv_copy(metrics);
		spv_set_str(metadata, "purpose", "coding_core");
		spv_set(metadata, "task_totals", spv_copy(totals));
		spv_set_int(metadata, "tool_calls", calls);
		spv_set_bool(metadata, "replayed", true);
		spv_set(metadata, "recorded_provider_metrics", recorded);
	} else {
		metadata = spv_copy(metrics);
		spv_set_str(metadata, "purpose", "coding_core");
		spv_set(metadata, "task_totals", spv_copy(totals));
		spv_set_int(metadata, "tool_calls", calls);
	}

	cancelled = spv_truthy(spv_get(metrics, "cancelled"));
	fields.provider = context->provider;
	fields.model = context->model;
	fields.metadata = metadata;

	if (!sp_empty(raw->error) && !cancelled) {
		trace_span_fail(span, NULL, raw->error, &fields);
	} else {
		fields.status = cancelled ? EVENT_STATUS_CANCELLED : EVENT_STATUS_OK;
		fields.input_tokens = spv_get(usage, "prompt_tokens");
		fields.output_tokens = spv_get(usage, "completion_tokens");
		trace_span_finish(span, &fields);
	}

	tokens = spv_get(metrics, "reasoning_tokens");

	if (spv_truthy(reached)) {
		context->observer->notice(
			context->observer->self, "reasoning_budget_reached",
			spv_dict_of("budget", spv_get(thinking, "budget"),
				    "finish_reason", raw->finish_reason ? spv_str(raw->finish_reason)
									: NULL,
				    "tool_calls", spv_int(calls), NULL));
	} else if (sp_streq(spv_as_str(spv_get(thinking, "profile")), "bounded") &&
		   spv_is_number(tokens) && spv_is_number(spv_get(thinking, "budget"))) {
		sp_val *budget = spv_get(thinking, "budget");

		/* Only a stated budget can be found unenforced; measuring never ends the turn. */

		if (spv_as_float(tokens, 0) > spv_as_float(budget, 0) + 1)
			context->observer->notice(context->observer->self,
						  "reasoning_budget_not_enforced",
						  spv_dict_of("budget", budget, "reasoning_tokens",
							      tokens, NULL));
	}

	return 0;
}

/**
 * @brief Opens the training turn for one model call of the core.
 *
 * The core calls the model itself, so without this its turns reach no
 * recorder, and an implementation turn would be stored as an episode with
 * no turns that nothing could become training data from.
 *
 * @param context        Task the call belongs to.
 * @param messages       The core's messages, OpenAI-format dicts.
 * @param tools_enabled  Whether tools are offered.
 * @return The recorder to complete the turn on; NULL when there is none or
 *         the capture failed, and then it is detached. NULL with a pending
 *         error only for an error that is not an Exception.
 */

static struct training_recorder *begin_core_turn(struct agent_context *context,
						 const sp_val *messages, bool tools_enabled)
{
	struct training_recorder *recorder = context->training_recorder;
	struct sp_vec *conversation;
	const char *system, *category;

	if (!recorder)
		return NULL;

	if (agent_core_turn_canonical_conversation(messages, &system, &conversation) == 0 &&
	    training_recorder_begin_model_turn(
		    recorder, system, conversation, context->tools, context->role,
		    sp_streq(context->role, "main") ? "primary_agent" : context->role,
		    context->working_state->mutation_generation, NULL, false, tools_enabled) == 0)
		return recorder;

	if (!sp_err_is(&Exception))
		return NULL;

	category = sp_err_type()->name;
	sp_err_clear();
	context->observer->notice(context->observer->self, "training_capture_error",
				  spv_dict_of("stage", spv_str("model_input"), "error_category",
					      spv_str(category), NULL));
	context->training_recorder = NULL;

	return NULL;
}

/**
 * @brief Everything one core turn shares between its passes and its callbacks.
 */

struct core_turn {
	struct agent_runtime *self;
	struct agent_context *context;
	struct sp_strv *transcript;
	struct sp_strv *tool_log;
	sp_val *trajectory;			/**< A list of dicts. */
	sp_val *cache;				/**< The turn's execution cache, a dict. */
	bool did_modify;
	struct sp_strv *failed_effects;
	struct refusal_breaker *breaker;
	struct repeat_breaker *repeats;
	struct exploration_monitor *exploration;
	struct scope_monitor *scope_monitor;
	struct progress_review *progress_review;
	struct causal_review *causal_review;
	struct episode_collector *learning;
	sp_val *pending_advisory;		/**< call id -> advisory text */
	struct host *host;
	struct model_backend *backend;
	struct task_scope *scope;
	bool replayed;
	const char *objective;
	const char *root;			/**< The project root or the working directory. */
	sp_val *history;			/**< The earlier turns, a list of dicts. */
	sp_val *definitions;			/**< The tools, OpenAI-format. */
	const char *system;
	int64_t cap;
	sp_val *totals;
	bool streams_cancellably;
	struct result_comparison *comparison;	/**< The replay's, or NULL. */
	struct recording_backend *recording;	/**< Records the expectations, or NULL. */
	bool comparison_unavailable;
	sp_val *comparison_first;
	int64_t window;
	int64_t max_tokens;
};

/**
 * @brief Adds a note to the advisory pending for one call.
 *
 * @param t        The turn.
 * @param call_id  The call.
 * @param note     Text to add after what is already pending.
 */

static void add_advisory(struct core_turn *t, const char *call_id, const char *note)
{
	const char *previous = spv_as_str(spv_get(t->pending_advisory, call_id));

	spv_set_str(t->pending_advisory, call_id,
		    !sp_empty(previous) ? sp_fmt("%s\n%s", previous, note) : note);
}

/**
 * @brief Hands the advisory pending for a call to the core, once.
 *
 * @param ctx   struct core_turn *.
 * @param item  The call the core just made.
 * @return The advisory, or NULL.
 */

static const char *take_advisory(void *ctx, struct tool_record *item)
{
	struct core_turn *t = static_cast<struct core_turn*>(ctx);
	sp_val *advice = spv_pop_key(t->pending_advisory, item->call_id);

	return advice ? spv_as_str(advice) : NULL;
}

/**
 * @brief Reports a comparison's evidence, once, and nowhere a result could be.
 *
 * A divergence is reported once -- the first is the finding -- and an
 * unavailable comparison once as what it is: the absence of proof, never a
 * match. The notice carries the position, the identity and the category,
 * and nothing else.
 *
 * @param t         The turn.
 * @param evidence  The comparison's evidence dict.
 * @param kind      "divergence" or "unavailable".
 */

static void comparison_notice(struct core_turn *t, sp_val *evidence, const char *kind)
{
	struct agent_context *context = t->context;

	if (sp_streq(kind, "divergence")) {
		if (t->comparison_first)
			return;

		t->comparison_first = evidence;
	} else if (sp_streq(kind, "unavailable")) {
		if (t->comparison_unavailable)
			return;

		t->comparison_unavailable = true;
	}

	context->observer->notice(context->observer->self, sp_fmt("replay_result_%s", kind),
				  spv_dict_of("category", spv_get(evidence, "category"),
					      "position", spv_get(evidence, "position"),
					      "tool", spv_get(evidence, "name"),
					      "call_id", spv_get(evidence, "call_id"), NULL));
}

/**
 * @brief Checks a call against the recording, and records it as an expectation.
 *
 * The host's verdicts stand whatever the comparison says: a divergent result
 * is the finding, not a fault.
 *
 * @param t     The turn.
 * @param item  The call.
 * @return 0, or -1 with a pending error.
 */

static int compare_results(struct core_turn *t, struct tool_record *item)
{
	struct agent_context *context = t->context;

	if (t->comparison) {
		sp_val *evidence = result_comparison_check(t->comparison, item);
		const char *category;

		if (!evidence) {
			SP_PROPAGATE(-1);
		} else {
			category = spv_as_str(spv_get(evidence, "category"));
			comparison_notice(t, evidence,
					  sp_streq(category, "identity") ||
							  sp_streq(category, "verdict") ||
							  sp_streq(category, "content")
						  ? "divergence"
						  : "unavailable");
		}
	}

	if (t->recording) {
		recording_backend_record_tool_result(t->recording, item);

		if (sp_err()) {
			const char *category;

			if (!sp_err_is(&Exception))
				return -1;

			category = sp_err_type()->name;
			sp_err_clear();
			context->observer->notice(context->observer->self, "recording_error",
						  spv_dict_of("stage", spv_str("tool_result"),
							      "error_category", spv_str(category),
							      NULL));
		}
	}

	return 0;
}

/**
 * @brief Tells whether a call's verification evidence is a relevant check that passed.
 *
 * An inspection, a failed check or a no-op is not progress.
 *
 * @param context   The task.
 * @param evidence  The call's evidence, or NULL.
 * @return true for a check that ran, proves the change, passed, is of a
 *         checking category and saw the current generation.
 */

static bool verified_check(const struct agent_context *context,
			   const struct verification_evidence *evidence)
{
	static const char *const categories[] = { "build", "unit_test", "integration_test",
						  "lint", "static_analysis", "execution" };
	const char *category;
	size_t i;

	if (!evidence || !evidence->executed || !verification_evidence_proves_change(evidence) ||
	    !sp_streq(verification_outcome_str(evidence->outcome), "passed") ||
	    evidence->mutation_generation != context->working_state->mutation_generation)
		return false;

	category = verification_category_str(evidence->category);

	for (i = 0; i < SP_ARRAY_LEN(categories); i++) {
		if (sp_streq(category, categories[i]))
			return true;
	}

	return false;
}

/**
 * @brief Records one completed core call: breakers, state, evidence, advisories.
 *
 * Called by the host for every call the core makes. Leaves a pending error
 * when recording failed.
 *
 * @param ctx   struct core_turn *.
 * @param item  The call as the host reports it.
 */

static void record(void *ctx, struct tool_record *item)
{
	struct core_turn *t = static_cast<struct core_turn*>(ctx);
	struct agent_context *context = t->context;
	struct working_state *state = context->working_state;
	struct runtime_observer *observer = context->observer;
	struct tool_result_envelope *envelope;
	struct verification_evidence *evidence;
	struct spear_host *spear = spear_host_from_host(t->host);
	sp_val *authorization = NULL, *ledger_value;
	const char *result = sp_or(item->result, ""), *effect;
	int64_t generation_before;
	bool changed, verified = false, stall_advised = false, ok;

	if (spear) {
		authorization = spear_host_authorization_state(spear);
		SP_PROPAGATE_VOID();
	}

	refusal_breaker_observe(t->breaker, item->name, item->arguments, result,
				item->refused ||
					(!item->ok && sp_contains(sp_cpslice(result, 0, 300), "refused")),
				authorization);
	SP_PROPAGATE_VOID();
	repeat_breaker_observe(t->repeats, item->name, item->arguments, result,
			       item->ok && !item->refused,
			       spv_truthy(spv_get(item->metadata, "observation_only")));
	SP_PROPAGATE_VOID();

	/*
	 * The comparison runs after the breakers have seen the call and before
	 * anything else does: it changes no verdict, stops no turn, and reports
	 * the first divergence or the absence of proof -- once.
	 */

	if (compare_results(t, item) < 0)
		return;

	envelope = agent_core_turn_core_envelope(item);
	generation_before = state->mutation_generation;

	if (recording_mixin_record_tool_result(context, envelope) < 0)
		return;

	evidence = verification_policy_evidence_for_tool(context->verification_policy, envelope,
							 item->arguments, state, false);
	SP_PROPAGATE_VOID();

	if (evidence && recording_mixin_record_verification(context, evidence) < 0)
		return;

	/*
	 * The result goes to the training turn that asked for it, as the
	 * runtime's own loop does; a capture failure detaches the recorder.
	 */

	if (context->training_recorder &&
	    training_recorder_record_tool_result(
		    context->training_recorder, envelope, generation_before,
		    state->mutation_generation,
		    evidence ? spv_int(evidence->mutation_generation) : NULL) < 0) {
		const char *category;

		if (!sp_err_is(&Exception))
			return;

		category = sp_err_type()->name;
		sp_err_clear();
		observer->notice(observer->self, "training_capture_error",
				 spv_dict_of("stage", spv_str("tool_result"), "error_category",
					     spv_str(category), NULL));
		context->training_recorder = NULL;
	}

	/*
	 * A modification is an observed effect, not a claimed one: a NOOP and a
	 * failure with nothing observed do not modify, and a failed mutation
	 * that changed the file anyway does.
	 */

	changed = record_observed_change(item);

	if (changed)
		t->did_modify = true;

	ok = envelope->status == TOOL_RESULT_STATUS_OK;

	if (t->exploration || t->progress_review || t->learning)
		verified = verified_check(context, evidence);

	if (t->exploration) {
		struct exploration_advisory *advice = exploration_monitor_observe(
			t->exploration, item->name, item->arguments, result, ok, changed, verified);

		if (advice) {
			spv_set_str(t->pending_advisory, item->call_id,
				    exploration_advisory_diagnostic(advice));
			observer->notice(observer->self, "exploration_advisory",
					 exploration_monitor_to_dict(t->exploration));
		}
	}

	if (t->scope_monitor && changed) {
		struct sp_strv *outside = scope_monitor_observe(t->scope_monitor,
								envelope->affected_paths);

		if (outside && outside->len) {
			add_advisory(t, item->call_id,
				     scope_monitor_diagnostic(t->scope_monitor, outside));
			observer->notice(observer->self, "task_scope_advisory",
					 spv_dict_of("scope_id",
						     spv_str(t->scope_monitor->scope->scope_id),
						     "paths", spv_from_strv(outside), NULL));
		}
	}

	if (!t->replayed) {
		struct progress_observation *observation = progress_monitor_observe_core_result(
			context->progress_monitor, item->name, item->arguments, result, ok, changed,
			verified);

		if (observation->stalled &&
		    observation->consecutive_without_progress ==
			    context->progress_monitor->stall_threshold - 1) {
			int64_t count = observation->consecutive_without_progress;
			struct trace_fields fields = { 0 };
			sp_val *metadata;

			stall_advised = true;
			add_advisory(
				t, item->call_id,
				sp_fmt("Progress review: %lld consecutive actions yielded no new "
				       "successful nonempty result, observed mutation or relevant "
				       "verification. This is an activity signal, not a verdict.\n"
				       "Current operator objective (verbatim):\n%s\n"
				       "Review the evidence already obtained. If it answers the "
				       "objective, finish; otherwise identify the remaining "
				       "uncertainty and choose a different action that advances it. "
				       "If the detour is necessary, explain its connection. No tool "
				       "or permission has changed.",
				       (long long)count, t->objective));
			metadata = spv_dict_of("repeat_count", spv_int(count), "advisory_only",
					       spv_bool(true), "arguments_recorded", spv_bool(false),
					       NULL);
			observer->notice(observer->self, "objective_stall", metadata);
			fields.status = EVENT_STATUS_DETECTED;
			fields.action_id = envelope->action_id;
			fields.metadata = metadata;
			trace_emitter_emit(context->trace, EVENT_TYPE_STALLED_DETECTED,
					   agent_context_task_id(context), &fields);
		}
	}

	if (t->progress_review) {
		struct sp_strv *outside_focus = NULL;
		struct review *review;

		if (changed && t->scope)
			outside_focus = task_scope_outside_focus(t->scope, envelope->affected_paths);

		review = progress_review_observe(t->progress_review, changed, verified, ok,
						 outside_focus && outside_focus->len);

		if (review) {
			if (!stall_advised)
				add_advisory(t, item->call_id, review_diagnostic(review, t->objective));

			observer->notice(
				observer->self, "objective_review",
				spv_dict_of("total_actions", spv_int(t->progress_review->total),
					    "interval_actions", spv_int(review->actions),
					    "observed_mutations", spv_int(review->changes),
					    "successful_checks", spv_int(review->successful_checks),
					    "failed_actions", spv_int(review->failed_actions),
					    "outside_focus", spv_int(review->outside_focus), NULL));
		}
	}

	if (t->causal_review) {
		struct comparison *note = causal_review_observe(t->causal_review, item,
								generation_before,
								state->mutation_generation);

		if (note) {
			struct trace_fields fields = { 0 };
			sp_val *metadata;

			add_advisory(t, item->call_id, comparison_diagnostic(note));
			metadata = comparison_metadata(note);
			observer->notice(observer->self, "causal_review", metadata);
			fields.session_id = agent_context_session_id(context);
			fields.action_id = envelope->action_id;
			fields.metadata = metadata;
			trace_emitter_emit(context->trace, EVENT_TYPE_CAUSAL_REVIEW,
					   agent_context_task_id(context), &fields);
		}
	}

	if (t->learning) {
		if (episode_collector_observe(t->learning, item, changed, verified,
					      generation_before, state->mutation_generation) == 0) {
			struct trial *trial = t->learning->strategy_trial;

			if (trial && trial->coach) {
				const char *note = focused_coach_observe(trial->coach, item);

				if (!sp_empty(note)) {
					add_advisory(t, item->call_id, note);
					observer->notice(
						observer->self, "strategy_review",
						spv_dict_of("actions", spv_int(trial->coach->actions),
							    "probe_seen",
							    spv_bool(trial->coach->probe_seen), NULL));
				}
			}
		}

		if (sp_err()) {
			const char *category;

			if (!sp_err_is(&Exception))
				return;

			category = sp_err_type()->name;
			sp_err_clear();
			observer->notice(observer->self, "trajectory_learning_error",
					 spv_dict_of("stage", spv_str("observe"), "error_category",
						     spv_str(category), NULL));
		}
	}

	ledger_value = spv_get(t->cache, "observation_ledger");

	if (ledger_value && spv_truthy(spv_get(item->metadata, "observation_only"))) {
		const char *reminder = ledger_redirect(static_cast<struct ledger*>(spv_as_ptr(ledger_value)));

		if (!sp_empty(reminder)) {
			add_advisory(t, item->call_id, reminder);
			observer->notice(observer->self, "evidence_redirect",
					 spv_dict_of("tool", spv_str(item->name), NULL));
		}
	}

	/*
	 * A mutation whose effect was not verified is named here, on the way
	 * out: the answer cannot claim a verified completion over one,
	 * whatever the checks later ran.
	 */

	effect = failed_effect(item);

	if (*effect) {
		sp_strv_push(t->failed_effects, effect);
		observer->notice(observer->self, "mutation_effect_unverified",
				 spv_dict_of("tool", spv_str(item->name), "effect", spv_str(effect),
					     "call_id", spv_str(item->call_id), NULL));
	}

	{
		struct verdict_evidence *core_evidence;

		sp_strv_push(t->tool_log,
			     verdict_canonical_entry(item, relative_label, (void *)t->root));
		core_evidence = verdict_evidence(item, relative_label, (void *)t->root);

		if (!core_evidence)
			return;

		sp_vec_push(context->core_evidence, core_evidence);
	}

	spv_append(t->trajectory,
		   spv_dict_of("tool", spv_str(item->name),
			       "arguments", item->arguments ? spv_copy(item->arguments) : spv_dict(),
			       "result", spv_str(sp_cpslice(result, 0, 4000)),
			       "action_id", spv_str(envelope->action_id),
			       "status", spv_str(tool_result_status_str(envelope->status)), NULL));
	recording_mixin_persist_session(
		context, SESSION_EVENT_TYPE_TOOL_ACTION_COMPLETED,
		spv_dict_of("tool_call_id", spv_str(item->call_id),
			    "action_id", spv_str(envelope->action_id),
			    "status", spv_str(tool_result_status_str(envelope->status)), NULL),
		NULL, NULL);
}

/**
 * @brief Tells the streaming backend whether the operator cancelled.
 *
 * @param ctx  struct agent_context *.
 * @return true once the task is cancelled.
 */

static bool stream_stop(void *ctx)
{
	struct agent_context *context = static_cast<struct agent_context*>(ctx);

	return cancellation_token_is_cancelled(context->cancellation);
}

/**
 * @brief Closes the span and the training turn of a call the backend raised on.
 *
 * Leaves the backend's error pending.
 *
 * @param context   Task the call belongs to.
 * @param recorder  The training recorder of the call, or NULL.
 * @param span      The call's span.
 */

static void core_call_raised(struct agent_context *context, struct training_recorder *recorder,
			     struct trace_span *span)
{
	const struct sp_exc_type *type = sp_err_type();
	const char *message = sp_err_msg();
	struct sp_err_state *error = sp_err_fetch();
	struct trace_fields fields = { 0 };

	fields.provider = context->provider;
	fields.model = context->model;
	trace_span_fail(span, type, message, &fields);

	if (recorder &&
	    training_recorder_fail_model_turn(recorder, message, tracing_new_action_id("model"),
					      context->working_state->mutation_generation) < 0) {
		sp_err_clear();
		context->training_recorder = NULL;
	}

	sp_err_restore(error);
}

/**
 * @brief The core's model call: traced, measured and recorded for training.
 *
 * @param ctx         struct core_turn *.
 * @param messages    The core's messages.
 * @param tools       The tools offered, OpenAI-format.
 * @param max_tokens  The core's output limit for the call.
 * @return The raw turn; NULL with a pending error.
 */

static struct raw_turn *core_model(void *ctx, sp_val *messages, sp_val *tools,
				   int64_t max_tokens)
{
	struct core_turn *t = static_cast<struct core_turn*>(ctx);
	struct agent_context *context = t->context;
	struct runtime_observer_activity *activity;
	struct trace_fields fields = { 0 };
	struct training_recorder *recorder;
	struct replay_backend *replay = replay_backend_cast(t->backend);
	struct recording_backend *recording = recording_backend_cast(t->backend);
	struct trace_span *span;
	struct raw_turn *raw;
	const char *label, *thinking;
	int64_t effective;
	bool tools_enabled = spv_truthy(tools);

	label = spv_len(messages) <= 2 + spv_len(t->history) ? "Thinking\xE2\x80\xA6"
							      : "Analyzing results\xE2\x80\xA6";
	recorder = begin_core_turn(context, messages, tools_enabled);
	SP_PROPAGATE(NULL);

	/*
	 * The cap is the backend's own -- a replay runs under its recording's
	 * validated cap -- applied once and declared on the span it is sent
	 * under.
	 */

	effective = max_tokens < t->cap ? max_tokens : t->cap;

	if (replay)
		thinking = replay_backend_thinking_label(replay);
	else if (recording)
		thinking = recording_backend_thinking_label(recording);
	else
		thinking = spv_as_str(model_backend_attr(t->backend, "thinking_label"));

	fields.session_id = agent_context_session_id(context);
	fields.provider = context->provider;
	fields.model = context->model;
	fields.metadata = spv_dict_of("purpose", spv_str("coding_core"),
				      "use_tools", spv_bool(tools_enabled),
				      "message_count", spv_int((int64_t)spv_len(messages)),
				      "max_tokens", spv_int(effective),
				      "thinking", thinking ? spv_str(thinking) : NULL,
				      "raw_content_recorded", spv_bool(false), NULL);

	if (t->replayed)
		spv_set_bool(fields.metadata, "replayed", true);

	span = trace_emitter_start_span(context->trace, EVENT_TYPE_MODEL_CALL_STARTED,
					EVENT_TYPE_MODEL_CALL_FINISHED,
					EVENT_TYPE_MODEL_CALL_FAILED, agent_context_task_id(context),
					&fields);

	activity = context->observer->model_activity(context->observer->self, label);

	if (activity) {
		struct sp_err_state *saved;

		raw = model_backend_complete_messages(t->backend, messages, tools, effective,
						      activity->tick, activity->tick_ctx,
						      t->streams_cancellably ? stream_stop : NULL,
						      t->streams_cancellably ? context : NULL);
		saved = sp_err_fetch();
		context->observer->model_activity_end(context->observer->self, activity);
		sp_err_restore(saved);
	} else {
		raw = NULL;
	}

	if (!raw) {
		if (sp_err_is(&Exception))
			core_call_raised(context, recorder, span);

		return NULL;
	}

	if (measured(context, span, raw, t->totals, t->replayed) < 0)
		return NULL;

	if (t->learning)
		spv_set_int(t->learning->counts, "model_calls",
			    spv_get_int(t->learning->counts, "model_calls", 0) + 1);

	if (recorder &&
	    training_recorder_complete_model_turn(recorder, agent_core_turn_model_turn(raw),
						  tracing_new_action_id("model"),
						  context->working_state->mutation_generation) < 0) {
		const char *category;

		if (!sp_err_is(&Exception))
			return NULL;

		category = sp_err_type()->name;
		sp_err_clear();
		context->observer->notice(context->observer->self, "training_capture_error",
					  spv_dict_of("stage", spv_str("model_output"),
						      "error_category", spv_str(category), NULL));
		context->training_recorder = NULL;
	}

	return raw;
}

/**
 * @brief Whether the core should stop: the operator cancelled or a breaker tripped.
 *
 * @param ctx  struct core_turn *.
 * @return true to stop.
 */

static bool core_cancelled(void *ctx)
{
	struct core_turn *t = static_cast<struct core_turn*>(ctx);

	return cancellation_token_is_cancelled(t->context->cancellation) || t->breaker->tripped ||
	       t->repeats->tripped;
}

/**
 * @brief One run of the core, and the reason it stopped.
 *
 * An interruption propagates to the caller.
 *
 * @param t        The turn.
 * @param history  Earlier messages, a list of dicts.
 * @param request  The user's message of this pass.
 * @param rounds   Model requests allowed.
 * @param calls    Tool calls allowed.
 * @param reason   Receives why the pass stopped.
 * @return What the core produced; NULL with a pending error.
 */

static struct core_result *run_pass(struct core_turn *t, const sp_val *history,
				    const char *request, int64_t rounds, int64_t calls,
				    enum runtime_terminal_reason *reason)
{
	struct agent_context *context = t->context;
	struct loop_run_opts opts = { 0 };
	struct core_result *core;

	opts.model = core_model;
	opts.model_ctx = t;
	opts.host = t->host;
	opts.system = t->system;
	opts.history = history;
	opts.request = request;
	opts.tool_definitions = t->definitions;
	opts.max_iterations = rounds;
	opts.max_tool_calls = calls;
	opts.context_window = t->window;
	opts.max_tokens = t->max_tokens;
	opts.advisory = take_advisory;
	opts.advisory_ctx = t;
	opts.cancelled = core_cancelled;
	opts.cancelled_ctx = t;
	core = loop_run(&opts);

	if (!core)
		return NULL;

	/* A stream closed because the operator cancelled is the cancellation. */

	if (sp_streq(core->stop, "model_error") &&
	    sp_streq(core->error, MODEL_BACKEND_CANCELLED_WHILE_STREAMING))
		core->stop = "cancelled";

	if (t->breaker->tripped && sp_streq(core->stop, "cancelled") &&
	    !cancellation_token_is_cancelled(context->cancellation)) {
		struct refusal_breaker_key *tripped = t->breaker->tripped;
		struct trace_fields fields = { 0 };
		char *conclusion = refusal_breaker_conclusion(t->breaker);

		if (!conclusion)
			return NULL;

		core->stop = "halted";
		core->final = conclusion;
		fields.status = EVENT_STATUS_OK;
		fields.metadata = spv_dict_of(
			"tool", spv_str(tripped->name),
			"target", spv_str(sp_cpslice(tripped->target, 0, 200)),
			"refusal", spv_str(tripped->reason),
			"count", spv_int(refusal_breaker_count(t->breaker, tripped)),
			"limit", spv_int(t->breaker->limit), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_REPEATED_REFUSAL_STOPPED,
				   agent_context_task_id(context), &fields);
	}

	if (t->repeats->tripped && sp_streq(core->stop, "cancelled") &&
	    !cancellation_token_is_cancelled(context->cancellation)) {
		struct trace_fields fields = { 0 };

		core->stop = "halted";
		core->final = repeat_breaker_conclusion(t->repeats);
		fields.status = EVENT_STATUS_OK;
		fields.metadata = spv_dict_of(
			"reason", spv_str(REPEAT_BREAKER_REASON),
			"tool", spv_str(t->repeats->tripped->name),
			"arguments", spv_str(sp_cpslice(t->repeats->tripped->arguments, 0, 200)),
			"count", spv_int(t->repeats->count),
			"limit", spv_int(t->repeats->limit), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_REPEATED_SUCCESS_STOPPED,
				   agent_context_task_id(context), &fields);
	}

	if (stop_reason(core->stop, reason) < 0)
		return NULL;

	return core;
}

/**
 * @brief The same verdict in another state, for another reason.
 *
 * @param verdict  Verdict to restate.
 * @param state    The new state.
 * @param reason   The new reason.
 * @return A new verdict.
 */

static struct verdict *verdict_replace(const struct verdict *verdict, const char *state,
				       const char *reason)
{
	struct verdict *copy = verdict_new();

	*copy = *verdict;
	copy->state = state;
	copy->reason = reason;

	return copy;
}

/**
 * @brief The epoch, the project's own validation of it, and the verdict.
 *
 * @param t        The turn.
 * @param core     What the pass produced.
 * @param epoch    Receives the final source epoch.
 * @param project  Receives the project's validations, struct project_validation_evidence *.
 * @return The verdict; NULL with a pending error.
 */

static struct verdict *judge(struct core_turn *t, const struct core_result *core,
			     int64_t *epoch, struct sp_vec **project)
{
	struct agent_context *context = t->context;
	struct verdict_decide_opts opts = { 0 };
	struct sp_strv *changed;
	struct sp_vec *checks, *runs;
	struct verdict *verdict;

	/* Each question about the tree is asked of it as it stands now. */

	if (verdict_timeline(context->core_evidence, generated, generated_in(t->root), t->root,
			     epoch, &checks, &changed) < 0)
		return NULL;

	context->core_source_epoch = spv_int(*epoch);
	context->core_source_changed = changed;

	runs = agent_verification_project_build_runs(context, t->tool_log);

	if (!runs)
		return NULL;

	*project = verdict_project_evidence(runs, context->project_commands, *epoch);

	if (!*project)
		return NULL;

	opts.project_evidence = *project;
	opts.project_commands = context->project_commands;
	opts.answer = core->final;
	opts.generated = generated;
	opts.generated_ctx = generated_in(t->root);
	opts.root = t->root;
	verdict = verdict_decide(context->core_evidence, &opts);

	if (!verdict)
		return NULL;

	/*
	 * A mutation whose effect was never verified is decided here too, not
	 * only at the completion gate: whatever the checks ran after it, the
	 * answer cannot be qualified as VERIFIED.
	 */

	if (sp_streq(verdict->state, "VERIFIED") && t->failed_effects->len)
		verdict = verdict_replace(
			verdict, "UNVERIFIED",
			sp_fmt("a mutation's effect was not verified (%s): what landed is not "
			       "shown to be the intended change",
			       sp_join(", ", t->failed_effects)));

	return verdict;
}

/**
 * @brief Recalls what earlier episodes of this workspace teach, or opens a strategy trial.
 *
 * Opens the turn's episode collector the first time. A failure is reported
 * and leaves the turn without a learning note.
 *
 * @param t        The turn.
 * @param request  The operator's request.
 * @param note     Receives the learning note for the prompt.
 * @return 0, or -1 with a pending error that is not an Exception.
 */

static int recall_learning(struct core_turn *t, const char *request, const char **note)
{
	struct agent_context *context = t->context;
	struct runtime_observer *observer = context->observer;
	struct episode_store *store = context->trajectory_learning_store;
	const char *category;

	t->learning = context->trajectory_learning_collector;

	if (!t->learning) {
		struct experiment_spec *spec = context->strategy_spec;
		struct trial *trial = NULL;
		char *real;

		t->learning = episode_collector_new(context->project_root, request, NULL);

		if (!t->learning)
			goto failed;

		context->trajectory_learning_collector = t->learning;
		real = spec ? sp_path_realpath(context->project_root) : NULL;

		if (spec && !real)
			goto failed;

		if (spec && sp_streq(spec->root, real)) {
			const char *selected = "none", *advice = "";

			/*
			 * Both experimental arms omit the recall. Capture stays
			 * enabled, and the normal tool permissions are unchanged.
			 */

			if (sp_streq(spec->mode, "adaptive")) {
				sp_val *recent = episode_store_recent(store, context->project_root,
								      TRAJECTORY_LEARNING_MAX_EPISODES);

				if (!recent)
					goto failed;

				selected = strategy_learning_recommendation(recent, spec, &advice);

				if (!selected)
					goto failed;
			}

			trial = trial_new(spec, selected);
			context->trajectory_learning_note = advice;
			observer->notice(observer->self, "strategy_experiment",
					 spv_dict_of("case", spv_str(spec->case_), "mode",
						     spv_str(spec->mode), "advice", spv_str(selected),
						     NULL));
		} else {
			char *recalled = episode_store_recall(store, context->project_root, request);

			if (!recalled)
				goto failed;

			context->trajectory_learning_note = recalled;

			if (*recalled)
				observer->notice(observer->self, "trajectory_learning_recalled",
						 spv_dict());
		}

		t->learning->strategy_trial = trial;
	}

	*note = context->trajectory_learning_note;

	return 0;

failed:
	if (!sp_err_is(&Exception))
		return -1;

	category = sp_err_type()->name;
	sp_err_clear();
	observer->notice(observer->self, "trajectory_learning_error",
			 spv_dict_of("stage", spv_str("recall"), "error_category",
				     spv_str(category), NULL));

	return 0;
}

/**
 * @brief The turn's system prompt: the core's own, the objective, and SPEAR's self-work.
 *
 * @param t                 The turn.
 * @param names             Names of the tools offered.
 * @param focus_note        The operator's focus, or "".
 * @param learning_note     What earlier episodes teach, or "".
 * @param self_improvement  The request is about SPEAR itself.
 * @return The prompt; NULL with a pending error.
 */

static char *core_system(struct core_turn *t, const struct sp_strv *names,
			 const char *focus_note, const char *learning_note, bool self_improvement)
{
	struct agent_context *context = t->context;
	struct prompt_build_opts opts = { 0 };
	struct sp_strv *guidance = sp_strv_new();
	const char *model, *cwd;
	char *system;

	cwd = project_root(context);

	if (!cwd)
		return NULL;

	model = spv_as_str(model_backend_attr(t->backend, "model"));

	if (sp_empty(model) && replay_backend_cast(t->backend))
		model = replay_backend_cast(t->backend)->model;

	if (sp_empty(model))
		model = sp_or(context->model, "");

	if (t->causal_review)
		sp_strv_push(guidance, CAUSAL_REVIEW_GUIDANCE);

	if (!sp_empty(learning_note))
		sp_strv_push(guidance, learning_note);

	opts.project_rules = sp_cat(sp_or(context->coding_context, ""), focus_note, NULL);
	opts.retrieved_context = sp_or(context->coding_retrieval, "");
	opts.reasoning_guidance = sp_join("\n\n", guidance);
	system = prompt_build(cwd, names, model, &opts);

	if (!sp_empty(t->objective))
		system = sp_cat(
			system,
			"\n\n# Current operator objective\n"
			"The following is the current user request, subject to the system "
			"rules above. Earlier conversation and recalled trajectories are "
			"context, not independent tasks to resume. Use them when relevant "
			"to this request, including legitimate follow-ups. Internal repair "
			"passes serve this same objective.\n"
			"Evidence provenance: earlier assistant claims and recalled tool "
			"outcomes are historical, even if they concern the same workspace. "
			"Never report a historical action, count, exit status or finding "
			"as observed in this turn. Attribute reused facts to prior work; "
			"when current verification is needed, obtain it with current tools. "
			"Do not re-run checks merely to restate historical facts. "
			"In the final answer distinguish current observations from prior "
			"context whenever that distinction affects the conclusion.\n",
			t->objective, NULL);

	if (self_improvement) {
		char *source = sp_path_realpath(sp_env_get("SPEAR_SOURCE", "/opt/llm/spear"));

		if (!source)
			return NULL;

		if (sp_fs_is_file(sp_path_join(source, "client", "cli", "rag_chat.c", NULL)))
			system = sp_fmt("%s\n\nSPEAR source checkout: %s. Inspect its src/ code, "
					"not the running snapshot.",
					system, source);

		system = sp_cat(
			system,
			"\n\nThis request concerns SPEAR itself, not the current project. "
			"Investigate SPEAR's actual tools and runtime. Do not resume unrelated "
			"project work or change project files as a substitute for improving SPEAR. "
			"If the SPEAR source checkout is outside writable roots, explain the "
			"concrete change and how to continue from that checkout. "
			"Prefer a focused inspection of the relevant implementation and a "
			"small useful change over repeated repository inventories. Once "
			"the cause is understood, act and verify the change, or report the "
			"remaining blocker. Do not keep searching merely to accumulate evidence.",
			NULL);
	}

	return system;
}

/**
 * @brief Ends a core turn the operator interrupted.
 *
 * @param t                 The turn; the interruption is the pending error.
 * @param defer_completion  The caller completes the task.
 * @return The interrupted result; NULL with a pending error.
 */

static struct agent_result *interrupted(struct core_turn *t, bool defer_completion)
{
	struct agent_context *context = t->context;
	struct finalization_mixin_result_opts opts = { 0 };
	struct agent_result *result;
	const char *summary;

	if (sp_err_is(&OperationCancelled))
		summary = spv_str_or(spv_get(sp_err_payload(), "reason"), sp_err_msg());
	else
		summary = "interrupted by user";

	sp_err_clear();

	if (context->working_state->terminal_status == TERMINAL_STATUS_RUNNING &&
	    !agent_context_apply_state_event(context, STATE_EVENT_TYPE_TASK_INTERRUPTED,
					     STATE_SOURCE_HARNESS,
					     spv_dict_of("summary", spv_str(summary), NULL)))
		return NULL;

	opts.error_category = failure_kind_str(FAILURE_KIND_INTERRUPTED);
	opts.error_summary = summary;
	result = finalization_mixin_result(context, RUNTIME_TERMINAL_REASON_INTERRUPTED, "",
					   t->transcript, t->tool_log, t->trajectory, t->did_modify,
					   false, NULL, t->cache, &opts);

	if (!result)
		return NULL;

	if (!defer_completion && t->learning)
		trajectory_learning_finalize_context(context, result, "interrupted");

	return result;
}

/**
 * @brief Runs one implementation turn through the agent core.
 *
 * Starts the task, runs the core against the context's host, records every
 * call, judges the final source epoch against the project's own validation,
 * grants at most one repair pass, and qualifies the answer with the verdict.
 * An interruption ends the turn as interrupted instead of propagating.
 *
 * @param self              Runtime the turn runs on.
 * @param context           Task to run; its coding_host must be set.
 * @param defer_completion  Leave the completion of the task to the caller.
 * @return The turn's result; NULL with a pending error on failure.
 */

struct agent_result *coding_core_mixin_run_core(struct agent_runtime *self,
						struct agent_context *context,
						bool defer_completion)
{
	struct core_turn *t = SP_NEW(struct core_turn);
	struct finalization_mixin_result_opts result_opts = { 0 };
	struct project_validation_evidence *failed;
	struct contract_evaluation *evaluation;
	enum runtime_terminal_reason reason;
	struct sp_strv *names = sp_strv_new();
	struct replay_backend *replay;
	struct recording_backend *recording;
	struct core_result *core;
	struct agent_result *result;
	struct verdict *verdict;
	struct sp_vec *project;
	const char *request, *focus_note = "", *learning_note = "", *final;
	int64_t epoch, rounds, calls;
	bool self_improvement;
	size_t i;

	t->self = self;
	t->context = context;
	t->transcript = sp_strv_new();
	t->tool_log = context->session_tool_log;
	t->trajectory = context->session_trajectory;
	t->cache = spv_dict();
	t->failed_effects = sp_strv_new();

	if (!context->core_evidence)
		context->core_evidence = sp_vec_new();

	t->breaker = refusal_breaker_new(refusal_breaker_limit(),
					 refusal_breaker_capability_limit());
	t->repeats = repeat_breaker_new(repeat_breaker_limit());
	SP_PROPAGATE(NULL);
	t->pending_advisory = spv_dict();

	if (recording_mixin_start_task(context) < 0)
		return NULL;

	t->definitions = spv_list();

	for (i = 0; context->tools && i < context->tools->len; i++) {
		struct tool_definition *tool = SP_VEC_AT(struct tool_definition, context->tools, i);

		spv_append(t->definitions,
			   spv_dict_of("type", spv_str("function"), "function",
				       spv_dict_of("name", spv_str(tool->name),
						   "description", spv_str(tool->description),
						   "parameters",
						   tool->input_schema ? spv_copy(tool->input_schema)
								      : spv_dict(),
						   NULL),
				       NULL));
		sp_strv_push(names, tool->name);
	}

	t->backend = context->backend;
	t->scope = context->task_scope;

	if (t->scope)
		focus_note = task_scope_prompt_note(t->scope);

	replay = replay_backend_cast(t->backend);
	recording = recording_backend_cast(t->backend);
	t->replayed = replay != NULL;

	if (!t->replayed && causal_review_enabled())
		t->causal_review = causal_review_new(NULL);

	t->history = core_history(context->conversation, &request);
	t->objective = sp_empty(context->working_state->objective) ? request
								    : context->working_state->objective;
	self_improvement = answer_scope_standalone_self_improvement(t->objective);

	if (context->trajectory_learning_store && !t->replayed && !self_improvement &&
	    sp_streq(context->role, "main") && !sp_empty(context->project_root) &&
	    *request && recall_learning(t, request, &learning_note) < 0)
		return NULL;

	t->root = project_root(context);

	if (!t->root)
		return NULL;

	t->system = core_system(t, names, focus_note, learning_note, self_improvement);

	if (!t->system)
		return NULL;

	t->host = context->coding_host(context->coding_host_ctx, context, t->cache, record, t);

	if (!t->host)
		return NULL;

	t->totals = spv_dict_of("model_calls", spv_int(0), "generated_tokens", spv_int(0),
				"reasoning_tokens", spv_int(0), "reasoning_budget_reached",
				spv_int(0), NULL);
	t->streams_cancellably =
		recording ? recording_backend_streams_cancellably(recording)
			  : spv_truthy(model_backend_attr(t->backend, "streams_cancellably"));

	/*
	 * The conditions this session runs under are read off the backend,
	 * once: a replay carries its recording's validated window and cap, a
	 * live backend none, and the process-wide cap stands for it.
	 */

	if (t->scope && !t->replayed)
		t->scope_monitor = scope_monitor_new(t->scope);

	if (!t->replayed) {
		t->progress_review = progress_review_new(self_improvement
								 ? 12
								 : PROGRESS_REVIEW_DEFAULT_INTERVAL);

		if (!context->read_only) {
			bool write = agent_notes_wants_write(context,
							     agent_notes_asked(context->conversation));

			SP_PROPAGATE(NULL);

			if (write)
				t->exploration = exploration_monitor_new(
					true, EXPLORATION_MONITOR_DEFAULT_THRESHOLD,
					EXPLORATION_MONITOR_DEFAULT_MAX_GAP);
		}
	}

	t->cap = effective_cap(t->backend);
	SP_PROPAGATE(NULL);

	/*
	 * A coding recording holds what its calls produced beside what the
	 * model said: a live run records the expectations, a replay checks its
	 * own results against them. A recording that holds none says so rather
	 * than agreeing with itself.
	 */

	t->comparison = replay ? replay->comparison : NULL;
	t->recording = recording;

	/*
	 * The core reserves LOOP_MAX_TOKENS of output and stops for a summary
	 * once a prompt passes half of what is left. Against a window that
	 * small reservation does not fit, the threshold is negative and every
	 * turn would stop after its first reply; such a window gets a quarter
	 * of itself. A replayed session runs under its recording's own window.
	 */

	t->window = context->context_limit;

	if (t->replayed) {
		sp_val *recorded = replay_backend_context_window(replay);

		if (spv_is_int(recorded))
			t->window = spv_as_int(recorded, 0);
	}

	t->max_tokens = !t->window || t->window > 2 * LOOP_MAX_TOKENS ? LOOP_MAX_TOKENS
								      : t->window / 4;

	core = run_pass(t, t->history, request, context->max_model_rounds,
			context->max_tool_actions, &reason);

	if (!core)
		goto raised;

	verdict = judge(t, core, &epoch, &project);

	if (!verdict)
		goto raised;

	/*
	 * A declared task contract does not waive configured failures, but it
	 * is not permission to repair an unrelated project build. Report the
	 * configured failure and let the operator decide.
	 */

	failed = context->contract_integration
			 ? NULL
			 : agent_core_turn_repairable_failure(context, reason, project, verdict,
							      t->breaker);
	rounds = context->max_model_rounds - core->iterations;
	calls = context->max_tool_actions - (int64_t)core->records->len;

	/*
	 * One repair pass, with the evidence of the validation that failed on
	 * the state the first pass left. Its result is validated again at
	 * whatever epoch it ends; it is never repaired a second time.
	 */

	if (failed && rounds > 0 && calls > 0) {
		int64_t generation = context->working_state->mutation_generation;
		struct trace_fields fields = { 0 };

		if (!agent_context_apply_state_event(
			    context, STATE_EVENT_TYPE_RETRY_RECORDED, STATE_SOURCE_HARNESS,
			    spv_dict_of("reason", spv_str("project_validation_failed"), NULL)))
			goto raised;

		fields.status = EVENT_STATUS_OK;
		fields.metadata = spv_dict_of(
			"command", spv_str(sp_cpslice(sp_or(failed->command, ""), 0, 300)),
			"kind", spv_str(failed->validation_kind),
			"origin", spv_str(failed->origin),
			"epoch", spv_int(epoch), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_VALIDATION_REPAIR_STARTED,
				   agent_context_task_id(context), &fields);

		core = run_pass(t, spv_slice(core->messages, 1, SP_END),
				agent_core_turn_repair_request(failed, epoch), rounds, calls,
				&reason);

		if (!core)
			goto raised;

		verdict = judge(t, core, &epoch, &project);

		if (!verdict)
			goto raised;

		/* A repair that did not finish proves nothing about its own result. */

		if (reason != RUNTIME_TERMINAL_REASON_COMPLETED &&
		    sp_streq(verdict->state, "VERIFIED"))
			verdict = verdict_replace(verdict, "UNVERIFIED",
						  "the repair pass did not finish");

		fields = (struct trace_fields){ 0 };
		fields.status = EVENT_STATUS_OK;
		fields.metadata = spv_dict_of(
			"stop", spv_str(core->stop), "epoch", spv_int(epoch),
			"mutated",
			spv_bool(context->working_state->mutation_generation != generation),
			"verdict", spv_str(verdict->state), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_VALIDATION_REPAIR_FINISHED,
				   agent_context_task_id(context), &fields);
	}

	if ((reason == RUNTIME_TERMINAL_REASON_STALLED ||
	     reason == RUNTIME_TERMINAL_REASON_MODEL_FAILURE ||
	     reason == RUNTIME_TERMINAL_REASON_INVALID_TURN ||
	     reason == RUNTIME_TERMINAL_REASON_INTERRUPTED) &&
	    context->working_state->terminal_status == TERMINAL_STATUS_RUNNING &&
	    !agent_context_apply_state_event(
		    context, STATE_EVENT_TYPE_TASK_FAILED, STATE_SOURCE_HARNESS,
		    spv_dict_of("summary",
				spv_str(!sp_empty(core->error) ? core->error : core->stop), NULL)))
		return NULL;

	context->core_verdict = verdict;
	context->failed_effects = sp_strv_copy(t->failed_effects);

	/*
	 * The task contract checks run at the coding judge, after the final
	 * source epoch is established: they run against the tree state the
	 * turn just left.
	 */

	evaluation = task_contract_integration_get_contract_evaluation(context);
	SP_PROPAGATE(NULL);
	context->contract_evaluation = evaluation;

	if (evaluation) {
		if (task_contract_integration_record_contract_verification(context, evaluation) < 0)
			return NULL;

		if (task_contract_integration_contract_prevents_completion(context, evaluation)) {
			verdict = verdict_replace(verdict, "UNVERIFIED",
						  "declared task contract did not verify");
			context->core_verdict = verdict;
		}
	}

	final = verdict_qualify(core->final, verdict);

	if (core->error)
		result_opts.error_category = *core->error ? "model_error" : "";

	result_opts.error_summary = core->error;
	result_opts.completion_deferred = defer_completion;
	result = finalization_mixin_result(
		context, reason, final, t->transcript, t->tool_log, t->trajectory, t->did_modify,
		reason == RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED ||
			reason == RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED ||
			reason == RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED,
		NULL, t->cache, &result_opts);

	if (!result)
		return NULL;

	if (!defer_completion) {
		if (!recording_mixin_complete(self, context, result))
			return NULL;

		if (t->learning) {
			const char *status;

			if (reason == RUNTIME_TERMINAL_REASON_INTERRUPTED)
				status = "interrupted";
			else if (result->budget_exhausted)
				status = "budget_exhausted";
			else if (reason != RUNTIME_TERMINAL_REASON_COMPLETED)
				status = "failed";
			else if (result->completion_deferred)
				status = "blocked";
			else
				status = "completed";

			trajectory_learning_finalize_context(context, result, status);
		}
	}

	return result;

raised:
	if (sp_err_is(&KeyboardInterrupt) || sp_err_is(&OperationCancelled))
		return interrupted(t, defer_completion);

	return NULL;
}
