/* SPDX-License-Identifier: MIT */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * agent/tool_guardrails.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Tool-call loop guardrails: a controller without side effects that tracks
 * the tool calls of one turn and returns decisions.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its agent/tool_guardrails module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged; safe_json_loads, a helper of its utils module, lives here too.
 * Copyright (c) 2025 Nous Research. MIT License -- see THIRD_PARTY_NOTICES.md
 * at the repository root.
 */

#include <client/agent/hermes/tool_guardrails.h>

#include <client/agent/hermes/tool_result_classification.h>
#include <common/sp_hash.h>

/* Characters of the canonical arguments a reference stub carries. */

#define RESULT_STUB_ARGS_PREVIEW_CHARS 120

/* Per-turn caps on runaway-prone calls; a single turn needing more is pathological. */

#define DEFAULT_MAX_WEB_SEARCHES_PER_TURN 50
#define DEFAULT_MAX_SUBAGENTS_PER_TURN 50

static bool is_non_interactive_platform(const char *platform);
static const char *tool_failure_recovery_hint(const char *tool_name, int64_t count);
static const sp_val *coerce_args(const sp_val *args);
static const char *result_hash(const char *result);
static bool as_bool(const sp_val *value, bool dflt);
static int64_t positive_int(const sp_val *value, int64_t dflt);
static int64_t non_negative_int(const sp_val *value, int64_t dflt);
static int64_t subagent_spawn_count(const sp_val *args);
static const char *sha256(const char *value);

/**
 * @brief Parses JSON without failing.
 *
 * @param text  JSON text; may be NULL.
 * @param dflt  Value returned when the text does not parse.
 * @return The parsed value (a JSON null gives None), or dflt.
 */

sp_val *tool_guardrails_safe_json_loads(const char *text, sp_val *dflt)
{
	sp_val *v;

	if (!text)
		return dflt;

	v = sp_json_loads(text);
	if (sp_err()) {
		if (sp_err_is(&JSONDecodeError) || sp_err_is(&TypeError) ||
		    sp_err_is(&ValueError)) {
			sp_err_clear();

			return dflt;
		}

		return NULL;
	}

	return v;
}

/**
 * @brief Parses JSON for a classification, any failure reading as None.
 *
 * @param text  JSON text; may be NULL.
 * @return The parsed value; NULL for a JSON null or text that does not parse.
 */

static sp_val *loads_or_none(const char *text)
{
	sp_val *v = tool_guardrails_safe_json_loads(text, NULL);

	if (sp_err())
		sp_err_clear();

	return v;
}

/**
 * @brief The read-only tools whose repeated identical result is no progress.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_idempotent_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("read_file", "search_files", "web_search", "web_extract",
				  "session_search", "skill_view", "skills_list",
				  "browser_snapshot", "browser_console", "browser_get_images",
				  "mcp_filesystem_read_file", "mcp_filesystem_read_text_file",
				  "mcp_filesystem_read_multiple_files",
				  "mcp_filesystem_list_directory",
				  "mcp_filesystem_list_directory_with_sizes",
				  "mcp_filesystem_directory_tree", "mcp_filesystem_get_file_info",
				  "mcp_filesystem_search_files", NULL);

	return names;
}

/**
 * @brief The tools that change state; never treated as idempotent.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_mutating_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("terminal", "execute_code", "write_file", "patch", "todo_list",
				  "memory", "skill_manage", "browser_click", "browser_type",
				  "browser_press", "browser_scroll", "browser_navigate",
				  "send_message", "cronjob_manage", "delegate_task",
				  "process_manage", NULL);

	return names;
}

/**
 * @brief The tools that are legitimately called again with the same arguments.
 *
 * Background-process management: an unchanged answer is a normal poll.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_stall_guard_repeatable_tools(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("process_manage", NULL);

	return names;
}

/**
 * @brief The tools whose failure is an ordinary outcome of legitimate work.
 *
 * A red test run, a failing build during a fix loop, a page that times out.
 * The count of failures of different commands never halts them.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_failure_tolerant_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("terminal", "execute_code", "process_manage", "process",
				  "browser_navigate", "web_extract", NULL);

	return names;
}

/**
 * @brief The tools whose success makes the next identical retry a new attempt.
 *
 * @return The set, which must not be modified.
 */

const struct sp_set *tool_guardrails_progress_reset_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("write_file", "patch", "terminal", "execute_code",
				  "browser_click", "browser_type", "browser_press",
				  "browser_navigate", "process_manage", "process", "delegate_task",
				  "send_message", "cronjob", "cronjob_manage", "todo", "todo_list",
				  "memory", "skill_manage", NULL);

	return names;
}

/**
 * @brief Whether a tool is exempt from the identical-call loop notice.
 *
 * The tools of tool_guardrails_stall_guard_repeatable_tools() and the pollers
 * named by convention, whose name ends with "_get_result" or "_poll".
 *
 * @param tool_name  Name of the tool.
 * @return true for a tool that may be repeated unchanged.
 */

bool tool_guardrails_is_stall_guard_repeatable(const char *tool_name)
{
	if (sp_set_has(tool_guardrails_stall_guard_repeatable_tools(), tool_name))
		return true;

	return sp_endswith(tool_name, "_get_result") || sp_endswith(tool_name, "_poll");
}

/**
 * @brief Creates the thresholds with their defaults.
 *
 * @return The configuration.
 */

struct tool_call_guardrail_config *tool_call_guardrail_config_new(void)
{
	struct tool_call_guardrail_config *cfg = SP_NEW(struct tool_call_guardrail_config);

	cfg->warnings_enabled = true;
	cfg->hard_stop_enabled = false;
	cfg->non_interactive_hard_stop_enabled = true;
	cfg->exact_failure_warn_after = 2;
	cfg->exact_failure_block_after = 5;
	cfg->same_tool_failure_warn_after = 3;
	cfg->same_tool_failure_halt_after = 8;
	cfg->no_progress_warn_after = 2;
	cfg->no_progress_block_after = 5;
	cfg->idempotent_tools = tool_guardrails_idempotent_tool_names();
	cfg->mutating_tools = tool_guardrails_mutating_tool_names();
	cfg->loop_caps = loop_cap_config_new();

	return cfg;
}

/**
 * @brief A threshold read from a sub-dict first, then from a flat key.
 *
 * A key present in the sub-dict wins even when its value is None.
 *
 * @param sub       The "warn_after" or "hard_stop_after" dict.
 * @param key       Key in sub.
 * @param data      The whole section.
 * @param flat_key  Key in data used when sub lacks key.
 * @return The value; NULL for None.
 */

static const sp_val *threshold_value(const sp_val *sub, const char *key, const sp_val *data,
				     const char *flat_key)
{
	if (spv_has(sub, key))
		return spv_get(sub, key);

	return spv_get(data, flat_key);
}

/**
 * @brief Builds the thresholds from the "tool_loop_guardrails" configuration section.
 *
 * Thresholds are read from the "warn_after" and "hard_stop_after" sub-dicts
 * (keys "exact_failure", "same_tool_failure", "idempotent_no_progress"), then
 * from the flat keys named as the fields; a value below 1 keeps the default.
 * On a platform that is neither interactive ("cli", "tui", "desktop", "acp")
 * nor a supervised task loop ("subagent", "api_server"), hard stops are
 * forced on unless non_interactive_hard_stop_enabled is false.
 *
 * @param data      The section; anything but a dict gives the defaults.
 * @param platform  Name of the platform the session runs on; may be NULL.
 * @return The configuration.
 */

struct tool_call_guardrail_config *tool_call_guardrail_config_from_mapping(const sp_val *data,
									    const char *platform)
{
	struct tool_call_guardrail_config *defaults = tool_call_guardrail_config_new();
	struct tool_call_guardrail_config *cfg = tool_call_guardrail_config_new();
	const sp_val *warn_after, *hard_stop_after;
	bool hard_stop_enabled, non_interactive;

	if (!spv_is_dict(data))
		data = spv_dict();

	warn_after = spv_get(data, "warn_after");
	if (!spv_is_dict(warn_after))
		warn_after = spv_dict();
	hard_stop_after = spv_get(data, "hard_stop_after");
	if (!spv_is_dict(hard_stop_after))
		hard_stop_after = spv_dict();

	hard_stop_enabled = as_bool(spv_get(data, "hard_stop_enabled"),
				    defaults->hard_stop_enabled);
	non_interactive = as_bool(spv_get(data, "non_interactive_hard_stop_enabled"),
				  defaults->non_interactive_hard_stop_enabled);
	if (is_non_interactive_platform(platform) && non_interactive)
		hard_stop_enabled = true;

	cfg->warnings_enabled = as_bool(spv_get(data, "warnings_enabled"),
					defaults->warnings_enabled);
	cfg->hard_stop_enabled = hard_stop_enabled;
	cfg->non_interactive_hard_stop_enabled = non_interactive;
	cfg->exact_failure_warn_after =
		positive_int(threshold_value(warn_after, "exact_failure", data,
					     "exact_failure_warn_after"),
			     defaults->exact_failure_warn_after);
	cfg->same_tool_failure_warn_after =
		positive_int(threshold_value(warn_after, "same_tool_failure", data,
					     "same_tool_failure_warn_after"),
			     defaults->same_tool_failure_warn_after);
	cfg->no_progress_warn_after =
		positive_int(threshold_value(warn_after, "idempotent_no_progress", data,
					     "no_progress_warn_after"),
			     defaults->no_progress_warn_after);
	cfg->exact_failure_block_after =
		positive_int(threshold_value(hard_stop_after, "exact_failure", data,
					     "exact_failure_block_after"),
			     defaults->exact_failure_block_after);
	cfg->same_tool_failure_halt_after =
		positive_int(threshold_value(hard_stop_after, "same_tool_failure", data,
					     "same_tool_failure_halt_after"),
			     defaults->same_tool_failure_halt_after);
	cfg->no_progress_block_after =
		positive_int(threshold_value(hard_stop_after, "idempotent_no_progress", data,
					     "no_progress_block_after"),
			     defaults->no_progress_block_after);
	cfg->loop_caps = loop_cap_config_from_mapping(spv_get(data, "loop_caps"));

	return cfg;
}

/**
 * @brief Creates the caps with their defaults.
 *
 * @return The caps.
 */

struct loop_cap_config *loop_cap_config_new(void)
{
	struct loop_cap_config *caps = SP_NEW(struct loop_cap_config);

	caps->max_web_searches = DEFAULT_MAX_WEB_SEARCHES_PER_TURN;
	caps->max_subagents = DEFAULT_MAX_SUBAGENTS_PER_TURN;

	return caps;
}

/**
 * @brief Builds the caps from the "loop_caps" section of the configuration.
 *
 * A key that is absent, negative or not a number keeps its default; 0 is
 * valid and disables the cap.
 *
 * @param data  The section; anything but a dict gives the defaults.
 * @return The caps.
 */

struct loop_cap_config *loop_cap_config_from_mapping(const sp_val *data)
{
	struct loop_cap_config *defaults, *caps;

	if (!spv_is_dict(data))
		return loop_cap_config_new();

	defaults = loop_cap_config_new();
	caps = loop_cap_config_new();
	caps->max_web_searches = non_negative_int(spv_get(data, "max_web_searches"),
						  defaults->max_web_searches);
	caps->max_subagents = non_negative_int(spv_get(data, "max_subagents"),
					       defaults->max_subagents);

	return caps;
}

/**
 * @brief Whether a session runs unattended (gateway, cron), where loops go unnoticed.
 *
 * Interactive platforms and supervised task loops (a subagent stopped by its
 * parent, an API run with a live client) are not.
 *
 * @param platform  Name of the platform; may be NULL.
 * @return true for an unattended platform.
 */

static bool is_non_interactive_platform(const char *platform)
{
	static const char *const attended[] = { "cli", "tui", "desktop", "acp",
						"subagent", "api_server" };
	const char *key;
	size_t i;

	if (!platform || sp_empty(sp_strip(platform)))
		return false;

	key = sp_lower(sp_strip(platform));
	for (i = 0; i < SP_ARRAY_LEN(attended); i++) {
		if (sp_streq(key, attended[i]))
			return false;
	}

	return true;
}

/**
 * @brief Creates an observation with neither notice nor stub.
 *
 * @return The observation.
 */

struct identical_call_observation *identical_call_observation_new(void)
{
	return SP_NEW(struct identical_call_observation);
}

/**
 * @brief Creates a signature from its two fields.
 *
 * @param tool_name  Name of the tool.
 * @param args_hash  Hash of its canonical arguments.
 * @return The signature.
 */

struct tool_call_signature *tool_call_signature_new(const char *tool_name,
						    const char *args_hash)
{
	struct tool_call_signature *sig = SP_NEW(struct tool_call_signature);

	sig->tool_name = tool_name;
	sig->args_hash = args_hash;

	return sig;
}

/**
 * @brief Computes the signature of a call.
 *
 * @param tool_name  Name of the tool.
 * @param args       Parsed arguments; None reads as an empty dict.
 * @return The signature; NULL with a pending error on failure.
 * @exception TypeError when args is neither None, an empty value nor a dict.
 */

struct tool_call_signature *tool_call_signature_from_call(const char *tool_name,
							  const sp_val *args)
{
	char *canonical;

	canonical = tool_guardrails_canonical_tool_args(spv_truthy(args) ? args : spv_dict());
	if (!canonical)
		return NULL;

	return tool_call_signature_new(tool_name, sha256(canonical));
}

/**
 * @brief The signature as public metadata, without the argument values.
 *
 * @param self  The signature.
 * @return A dict with "tool_name" and "args_hash".
 */

sp_val *tool_call_signature_to_metadata(const struct tool_call_signature *self)
{
	return spv_dict_of("tool_name", spv_str(self->tool_name), "args_hash",
			   spv_str(self->args_hash), NULL);
}

/**
 * @brief Whether two signatures name the same call.
 *
 * @param a  A signature, or NULL.
 * @param b  A signature, or NULL.
 * @return true when both fields are equal, or both signatures are NULL.
 */

bool tool_call_signature_eq(const struct tool_call_signature *a,
			    const struct tool_call_signature *b)
{
	if (!a || !b)
		return a == b;

	return sp_streq(a->tool_name, b->tool_name) && sp_streq(a->args_hash, b->args_hash);
}

/**
 * @brief Key of a signature in the controller's dicts.
 *
 * @param sig  The signature.
 * @return The tool name and the hash, separated by a newline.
 */

static const char *signature_key(const struct tool_call_signature *sig)
{
	return sp_fmt("%s\n%s", sig->tool_name, sig->args_hash);
}

/**
 * @brief Creates a decision that allows the call, with the default fields.
 *
 * @return The decision.
 */

struct tool_guardrail_decision *tool_guardrail_decision_new(void)
{
	struct tool_guardrail_decision *d = SP_NEW(struct tool_guardrail_decision);

	d->action = "allow";
	d->code = "allow";
	d->message = "";
	d->tool_name = "";

	return d;
}

/**
 * @brief Creates a decision with every field given.
 *
 * @param action     "allow", "warn", "block" or "halt".
 * @param code       Reason of the decision.
 * @param message    Guidance for the model.
 * @param tool_name  Name of the tool.
 * @param count      Occurrences that led to the decision.
 * @param signature  Signature of the call; may be NULL.
 * @return The decision.
 */

static struct tool_guardrail_decision *decision_of(const char *action, const char *code,
						   const char *message, const char *tool_name,
						   int64_t count,
						   struct tool_call_signature *signature)
{
	struct tool_guardrail_decision *d = tool_guardrail_decision_new();

	d->action = action;
	d->code = code;
	d->message = message;
	d->tool_name = tool_name;
	d->count = count;
	d->signature = signature;

	return d;
}

/**
 * @brief An "allow" decision for a call.
 *
 * @param tool_name  Name of the tool.
 * @param count      Occurrences counted so far.
 * @param signature  Signature of the call.
 * @return The decision.
 */

static struct tool_guardrail_decision *allow_decision(const char *tool_name, int64_t count,
						      struct tool_call_signature *signature)
{
	return decision_of("allow", "allow", "", tool_name, count, signature);
}

/**
 * @brief Whether the tool may run: the action is "allow" or "warn".
 *
 * @param self  The decision.
 * @return true when the call is not refused.
 */

bool tool_guardrail_decision_allows_execution(const struct tool_guardrail_decision *self)
{
	return sp_streq(self->action, "allow") || sp_streq(self->action, "warn");
}

/**
 * @brief Whether the turn must stop: the action is "block" or "halt".
 *
 * @param self  The decision.
 * @return true for a hard stop.
 */

bool tool_guardrail_decision_should_halt(const struct tool_guardrail_decision *self)
{
	return sp_streq(self->action, "block") || sp_streq(self->action, "halt");
}

/**
 * @brief The decision as metadata.
 *
 * @param self  The decision.
 * @return A dict with "action", "code", "message", "tool_name", "count" and,
 *         when there is a signature, "signature".
 */

sp_val *tool_guardrail_decision_to_metadata(const struct tool_guardrail_decision *self)
{
	sp_val *data = spv_dict_of("action", spv_str(self->action), "code", spv_str(self->code),
				   "message", spv_str(self->message), "tool_name",
				   spv_str(self->tool_name), "count", spv_int(self->count), NULL);

	if (self->signature)
		spv_set(data, "signature", tool_call_signature_to_metadata(self->signature));

	return data;
}

/**
 * @brief Name of the type of a value, as an error message shows it.
 *
 * @param v  The value.
 * @return "NoneType", "bool", "int", "float", "str", "list", "dict" or the
 *         tag of an opaque object.
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return sp_or(v->tag, "object");
	}
}

/**
 * @brief The canonical JSON of parsed tool arguments: sorted keys, compact.
 *
 * @param args  Parsed arguments.
 * @return The JSON text; NULL with a pending error on failure.
 * @exception TypeError when args is not a dict.
 */

char *tool_guardrails_canonical_tool_args(const sp_val *args)
{
	if (!spv_is_dict(args))
		return static_cast<char*>(sp_raise(&TypeError, "tool args must be a mapping, got %s", type_name(args)));

	return sp_json_dumps_ex(args, SP_JSON_UNICODE | SP_JSON_SORT_KEYS | SP_JSON_COMPACT |
				SP_JSON_DEFAULT_STR, -1);
}

/**
 * @brief Whether a value differs from 0, as a non-zero exit code does.
 *
 * @param v  The value; not None.
 * @return false for a number (or bool) equal to 0, true otherwise.
 */

static bool differs_from_zero(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		return v->u.b;
	case SPV_INT:
		return v->u.i != 0;
	case SPV_FLOAT:
		return v->u.f != 0.0;
	default:
		return true;
	}
}

/**
 * @brief Whether a value holds a text, as the membership test does.
 *
 * Substring for a string, item for a list, key for a dict; nothing else holds it.
 *
 * @param container  The value searched.
 * @param needle     Text looked for.
 * @return true when found.
 */

static bool holds_text(const sp_val *container, const char *needle)
{
	if (spv_is_str(container))
		return sp_contains(container->u.s, needle);
	if (spv_is_list(container) || spv_is_dict(container))
		return spv_contains_str(container, needle);

	return false;
}

/**
 * @brief Classifies a tool result as a failure, as the user-visible error tag does.
 *
 * A fallback for the callers that were not told whether the call failed. A
 * file mutation that landed is a success. For "terminal" only a non-zero
 * "exit_code" fails; "memory" fails when full; otherwise a result that
 * starts with "Error", or whose first 500 characters hold an "error" or
 * "failed" JSON key, fails.
 *
 * @param tool_name  Name of the tool that ran.
 * @param result     Its result text; NULL gives a success.
 * @param suffix     Receives the tag (" [exit 2]", " [full]", " [error]") or
 *                   "" for a success; may be NULL.
 * @return true when the result is a failure.
 */

bool tool_guardrails_classify_tool_failure(const char *tool_name, const char *result,
					    const char **suffix)
{
	const char *tag = "";
	bool failed = false;
	sp_val *data;
	char *lower;

	if (!result || tool_result_classification_file_mutation_result_landed(tool_name, result))
		goto out;

	if (sp_streq(tool_name, "terminal")) {
		sp_val *exit_code;

		data = loads_or_none(result);
		if (spv_is_dict(data)) {
			exit_code = spv_get(data, "exit_code");
			if (exit_code && !spv_is_none(exit_code) && differs_from_zero(exit_code)) {
				failed = true;
				tag = sp_fmt(" [exit %s]", spv_to_str(exit_code));
			}
		}
		goto out;
	}

	if (sp_streq(tool_name, "memory")) {
		data = loads_or_none(result);
		if (spv_is_dict(data)) {
			sp_val *success = spv_get(data, "success");
			sp_val *error = spv_has(data, "error") ? spv_get(data, "error") : spv_str("");

			if (spv_is_bool(success) && !success->u.b &&
			    holds_text(error, "exceed the limit")) {
				failed = true;
				tag = " [full]";
				goto out;
			}
		}
	}

	lower = sp_lower(sp_cpslice(result, 0, 500));
	if (sp_contains(lower, "\"error\"") || sp_contains(lower, "\"failed\"") ||
	    sp_startswith(result, "Error")) {
		failed = true;
		tag = " [error]";
	}

out:
	if (suffix)
		*suffix = tag;

	return failed;
}

/**
 * @brief Creates a controller, ready for a turn.
 *
 * @param config  Thresholds; NULL takes the defaults.
 * @return The controller.
 */

struct tool_call_guardrail_controller *
tool_call_guardrail_controller_new(struct tool_call_guardrail_config *config)
{
	struct tool_call_guardrail_controller *self =
		SP_NEW(struct tool_call_guardrail_controller);

	self->config = config ? config : tool_call_guardrail_config_new();
	tool_call_guardrail_controller_reset_for_turn(self);

	return self;
}

/**
 * @brief Forgets everything observed: counts, streak, halt decision and caps.
 *
 * Called at the start of every turn, which is what makes the limits apply
 * within one turn rather than over the session.
 *
 * @param self  The controller.
 */

void tool_call_guardrail_controller_reset_for_turn(struct tool_call_guardrail_controller *self)
{
	self->exact_failure_counts = spv_dict();
	self->same_tool_failure_counts = spv_dict();
	self->progress_since_failure = spv_dict();
	self->no_progress = spv_dict();
	self->halt_decision = NULL;

	/*
	 * The consecutive streak of identical calls with identical results: any
	 * other call or a changed result restarts it.
	 */

	self->identical_streak_sig = NULL;
	self->identical_streak_result_hash = "";
	self->identical_streak_count = 0;
	self->identical_streak_first_call_id = "";
	self->persisted_result_paths = spv_dict();
	self->turn_web_search_count = 0;
	self->turn_subagent_count = 0;
}

/**
 * @brief The blocking decision reached in this turn.
 *
 * @param self  The controller.
 * @return The last block or halt decision; NULL when there is none.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_halt_decision(const struct tool_call_guardrail_controller *self)
{
	return self->halt_decision;
}

static struct tool_guardrail_decision *
check_loop_cap(struct tool_call_guardrail_controller *self, const char *tool_name,
	       const sp_val *args, struct tool_call_signature *signature);
static bool is_idempotent(const struct tool_call_guardrail_controller *self,
			  const char *tool_name);
static const char *build_result_reference_stub(struct tool_call_guardrail_controller *self,
					       const char *tool_name, const sp_val *args);

/**
 * @brief Decides whether a call may run.
 *
 * The per-turn caps on web_search and on the subagents spawned by
 * delegate_task come first and count the call when they let it through.
 * With hard stops enabled, a call is then blocked when it already failed
 * exact_failure_block_after times with these arguments and nothing landed
 * since, or when an idempotent call already returned the same result
 * no_progress_block_after times.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool about to run.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @return An "allow" or a "block" decision, never NULL.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_before_call(struct tool_call_guardrail_controller *self,
					   const char *tool_name, const sp_val *args)
{
	struct tool_call_signature *signature;
	struct tool_guardrail_decision *decision;
	const char *key;
	int64_t exact_count;

	signature = tool_call_signature_from_call(tool_name, coerce_args(args));

	/* The caps apply whether hard stops are enabled or not. */

	decision = check_loop_cap(self, tool_name, coerce_args(args), signature);
	if (decision)
		return decision;

	if (!self->config->hard_stop_enabled)
		return allow_decision(tool_name, 0, signature);

	key = signature_key(signature);
	exact_count = spv_get_int(self->exact_failure_counts, key, 0);

	/* Something landed since this call last failed: let it run. */

	if (spv_truthy(spv_get(self->progress_since_failure, key)))
		exact_count = 0;
	if (exact_count >= self->config->exact_failure_block_after) {
		decision = decision_of(
			"block", "repeated_exact_failure_block",
			sp_fmt("Blocked %s: the same tool call failed %lld times with identical "
			       "arguments. Stop retrying it unchanged; change strategy or "
			       "explain the blocker.",
			       tool_name, (long long)exact_count),
			tool_name, exact_count, signature);
		self->halt_decision = decision;

		return decision;
	}

	if (is_idempotent(self, tool_name)) {
		sp_val *record = spv_get(self->no_progress, key);

		if (record) {
			int64_t repeat_count = spv_as_int(spv_at(record, 1), 0);

			if (repeat_count >= self->config->no_progress_block_after) {
				decision = decision_of(
					"block", "idempotent_no_progress_block",
					sp_fmt("Blocked %s: this read-only call returned the same "
					       "result %lld times. Stop repeating it unchanged; use "
					       "the result already provided or try a different query.",
					       tool_name, (long long)repeat_count),
					tool_name, repeat_count, signature);
				self->halt_decision = decision;

				return decision;
			}
		}
	}

	return allow_decision(tool_name, 0, signature);
}

/**
 * @brief Records the outcome of a call and decides what to tell the model.
 *
 * A failure counts for its exact arguments and for its tool; a mutation that
 * landed in between restarts the exact count, the retry being a new attempt.
 * A success clears the counts of the call, and an idempotent call that
 * returns the same result again counts as no progress. Gives a "halt" when
 * hard stops are enabled and a tool that is not failure tolerant failed
 * same_tool_failure_halt_after times, a "warn" from the warning thresholds
 * on, "allow" otherwise.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool that ran.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @param result     Its result text; may be NULL.
 * @param failed     Whether the call failed, as a bool value; None lets
 *                   tool_guardrails_classify_tool_failure() decide.
 * @return The decision, never NULL.
 */

struct tool_guardrail_decision *
tool_call_guardrail_controller_after_call(struct tool_call_guardrail_controller *self,
					  const char *tool_name, const sp_val *args,
					  const char *result, const sp_val *failed_val)
{
	struct tool_call_signature *signature;
	struct tool_guardrail_decision *decision;
	const char *key, *hash;
	sp_val *previous;
	int64_t repeat_count;
	bool failed;

	args = coerce_args(args);
	signature = tool_call_signature_from_call(tool_name, args);
	key = signature_key(signature);
	if (spv_is_none(failed_val))
		failed = tool_guardrails_classify_tool_failure(tool_name, result, NULL);
	else
		failed = spv_truthy(failed_val);

	if (failed) {
		int64_t exact_count, same_count;
		bool same_tool_halt_eligible;
		sp_val *progressed;

		/*
		 * An identical failure is a replay only when nothing landed in
		 * between; otherwise the retry is a new experiment.
		 */

		progressed = spv_pop_key(self->progress_since_failure, key);
		if (spv_truthy(progressed))
			spv_del(self->exact_failure_counts, key);
		exact_count = spv_get_int(self->exact_failure_counts, key, 0) + 1;
		spv_set_int(self->exact_failure_counts, key, exact_count);
		spv_del(self->no_progress, key);

		same_count = spv_get_int(self->same_tool_failure_counts, tool_name, 0) + 1;
		spv_set_int(self->same_tool_failure_counts, tool_name, same_count);

		/* A run of distinct red commands is diagnosis for these tools, not a loop. */

		same_tool_halt_eligible =
			!sp_set_has(tool_guardrails_failure_tolerant_tool_names(), tool_name);
		if (self->config->hard_stop_enabled && same_tool_halt_eligible &&
		    same_count >= self->config->same_tool_failure_halt_after) {
			decision = decision_of(
				"halt", "same_tool_failure_halt",
				sp_fmt("Stopped %s: it failed %lld times this turn. Stop retrying "
				       "the same failing tool path and choose a different approach.",
				       tool_name, (long long)same_count),
				tool_name, same_count, signature);
			self->halt_decision = decision;

			return decision;
		}

		if (self->config->warnings_enabled &&
		    exact_count >= self->config->exact_failure_warn_after)
			return decision_of(
				"warn", "repeated_exact_failure_warning",
				sp_fmt("%s has failed %lld times with identical arguments. This "
				       "looks like a loop; inspect the error and change strategy "
				       "instead of retrying it unchanged.",
				       tool_name, (long long)exact_count),
				tool_name, exact_count, signature);

		if (self->config->warnings_enabled &&
		    same_count >= self->config->same_tool_failure_warn_after)
			return decision_of("warn", "same_tool_failure_warning",
					   tool_failure_recovery_hint(tool_name, same_count),
					   tool_name, same_count, signature);

		return allow_decision(tool_name, exact_count, signature);
	}

	spv_del(self->exact_failure_counts, key);
	spv_del(self->same_tool_failure_counts, tool_name);

	/*
	 * A landed mutation is progress for every failing signature still
	 * counted: the next identical retry runs against changed state.
	 */

	if (sp_set_has(tool_guardrails_progress_reset_tool_names(), tool_name) ||
	    tool_result_classification_file_mutation_result_landed(tool_name, result)) {
		struct sp_strv *sigs = spv_keys(self->exact_failure_counts);
		size_t i;

		for (i = 0; i < sigs->len; i++)
			spv_set_bool(self->progress_since_failure, sigs->items[i], true);
		self->same_tool_failure_counts = spv_dict();
	}

	if (!is_idempotent(self, tool_name)) {
		spv_del(self->no_progress, key);

		return allow_decision(tool_name, 0, signature);
	}

	hash = result_hash(result);
	previous = spv_get(self->no_progress, key);
	repeat_count = 1;
	if (previous && sp_streq(spv_as_str(spv_at(previous, 0)), hash))
		repeat_count = spv_as_int(spv_at(previous, 1), 0) + 1;
	spv_set(self->no_progress, key, spv_list_of(2, spv_str(hash), spv_int(repeat_count)));

	if (self->config->warnings_enabled &&
	    repeat_count >= self->config->no_progress_warn_after)
		return decision_of(
			"warn", "idempotent_no_progress_warning",
			sp_fmt("%s returned the same result %lld times. Use the result already "
			       "provided or change the query instead of repeating it unchanged.",
			       tool_name, (long long)repeat_count),
			tool_name, repeat_count, signature);

	return allow_decision(tool_name, repeat_count, signature);
}

/**
 * @brief Whether a tool is read-only for the no-progress detection.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool.
 * @return true for an idempotent tool that is not also a mutating one.
 */

static bool is_idempotent(const struct tool_call_guardrail_controller *self,
			  const char *tool_name)
{
	if (sp_set_has(self->config->mutating_tools, tool_name))
		return false;

	return sp_set_has(self->config->idempotent_tools, tool_name);
}

/**
 * @brief Tracks the consecutive identical calls, for the loop notice only.
 *
 * tool_call_guardrail_controller_observe_call() without a call identifier
 * and for a call that did not fail.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool that ran.
 * @param args       Its parsed arguments; anything but a dict reads as {}.
 * @param result     Its result text; NULL never forms a streak.
 * @return The notice; NULL when there is none.
 */

const char *
tool_call_guardrail_controller_observe_identical_call(struct tool_call_guardrail_controller *self,
						      const char *tool_name, const sp_val *args,
						      const char *result)
{
	return tool_call_guardrail_controller_observe_call(self, tool_name, args, result, "",
							   false)->notice;
}

/**
 * @brief English ordinal suffix of a count.
 *
 * @param count  The count.
 * @return "st", "nd", "rd" or "th".
 */

static const char *ordinal_suffix(int64_t count)
{
	int64_t tens = count % 100;

	if (tens >= 11 && tens <= 13)
		return "th";

	switch (count % 10) {
	case 1:
		return "st";
	case 2:
		return "nd";
	case 3:
		return "rd";
	default:
		return "th";
	}
}

/**
 * @brief Tracks the consecutive identical calls: loop notice and duplicate stub.
 *
 * The streak is the run of calls with the same tool, the same canonical
 * arguments and the same result; any other call or a changed result restarts
 * it. From TOOL_GUARDRAILS_STALL_GUARD_IDENTICAL_CALL_THRESHOLD on, a tool
 * that is not repeatable gets the notice, and with hard stops enabled a
 * streak of no_progress_block_after sets the halt decision. From the second
 * call on, a result of TOOL_GUARDRAILS_IDENTICAL_RESULT_STUB_MIN_CHARS or
 * more that did not fail gets a stub that refers to the first one; pollers
 * are stubbed too. The call itself always ran: only what enters the context
 * is deduplicated.
 *
 * @param self          The controller.
 * @param tool_name     Name of the tool that ran.
 * @param args          Its parsed arguments; anything but a dict reads as {}.
 * @param result        Its result text; NULL (a result that is not a plain
 *                      string) never forms a streak.
 * @param tool_call_id  Identifier of the call; "" or NULL when unknown.
 * @param failed        Whether the call failed: a failure is never stubbed.
 * @return The observation, never NULL.
 */

struct identical_call_observation *
tool_call_guardrail_controller_observe_call(struct tool_call_guardrail_controller *self,
					    const char *tool_name, const sp_val *args,
					    const char *result, const char *tool_call_id,
					    bool failed)
{
	struct identical_call_observation *obs = identical_call_observation_new();
	struct tool_call_signature *signature;
	bool is_plain_str = result != NULL;
	const char *hash;
	int64_t count;

	signature = tool_call_signature_from_call(tool_name, coerce_args(args));
	hash = is_plain_str ? result_hash(result) : "";

	if (is_plain_str && tool_call_signature_eq(self->identical_streak_sig, signature) &&
	    sp_streq(self->identical_streak_result_hash, hash)) {
		self->identical_streak_count++;
	} else {
		/* A result that is not a plain string never forms a streak. */

		self->identical_streak_sig = is_plain_str ? signature : NULL;
		self->identical_streak_result_hash = hash;
		self->identical_streak_count = is_plain_str ? 1 : 0;
		self->identical_streak_first_call_id = sp_or(tool_call_id, "");
	}

	count = self->identical_streak_count;

	if (!tool_guardrails_is_stall_guard_repeatable(tool_name) &&
	    count >= TOOL_GUARDRAILS_STALL_GUARD_IDENTICAL_CALL_THRESHOLD) {
		obs->notice = sp_fmt("[hermes note: this is the %lld%s consecutive identical call "
				     "to %s with identical arguments returning the same result. "
				     "Do not repeat it — change arguments, use a different "
				     "tool, or proceed with what you have.]",
				     (long long)count, ordinal_suffix(count), tool_name);

		/*
		 * The no-progress block only covers idempotent tools; the
		 * streak is tool-agnostic, so it halts a replayed successful
		 * call of any tool that is not a poller.
		 */

		if (self->config->hard_stop_enabled &&
		    count >= self->config->no_progress_block_after && !self->halt_decision)
			self->halt_decision = decision_of(
				"halt", "identical_call_streak_halt",
				sp_fmt("Stopped %s: the same call with identical arguments returned "
				       "the same result %lld times in a row. Stop repeating it "
				       "unchanged; use the result already provided or change "
				       "strategy.",
				       tool_name, (long long)count),
				tool_name, count, signature);
	}

	if (is_plain_str && count >= 2 && !failed &&
	    sp_cplen(result) >= TOOL_GUARDRAILS_IDENTICAL_RESULT_STUB_MIN_CHARS)
		obs->stub = build_result_reference_stub(self, tool_name, args);

	return obs;
}

/**
 * @brief Remembers the file a result was persisted to, out of the context.
 *
 * A later stub that refers to this result then carries the path, so that the
 * reference cannot dangle. Ignored when either argument is empty.
 *
 * @param self          The controller.
 * @param tool_call_id  Identifier of the call whose result was persisted.
 * @param file_path     Path of the file.
 */

void tool_call_guardrail_controller_record_persisted_result(
	struct tool_call_guardrail_controller *self, const char *tool_call_id,
	const char *file_path)
{
	if (!sp_empty(tool_call_id) && !sp_empty(file_path))
		spv_set_str(self->persisted_result_paths, tool_call_id, file_path);
}

/**
 * @brief Builds the reference stub that replaces a byte-identical duplicate result.
 *
 * It names the tool and previews the canonical arguments, so that the model
 * still knows what the call was if compression later evicts the first result.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool.
 * @param args       Its parsed arguments.
 * @return The stub.
 */

static const char *build_result_reference_stub(struct tool_call_guardrail_controller *self,
					       const char *tool_name, const sp_val *args)
{
	const char *args_preview, *first_id, *ref, *spill_path;
	char *stub;

	args_preview = tool_guardrails_canonical_tool_args(coerce_args(args));
	if (!args_preview) {
		sp_err_clear();
		args_preview = "{}";
	}
	if (sp_cplen(args_preview) > RESULT_STUB_ARGS_PREVIEW_CHARS)
		args_preview = sp_cat(sp_cpslice(args_preview, 0, RESULT_STUB_ARGS_PREVIEW_CHARS),
				      "…", NULL);

	first_id = self->identical_streak_first_call_id;
	ref = !sp_empty(first_id) ? sp_fmt(" (tool_call_id %s)", first_id) : "";
	stub = sp_fmt("[hermes note: this result is byte-identical to the %s result earlier "
		      "this turn%s. Refer to that result; it has not changed. Args: %s]",
		      tool_name, ref, args_preview);

	spill_path = !sp_empty(first_id) ? spv_get_str(self->persisted_result_paths, first_id) :
					   NULL;
	if (!sp_empty(spill_path))
		stub = sp_fmt("%s\n[The referenced result was persisted to: %s — page "
			      "through it with read_file if you need the full content.]",
			      stub, spill_path);

	return stub;
}

/**
 * @brief Enforces and advances the per-turn runaway-loop counters.
 *
 * A cap of 0 disables its limit. A delegate_task control action (list,
 * steer, stop) spawns nothing and is never refused: steering or stopping the
 * children is what must still work once the cap is reached.
 *
 * @param self       The controller.
 * @param tool_name  Name of the tool about to run.
 * @param args       Its parsed arguments, a dict.
 * @param signature  Signature of the call.
 * @return A "block" decision when the cap is already reached; NULL after
 *         counting an allowed call.
 */

static struct tool_guardrail_decision *
check_loop_cap(struct tool_call_guardrail_controller *self, const char *tool_name,
	       const sp_val *args, struct tool_call_signature *signature)
{
	struct loop_cap_config *caps = self->config->loop_caps;
	struct tool_guardrail_decision *decision;
	int64_t cap, spawn_count;

	if (sp_streq(tool_name, "web_search")) {
		cap = caps->max_web_searches;
		if (cap && self->turn_web_search_count >= cap) {
			decision = decision_of(
				"block", "loop_web_search_cap",
				sp_fmt("Blocked web_search: this turn has already made %lld web "
				       "searches, the per-turn limit. This looks like a runaway "
				       "search loop. Work with the results you already have and "
				       "give the user your answer.",
				       (long long)cap),
				tool_name, self->turn_web_search_count, signature);
			self->halt_decision = decision;

			return decision;
		}
		self->turn_web_search_count++;

		return NULL;
	}

	if (sp_streq(tool_name, "delegate_task")) {
		cap = caps->max_subagents;
		if (!cap)
			return NULL;

		spawn_count = subagent_spawn_count(args);
		if (spawn_count == 0)
			return NULL;

		if (self->turn_subagent_count >= cap) {
			decision = decision_of(
				"block", "loop_subagent_cap",
				sp_fmt("Blocked delegate_task: this turn has already spawned %lld "
				       "subagents (limit %lld). This looks like a runaway "
				       "delegation loop. Finish the work with the results you have "
				       "and answer the user.",
				       (long long)self->turn_subagent_count, (long long)cap),
				tool_name, self->turn_subagent_count, signature);
			self->halt_decision = decision;

			return decision;
		}
		self->turn_subagent_count += spawn_count;

		return NULL;
	}

	return NULL;
}

/**
 * @brief The tool message content that stands for a blocked call.
 *
 * @param decision  The blocking decision.
 * @return JSON text with "error" (the message) and "guardrail" (the metadata).
 */

char *tool_guardrails_toolguard_synthetic_result(const struct tool_guardrail_decision *decision)
{
	sp_val *payload = spv_dict_of("error", spv_str(decision->message), "guardrail",
				      tool_guardrail_decision_to_metadata(decision), NULL);

	return sp_json_dumps_ex(payload, SP_JSON_UNICODE, -1);
}

/**
 * @brief Appends the guidance of a decision to a tool result.
 *
 * Only for a "warn" or a "halt" that carries a message.
 *
 * @param result    Content of the tool result; NULL reads as "".
 * @param decision  The decision.
 * @return The result followed by the bracketed guidance, or result itself.
 */

const char *
tool_guardrails_append_toolguard_guidance(const char *result,
					  const struct tool_guardrail_decision *decision)
{
	bool halt = sp_streq(decision->action, "halt");
	const char *label;

	if ((!halt && !sp_streq(decision->action, "warn")) || sp_empty(decision->message))
		return result;

	label = halt ? "Tool loop hard stop" : "Tool loop warning";

	return sp_fmt("%s\n\n[%s: %s; count=%lld; %s]", sp_or(result, ""), label, decision->code,
		      (long long)decision->count, decision->message);
}

/**
 * @brief Action-oriented guidance for recovering from repeated tool failures.
 *
 * @param tool_name  Name of the failing tool.
 * @param count      Failures of the tool this turn.
 * @return The guidance.
 */

static const char *tool_failure_recovery_hint(const char *tool_name, int64_t count)
{
	char *common = sp_fmt("%s has failed %lld times this turn. This looks like a loop. "
			      "Do not switch to text-only replies; keep using tools, but "
			      "diagnose before retrying. First inspect the latest error/output "
			      "and verify your assumptions. ",
			      tool_name, (long long)count);

	if (sp_streq(tool_name, "terminal"))
		return sp_cat(common,
			      "For terminal failures, run a small diagnostic such as `pwd && ls "
			      "-la` in the same tool, then try an absolute path, a simpler "
			      "command, a different working directory, or a different tool such "
			      "as read_file/write_file/patch.",
			      NULL);

	return sp_cat(common,
		      "Try different arguments, a narrower query/path, an absolute path when "
		      "relevant, or a different tool that can make progress. If the blocker is "
		      "external, report the blocker after one diagnostic attempt instead of "
		      "repeating the same failing path.",
		      NULL);
}

/**
 * @brief The arguments when they are a dict, an empty dict otherwise.
 *
 * @param args  Parsed arguments; may be NULL.
 * @return A dict.
 */

static const sp_val *coerce_args(const sp_val *args)
{
	return spv_is_dict(args) ? args : spv_dict();
}

/**
 * @brief Hash of a result, canonicalising the JSON ones.
 *
 * @param result  Result text; may be NULL.
 * @return SHA-256 of the canonical JSON, or of the raw text when it is not
 *         JSON (or is a JSON null).
 */

static const char *result_hash(const char *result)
{
	sp_val *parsed = loads_or_none(sp_or(result, ""));
	const char *canonical = NULL;

	if (parsed) {
		canonical = sp_json_dumps_ex(parsed, SP_JSON_UNICODE | SP_JSON_SORT_KEYS |
					     SP_JSON_COMPACT | SP_JSON_DEFAULT_STR, -1);
		if (!canonical) {
			sp_err_clear();
			canonical = spv_to_str(parsed);
		}
	} else {
		canonical = sp_or(result, "");
	}

	return sha256(canonical);
}

/**
 * @brief Reads a configuration flag leniently.
 *
 * @param value  The value; None gives dflt.
 * @param dflt   Value for None or an unrecognised value.
 * @return A bool as is, a number as its truth, "1"/"true"/"yes"/"on"/"enabled"
 *         and "0"/"false"/"no"/"off"/"disabled" in any case, dflt otherwise.
 */

static bool as_bool(const sp_val *value, bool dflt)
{
	static const char *const yes[] = { "1", "true", "yes", "on", "enabled" };
	static const char *const no[] = { "0", "false", "no", "off", "disabled" };
	const char *lowered;
	size_t i;

	if (spv_is_none(value))
		return dflt;
	if (spv_is_bool(value))
		return value->u.b;
	if (spv_is_int(value))
		return value->u.i != 0;
	if (spv_is_float(value))
		return value->u.f != 0.0;
	if (spv_is_str(value)) {
		lowered = sp_lower(sp_strip(value->u.s));
		for (i = 0; i < SP_ARRAY_LEN(yes); i++) {
			if (sp_streq(lowered, yes[i]))
				return true;
		}
		for (i = 0; i < SP_ARRAY_LEN(no); i++) {
			if (sp_streq(lowered, no[i]))
				return false;
		}
	}

	return dflt;
}

/**
 * @brief Converts a value to an integer as the int() conversion does.
 *
 * @param value  The value; not None.
 * @param out    Receives the integer.
 * @return false when the value has no integer form (a float is truncated).
 */

static bool to_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
		*out = value->u.b;
		return true;
	case SPV_INT:
		*out = value->u.i;
		return true;
	case SPV_FLOAT:
		if (!(value->u.f > -9.2e18 && value->u.f < 9.2e18))
			return false;
		*out = (int64_t)value->u.f;
		return true;
	case SPV_STR:
		return sp_parse_int(value->u.s, out);
	default:
		return false;
	}
}

/**
 * @brief Reads a threshold: an integer of at least 1.
 *
 * @param value  The value; None gives dflt.
 * @param dflt   Value for None, junk or a value below 1.
 * @return The threshold.
 */

static int64_t positive_int(const sp_val *value, int64_t dflt)
{
	int64_t parsed;

	if (spv_is_none(value) || !to_int(value, &parsed))
		return dflt;

	return parsed >= 1 ? parsed : dflt;
}

/**
 * @brief Reads a cap: 0 is valid and disables it; negatives and junk give the default.
 *
 * @param value  The value; None gives dflt.
 * @param dflt   Value for None, junk or a negative value.
 * @return The cap.
 */

static int64_t non_negative_int(const sp_val *value, int64_t dflt)
{
	int64_t parsed;

	if (spv_is_none(value) || !to_int(value, &parsed))
		return dflt;

	return parsed >= 0 ? parsed : dflt;
}

/**
 * @brief How many subagents one delegate_task call spawns.
 *
 * A batch ("tasks", a non-empty list) spawns one child per item, a single
 * task one; the control actions (list, steer, stop) spawn nothing.
 *
 * @param args  Parsed arguments.
 * @return The number of subagents.
 */

static int64_t subagent_spawn_count(const sp_val *args)
{
	sp_val *tasks;

	if (spv_is_dict(args)) {
		sp_val *raw = spv_get(args, "action");
		const char *action = sp_lower(sp_strip(spv_truthy(raw) ? spv_to_str(raw) : ""));

		if (sp_streq(action, "list") || sp_streq(action, "steer") ||
		    sp_streq(action, "stop"))
			return 0;
	}

	tasks = spv_is_dict(args) ? spv_get(args, "tasks") : NULL;
	if (spv_is_list(tasks) && spv_len(tasks))
		return (int64_t)spv_len(tasks);

	return 1;
}

/**
 * @brief SHA-256 of a text, in hexadecimal.
 *
 * Only deterministic bytes matter, so text that is not valid UTF-8 is hashed as it is.
 *
 * @param value  The text.
 * @return 64 hexadecimal digits.
 */

static const char *sha256(const char *value)
{
	return sp_sha256_hex(value);
}
