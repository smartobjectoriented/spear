/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Generic provider-neutral tool execution and structured result lifecycle.
 *
 * Every call crosses the same hard-policy gates, then the repeat ledger,
 * then its handler; whatever comes back is traced, reported to the hooks,
 * sized for the model's context and stored when too large.
 */

#include <client/harness/tool_router.h>

#include <time.h>

#include <common/sp.h>
#include <common/sp_log.h>
#include <common/sp_re.h>

#include <client/harness/provenance.h>
#include <client/harness/safeguards/target_policy.h>
#include <client/harness/tool_registry.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/hooks.h>
#include <client/state/result_store.h>
#include <client/state/tracing.h>
#include <client/task/classification/request_scope.h>

/* Where the reasons a turn gave for writing outside its scope are kept. */

#define SCOPE_REASONS_KEY "__scope_reasons__"

/* Scope diagnostics AUTO reports instead of enforcing. */

#define SCOPE_ADVISORIES_KEY "__scope_advisories__"

#define REPEAT_REFUSAL                                                                   \
	"ERROR: this exact call has already failed %lld times and was not run "          \
	"again. Repeating it will not change the result. Take a different route: "       \
	"use the tools that act on this workspace (bash, edit_file, write_file, "        \
	"search_corpus), or say what is blocking you and stop."

/*
 * An observation, not a failure, so it says what to do with the answer
 * rather than how to get a different one: the answer is already there.
 */

#define CACHED_REFUSAL                                                                   \
	"ERROR: this exact observation is already present in the context and no "        \
	"state has changed. Use the existing evidence and answer the user, or "          \
	"choose an action that obtains genuinely new information."

static const char *const status_values[] = {
	"ok", "failed", "cancelled", "denied", "invalid_arguments", "unknown_tool", "timeout",
	"cached",
};

/**
 * @brief What the policy gates hand on to the execution of a call that passed.
 */

struct gate_result {
	struct tool_spec *spec;
	const sp_val *arguments;      /**< Without scope_reason. */
	struct sp_strv *argument_keys; /**< Sorted names of the arguments. */
};

/**
 * @brief Reads a monotonic clock.
 *
 * @return Seconds since an arbitrary origin.
 */

static double monotonic(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/**
 * @brief The status's value: "ok", "failed", "cancelled", "denied",
 *        "invalid_arguments", "unknown_tool", "timeout" or "cached".
 *
 * @param status  Status to name.
 * @return A static string.
 */

const char *tool_result_status_str(enum tool_result_status status)
{
	return status_values[status];
}

/**
 * @brief Reads a status from its value.
 *
 * @param value   Text to read; NULL matches nothing.
 * @param status  Receives the status when the text names one.
 * @return false when the text names none, and then *status is untouched.
 */

bool tool_result_status_parse(const char *value, enum tool_result_status *status)
{
	size_t i;

	for (i = 0; value && i < SP_ARRAY_LEN(status_values); i++) {
		if (strcmp(status_values[i], value) == 0) {
			*status = (enum tool_result_status)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Builds a handler result with every other field at its default.
 *
 * Set the other fields directly.
 *
 * @param text  The whole output; NULL reads as "".
 * @return The result.
 */

struct tool_handler_result *tool_handler_result_new(const char *text)
{
	struct tool_handler_result *self = SP_NEW(struct tool_handler_result);

	self->text = sp_or(text, "");
	self->status = TOOL_RESULT_STATUS_OK;
	self->exit_code = NULL;
	self->stdout = NULL;
	self->stderr = NULL;
	self->metadata = spv_dict();
	self->mutation = false;
	self->affected_paths = sp_strv_new();
	self->read_paths = sp_strv_new();
	self->error_category = NULL;
	self->error_summary = NULL;
	self->model_text = NULL;

	return self;
}

/**
 * @brief Builds an envelope with every field at its zero value.
 *
 * Strings start NULL, numbers 0, flags false, the status ok; metadata and
 * the two path lists start empty. Set the fields directly.
 *
 * @return The envelope.
 */

struct tool_result_envelope *tool_result_envelope_new(void)
{
	struct tool_result_envelope *self = SP_NEW(struct tool_result_envelope);

	self->status = TOOL_RESULT_STATUS_OK;
	self->metadata = spv_dict();
	self->affected_paths = sp_strv_new();
	self->read_paths = sp_strv_new();

	return self;
}

/**
 * @brief Gives the outcomes where the tool never ran.
 *
 * "denied", "cancelled", "invalid_arguments" and "unknown_tool": nothing was
 * written, so nothing is stale.
 *
 * @return The shared set of tool_result_status_str() values: do not modify it.
 */

const struct sp_set *tool_router_not_executed(void)
{
	static const struct sp_set *statuses;

	if (!statuses)
		statuses = sp_set_of("denied", "cancelled", "invalid_arguments", "unknown_tool",
				     NULL);

	return statuses;
}

/**
 * @brief Tells whether an outcome makes earlier reads stale.
 *
 * One answer, for the router's generation counter and for the caller's read
 * cache alike. The source of truth is the mutation, not the exit code: a
 * call that never executed changed nothing; an observed mutation, or a
 * "mutation_count" above zero, changed something whatever the exit code; a
 * "mutation_count" of zero was measured and changed nothing; without a
 * measurement "potentially_mutating" decides.
 *
 * @param status    How the call ended.
 * @param mutation  Whether the handler observed a mutation.
 * @param metadata  The result's metadata dict; NULL reads as empty.
 * @return true when earlier reads may be stale.
 */

bool tool_router_invalidates_reads(enum tool_result_status status, bool mutation,
				   const sp_val *metadata)
{
	const sp_val *count;
	bool counted;

	if (sp_set_has(tool_router_not_executed(), tool_result_status_str(status)))
		return false;

	count = spv_get(metadata, "mutation_count");
	counted = spv_is_int(count) || spv_is_bool(count);

	if (mutation || (counted && spv_as_int(count, 0) > 0))
		return true;

	if (counted)
		return false;

	return spv_truthy(spv_get(metadata, "potentially_mutating"));
}

/**
 * @brief Gives the fingerprint of one call: its tool, its arguments, its generation.
 *
 * The arguments are rendered as JSON with sorted keys, so the same arguments
 * in another order are the same action. The generation is what makes a real
 * write, and only a real write, forget an observation. The "default" toolset
 * leaves the name bare; any other prefixes it.
 *
 * @param name        Tool name.
 * @param arguments   The call's arguments; any value.
 * @param generation  Mutations seen so far; 0 for an identity that ignores them.
 * @param toolset     Registry namespace; NULL reads as "default".
 * @return "<generation>:<name>:<arguments>".
 */

char *tool_router_action_signature(const char *name, const sp_val *arguments, int64_t generation,
				   const char *toolset)
{
	const char *signature_name = name;
	char *rendered;

	/* The default toolset keeps the historical signature byte for byte. */

	if (toolset && !sp_streq(toolset, "default"))
		signature_name = sp_fmt("%s:%s", toolset, name);

	rendered = sp_json_dumps_ex(arguments, SP_JSON_SORT_KEYS | SP_JSON_DEFAULT_STR, -1);

	if (!rendered) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();
		rendered = spv_repr(arguments);
	}

	return sp_fmt("%lld:%s:%s", (long long)generation, signature_name, rendered);
}

/**
 * @brief Builds an execution context with its required fields.
 *
 * The other fields start at the defaults struct tool_execution_context
 * documents. Set them directly.
 *
 * @param task_id  Task the calls belong to.
 * @param trace    Where the calls are traced.
 * @param cache    The turn's cache, a dict kept by reference.
 * @return The context.
 */

struct tool_execution_context *tool_execution_context_new(const char *task_id,
							  struct trace_emitter *trace,
							  sp_val *cache)
{
	struct tool_execution_context *self = SP_NEW(struct tool_execution_context);

	self->task_id = task_id;
	self->trace = trace;
	self->cache = cache;
	self->metadata = spv_dict();
	self->cancellation = CANCELLATION_NEVER_CANCELLED;
	self->role = "main";
	self->execution_mode = "";

	return self;
}

/**
 * @brief Tells whether inferred scope only advises in this session.
 *
 * It does in a session whose operator granted AUTO.
 *
 * @param context  Execution context of the call.
 * @return true in AUTO.
 */

static bool advisory_scope(const struct tool_execution_context *context)
{
	return sp_streq(sp_or(context->execution_mode, ""), "auto");
}

/**
 * @brief Appends a dict to the list a cache key holds, creating the list.
 *
 * @param cache  The turn's cache.
 * @param key    Cache key.
 * @param item   Dict to append.
 */

static void cache_append(sp_val *cache, const char *key, sp_val *item)
{
	sp_val *list = spv_setdefault(cache, key, spv_list());

	spv_append(list, item);
}

/**
 * @brief Records scope advice that AUTO reports instead of enforcing.
 *
 * @param context  Execution context of the call.
 * @param tool     Tool name.
 * @param target   What the call writes or runs.
 * @param refusal  The advice.
 */

static void note_scope_advisory(struct tool_execution_context *context, const char *tool,
				const char *target, const char *refusal)
{
	cache_append(context->cache, SCOPE_ADVISORIES_KEY,
		     spv_dict_of("tool", spv_str(tool), "target",
				 spv_str(sp_cpslice(target, 0, 300)), "advice",
				 spv_str(sp_cpslice(refusal, 0, 500)), NULL));
	sp_logger_info(sp_log_get("spear.scope"), "scope advisory for %s %s: %s", tool,
		       sp_cpslice(target, 0, 200), sp_cpslice(refusal, 0, 300));
}

/**
 * @brief Builds a router over a registry.
 *
 * @param registry  Registry the calls are looked up in.
 * @param hooks     Hooks told about every call; NULL for a manager with none.
 * @return The router.
 */

struct tool_router *tool_router_new(struct tool_registry *registry, struct hook_manager *hooks)
{
	struct tool_router *self = SP_NEW(struct tool_router);

	self->registry = registry;
	self->hooks = hooks ? hooks : hook_manager_new(NULL);

	return self;
}

static int policy_gate(struct tool_router *self, struct tool_execution_context *context,
		       const char *tool_call_id, const char *action_id, const char *name,
		       const sp_val *arguments, double started, const char *toolset,
		       struct gate_result *gate, struct tool_result_envelope **refused);

/**
 * @brief Gives the hard-policy verdict alone.
 *
 * Exactly the gates tool_router_execute() applies before it runs anything
 * (cancellation, unknown tool, role, read-only and advisory turns, target
 * and sibling write scope, project and shell scope, the write gate, the
 * session's mode, argument validation) and none of what follows them: no
 * repetition ledger, no result cache, no execution. It is what an execution
 * core that runs its own tools asks first. A refusal is traced as a failed
 * call and reported to the failure hook.
 *
 * @param self       Router.
 * @param context    Execution context of the call.
 * @param name       Tool name.
 * @param arguments  The call's arguments; anything but a dict is refused.
 * @param toolset    Registry namespace; NULL reads as "default".
 * @return NULL to allow the call, or the refusal text. NULL is also returned
 *         with a pending error when the trace, a hook, the write gate or a
 *         scope check failed: test sp_err().
 */

const char *tool_router_authorize(struct tool_router *self, struct tool_execution_context *context,
				  const char *name, const sp_val *arguments, const char *toolset)
{
	struct tool_result_envelope *refused = NULL;
	struct gate_result gate = { 0 };
	int verdict = policy_gate(self, context, "authorize", tracing_new_action_id(name), name,
				  arguments, monotonic(), toolset, &gate, &refused);

	if (verdict <= 0)
		return NULL;

	return refused->text;
}

static struct tool_result_envelope *early_failure(struct tool_router *self,
						  struct tool_execution_context *context,
						  const char *tool_call_id, const char *action_id,
						  const char *name, double started,
						  enum tool_result_status status,
						  const char *category, const char *text,
						  const char *tool_category,
						  const struct sp_strv *argument_keys);

static const char *validate_arguments(const struct tool_spec *spec, const sp_val *arguments);

/**
 * @brief Gives the first of "path", "file_path" and "file" that holds a string.
 *
 * @param arguments  The call's arguments.
 * @return The path, or "".
 */

static const char *target_of(const sp_val *arguments)
{
	static const char *const keys[] = { "path", "file_path", "file" };
	size_t i;

	if (!spv_is_dict(arguments))
		return "";

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		const sp_val *value = spv_get(arguments, keys[i]);

		if (spv_is_str(value))
			return spv_as_str(value);
	}

	return "";
}

/**
 * @brief Gives a scope check's answer, which a NULL without error reads as "".
 *
 * @param answer  What the check returned.
 * @return The answer; NULL when an error is pending.
 */

static const char *checked(const char *answer)
{
	if (!answer)
		return sp_err() ? NULL : "";

	return answer;
}

/**
 * @brief Turns a command refusal into advice when inferred scope only advises.
 *
 * @param context   Execution context of the call.
 * @param name      Tool name.
 * @param command   The command.
 * @param refusal   The refusal.
 * @param category  Its category.
 * @return The refusal, or "" once noted as advice.
 */

static const char *advised(struct tool_execution_context *context, const char *name,
			   const char *command, const char *refusal, const char *category)
{
	if (!sp_empty(refusal) &&
	    (sp_streq(category, "outside_project") ||
	     sp_streq(category, "outside_requested_scope")) &&
	    advisory_scope(context)) {
		note_scope_advisory(context, name, command, refusal);

		return "";
	}

	return refusal;
}

/**
 * @brief Judges where a command looks and what it writes.
 *
 * @param context   Execution context of the call.
 * @param name      Tool name.
 * @param command   The command.
 * @param category  Receives the category of a refusal.
 * @return The refusal, "" when the command may run; NULL with a pending error.
 */

static const char *command_refusal(struct tool_execution_context *context, const char *name,
				   const char *command, const char **category)
{
	const struct request_scope *scope = context->scope;
	const sp_val *cwd_value = spv_get(context->metadata, "command_cwd");
	const char *cwd = spv_is_str(cwd_value) ? spv_as_str(cwd_value) : NULL;
	const char *refusal;
	size_t i;

	refusal = checked(request_scope_outside_project_refusal(command, scope));

	if (!refusal)
		return NULL;

	refusal = advised(context, name, command, refusal, "outside_project");
	*category = "outside_project";

	/*
	 * The shell obeys the target scope edit_file does. Relative operands
	 * are read from where the command runs, when the caller knows it.
	 */

	if (!*refusal) {
		refusal = checked(request_scope_shell_write_refusal(command, scope, cwd));

		if (!refusal)
			return NULL;

		*category = "outside_requested_scope";

		/* A prohibition the operator stated is not advice. */

		if (!sp_startswith(refusal, "the operator said not to change"))
			refusal = advised(context, name, command, refusal, *category);
	}

	/*
	 * The files no tool may change are as protected from a redirection,
	 * cp, tee or ln as from edit_file.
	 */

	if (!*refusal) {
		struct sp_set *removed;
		struct sp_strv *targets;

		removed = sp_set_from_strv(request_scope_shell_removal_targets(command, scope, cwd));
		targets = request_scope_shell_write_targets(command, scope, cwd);

		if (sp_err())
			return NULL;

		for (i = 0; targets && i < targets->len; i++) {
			const char *target = targets->items[i];

			/* A scan that could not be finished cannot be judged. */

			refusal = checked(request_scope_scan_cut_refusal(target));

			if (!refusal)
				return NULL;

			refusal = advised(context, name, command, refusal,
					  "outside_requested_scope");

			if (*refusal) {
				*category = "outside_requested_scope";
				break;
			}

			refusal = checked(target_policy_refusal(target, NULL, true,
								sp_set_has(removed, target)));

			if (!refusal)
				return NULL;

			if (*refusal) {
				refusal = sp_cat(refusal, ". A shell command is not a way around "
						 "this: the same file is refused to every tool.", NULL);
				*category = "protected_target";
				break;
			}
		}
	}

	/*
	 * A file of the start state changes through write_file or patch, which
	 * checkpoint it; a command over it would write beyond any rollback.
	 */

	if (!*refusal) {
		struct sp_strv *targets = request_scope_shell_overwrite_targets(command, scope, cwd);

		if (sp_err())
			return NULL;

		for (i = 0; targets && i < targets->len; i++) {
			const char *target = targets->items[i];

			if (sp_streq(target, "$")) {
				const char *where = !sp_empty(cwd) ? cwd
								   : (!sp_empty(scope->root) ? scope->root
											     : ".");

				if (provenance_known(where))
					refusal = "the command writes a file named only at run time, "
						  "so whether it existed when the session started "
						  "cannot be read: name the file literally";
			} else if (provenance_start_state_file(target)) {
				refusal = sp_fmt("%s existed when the session started: a shell "
						 "command does not overwrite it. Change it with "
						 "write_file or patch, which keep the change "
						 "checkpointed; a command writes only files this "
						 "session created",
						 target);
			}

			if (*refusal) {
				*category = "start_state_edit";
				break;
			}
		}
	}

	return refusal;
}

/**
 * @brief Applies the hard-policy gates to one call.
 *
 * The gates all fail before the span opens, so a call that never ran is
 * never traced as one that did.
 *
 * @param self          Router.
 * @param context       Execution context of the call.
 * @param tool_call_id  Identifier of the call.
 * @param action_id     Action identifier of the call.
 * @param name          Tool name.
 * @param arguments     The call's arguments.
 * @param started       When the call started, on the monotonic clock.
 * @param toolset       Registry namespace; NULL reads as "default".
 * @param gate          Receives the spec, the arguments and their names when
 *                      the call passed.
 * @param refused       Receives the refusal envelope.
 * @return 0 when the call passed, 1 when it was refused, -1 with a pending
 *         error.
 */

static int policy_gate(struct tool_router *self, struct tool_execution_context *context,
		       const char *tool_call_id, const char *action_id, const char *name,
		       const sp_val *arguments, double started, const char *toolset,
		       struct gate_result *gate, struct tool_result_envelope **refused)
{
	const char *tool_category;
	struct tool_spec *spec;
	struct sp_strv *argument_keys;
	const char *validation_error;

	if (cancellation_token_is_cancelled(context->cancellation)) {
		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_CANCELLED, "interrupted",
					 "ERROR: tool execution cancelled before start", "other",
					 NULL);

		return 1;
	}

	spec = tool_registry_get(self->registry, name, sp_or(toolset, "default"));

	if (!spec) {
		if (!sp_err_is(&KeyError))
			return -1;

		sp_err_clear();
		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_UNKNOWN_TOOL, "unknown_tool",
					 sp_fmt("ERROR: unknown tool: %s", name), "other", NULL);

		return 1;
	}

	tool_category = tool_category_str(spec->category);

	if (!sp_set_has(spec->roles, context->role)) {
		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_DENIED, "permission_denied",
					 sp_fmt("ERROR: tool '%s' is unavailable to role '%s'", name,
						context->role),
					 tool_category, NULL);

		return 1;
	}

	/*
	 * A turn the user told not to change anything cannot change anything,
	 * whoever is asking: the harness itself calls the router too. The
	 * refusal names the request, not the mode, and offers no other way to
	 * write.
	 */

	if (context->read_only && spec->mutability == TOOL_MUTABILITY_MUTATING) {
		const char *text;

		if (context->advisory)
			text = sp_fmt("ERROR: this task is read-only -- the user asked whether "
				      "or how something could change, not for the change, so "
				      "'%s' is refused. Nothing in this turn can write: "
				      "answer with what would have to change, where, and why.",
				      name);
		else
			text = sp_fmt("ERROR: this task is read-only -- you were asked not to "
				      "change anything, so '%s' is refused. Nothing in this "
				      "turn can write: answer from what you have read.",
				      name);

		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_DENIED, "read_only_task", text,
					 tool_category, NULL);

		return 1;
	}

	/*
	 * Where the write lands, against what the turn asked about. Writing to
	 * a sibling target because grep found the same line there is scope the
	 * user did not give; a stated reason lets it through, and is kept.
	 */

	if (context->scope && spv_is_dict(arguments) &&
	    spec->mutability == TOOL_MUTABILITY_MUTATING) {
		const char *target = target_of(arguments);
		const sp_val *reason = spv_get(arguments, "scope_reason");
		bool has_reason = spv_is_str(reason) && !sp_empty(sp_strip(spv_as_str(reason)));
		const char *refusal;

		/* A file the operator said not to change: no reason lifts that. */

		refusal = checked(request_scope_prohibited_write_refusal(context->scope, target));

		if (!refusal)
			return -1;

		if (*refusal) {
			*refused = early_failure(self, context, tool_call_id, action_id, name,
						 started, TOOL_RESULT_STATUS_DENIED,
						 "outside_requested_scope",
						 sp_fmt("ERROR: '%s' refused: %s", name, refusal),
						 tool_category, NULL);

			return 1;
		}

		refusal = checked(request_scope_sibling_write_refusal(context->scope, target));

		if (!refusal)
			return -1;

		if (*refusal && advisory_scope(context)) {
			note_scope_advisory(context, name, target, refusal);
			refusal = "";
		}

		if (*refusal && !has_reason) {
			*refused = early_failure(self, context, tool_call_id, action_id, name,
						 started, TOOL_RESULT_STATUS_DENIED,
						 "outside_requested_scope",
						 sp_fmt("ERROR: '%s' refused: %s", name, refusal),
						 tool_category, NULL);

			return 1;
		}

		if (*refusal)
			cache_append(context->cache, SCOPE_REASONS_KEY,
				     spv_dict_of("path", spv_str(target), "reason",
						 spv_str(sp_cpslice(sp_strip(spv_as_str(reason)), 0,
								    500)),
						 NULL));
	}

	if (spv_is_dict(arguments) && spv_has(arguments, "scope_reason")) {
		sp_val *filtered = spv_dict();
		const char *key;
		sp_val *value;

		SPV_DICT_FOREACH(arguments, key, value) {
			if (!sp_streq(key, "scope_reason"))
				spv_set(filtered, key, value);
		}

		arguments = filtered;
	}

	/*
	 * And where a command looks: a build.sh in another checkout is that
	 * checkout's, not this project's.
	 */

	if (context->scope && spec->category == TOOL_CATEGORY_COMMAND && spv_is_dict(arguments) &&
	    spv_is_str(spv_get(arguments, "command"))) {
		const char *category = "outside_project";
		const char *refusal = command_refusal(context, name,
						      spv_as_str(spv_get(arguments, "command")),
						      &category);

		if (!refusal)
			return -1;

		if (*refusal) {
			*refused = early_failure(self, context, tool_call_id, action_id, name,
						 started, TOOL_RESULT_STATUS_DENIED, category,
						 sp_fmt("ERROR: command refused: %s", refusal),
						 tool_category, NULL);

			return 1;
		}
	}

	/*
	 * And the other reason a write may not run yet: the turn has not
	 * established what it is changing or why. Refused rather than
	 * withheld: a refusal that says what is missing is an instruction.
	 */

	if (context->write_gate && spec->mutability == TOOL_MUTABILITY_MUTATING) {
		const char *reason = NULL;
		const char *message = NULL;
		bool allowed = context->write_gate(context->write_gate_ctx, target_of(arguments),
						   &reason, &message);

		if (sp_err())
			return -1;

		if (!allowed) {
			*refused = early_failure(self, context, tool_call_id, action_id, name,
						 started, TOOL_RESULT_STATUS_DENIED,
						 sp_empty(reason) ? "investigation_incomplete" : reason,
						 sp_cat("ERROR: ",
							sp_empty(message) ? "investigation incomplete"
									  : message,
							NULL),
						 tool_category, NULL);

			return 1;
		}
	}

	/*
	 * The mode the session runs in, against the modes this tool declares.
	 * An empty declaration keeps meaning unrestricted.
	 */

	if (spec->execution_modes->len && !sp_empty(context->execution_mode) &&
	    !sp_strv_contains(spec->execution_modes, context->execution_mode)) {
		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_DENIED, "execution_mode_denied",
					 sp_fmt("ERROR: '%s' is unavailable in %s mode.", name,
						context->execution_mode),
					 tool_category, NULL);

		return 1;
	}

	/*
	 * Only the argument names ever reach a trace or a hook; the values may
	 * hold file contents or credentials.
	 */

	argument_keys = spv_is_dict(arguments) ? sp_strv_sorted(spv_keys(arguments))
					       : sp_strv_new();
	validation_error = validate_arguments(spec, arguments);

	if (validation_error) {
		*refused = early_failure(self, context, tool_call_id, action_id, name, started,
					 TOOL_RESULT_STATUS_INVALID_ARGUMENTS, "invalid_arguments",
					 sp_fmt("ERROR: invalid arguments for %s: %s", name,
						validation_error),
					 tool_category, argument_keys);

		return 1;
	}

	gate->spec = spec;
	gate->arguments = arguments;
	gate->argument_keys = argument_keys;

	return 0;
}

static bool evidence_visible(struct tool_execution_context *context, const sp_val *ledger,
			     const char *fingerprint);
static struct tool_result_envelope *rehydrated(struct tool_result_envelope *envelope,
					       const sp_val *ledger, const char *fingerprint);
static struct tool_result_envelope *suppressed_repeat(struct tool_router *self,
						      struct tool_execution_context *context,
						      const char *tool_call_id,
						      const char *action_id, const char *name,
						      double started, const char *tool_category,
						      const struct sp_strv *argument_keys,
						      int64_t count, const char *kind,
						      const char *text, bool terminal);
static struct tool_result_envelope *make_envelope(struct tool_execution_context *context,
						  const struct tool_spec *spec,
						  const char *tool_call_id, const char *action_id,
						  const struct tool_handler_result *result,
						  double duration);

/**
 * @brief Adds one to a count kept in a dict.
 *
 * @param counts  Dict of counts.
 * @param key     Key to count.
 * @return The new count.
 */

static int64_t bump(sp_val *counts, const char *key)
{
	int64_t count = spv_get_int(counts, key, 0) + 1;

	spv_set_int(counts, key, count);

	return count;
}

/**
 * @brief Runs the handler of a call that passed every gate.
 *
 * @param self       Router.
 * @param context    Execution context of the call.
 * @param action_id  Action identifier of the call.
 * @param name       Tool name.
 * @param spec       Spec of the tool.
 * @param arguments  The call's arguments.
 * @param toolset    Registry namespace.
 * @return The handler's result, or the result a failure or a cancellation
 *         becomes; NULL with a pending error that is not an ordinary
 *         exception.
 */

static struct tool_handler_result *run_handler(struct tool_router *self,
					       struct tool_execution_context *context,
					       const char *action_id, const char *name,
					       const struct tool_spec *spec,
					       const sp_val *arguments, const char *toolset)
{
	struct tool_execution_context *call_context;
	struct tool_handler_result *raw = NULL;
	tool_registry_handler_fn handler = NULL;
	void *handler_ctx = NULL;
	struct tool_handler_result *failed;

	if (cancellation_token_raise_if_cancelled(context->cancellation) < 0)
		goto error;

	if (tool_registry_handler(self->registry, name, toolset, &handler, &handler_ctx) < 0)
		goto error;

	call_context = SP_NEW(struct tool_execution_context);
	*call_context = *context;
	call_context->action_id = action_id;

	if (spec->category == TOOL_CATEGORY_COMMAND) {
		/*
		 * A command with a registered handler runs through it; one
		 * without crosses the boundary the caller owns, and its absence
		 * is a denial.
		 */

		if (handler) {
			raw = handler(handler_ctx, call_context, arguments);
		} else if (!context->command_executor) {
			raw = tool_handler_result_new("ERROR: command execution boundary unavailable");
			raw->status = TOOL_RESULT_STATUS_DENIED;
			raw->error_category = "security_boundary_unavailable";
			raw->error_summary = "command execution boundary unavailable";
		} else if (!spv_has(arguments, "command")) {
			sp_raise(&KeyError, "'command'");
		} else {
			raw = context->command_executor(context->command_executor_ctx,
							spv_to_str(spv_get(arguments, "command")));
		}
	} else if (!handler) {
		sp_raise(&RuntimeError, "registered tool has no handler");
	} else {
		raw = handler(handler_ctx, call_context, arguments);
	}

	if (!raw) {
		if (!sp_err())
			sp_raise(&TypeError,
				 "tool handler must return ToolHandlerResult, str, or bytes");

		goto error;
	}

	if (cancellation_token_raise_if_cancelled(context->cancellation) < 0)
		goto error;

	return raw;

error:
	if (sp_err_is(&OperationCancelled)) {
		const sp_val *payload = sp_err_payload();
		const char *reason = spv_has(payload, "reason")
					     ? spv_to_str(spv_get(payload, "reason"))
					     : sp_strdup(sp_err_msg());

		sp_err_clear();
		failed = tool_handler_result_new(sp_fmt("ERROR: %s", reason));
		failed->status = TOOL_RESULT_STATUS_CANCELLED;
		failed->error_category = "interrupted";
		failed->error_summary = reason;

		return failed;
	}

	if (sp_err_is(&Exception)) {
		const char *message = sp_strdup(sp_err_msg());
		const char *type = sp_err_type()->name;
		const char *summary = sp_cpslice(message, 0, 240);

		sp_err_clear();
		failed = tool_handler_result_new(sp_fmt("ERROR: tool '%s' failed: %s", name,
							message));
		failed->status = TOOL_RESULT_STATUS_FAILED;
		failed->error_category = type;
		failed->error_summary = *summary ? summary : type;

		return failed;
	}

	return NULL;
}

/**
 * @brief Authorises one call, runs it and reports what it did.
 *
 * After the policy gates, the identical call that already failed
 * TOOL_ROUTER_MAX_FAILED_REPEATS times, or whose answer is still visible in
 * the context, is refused without running. Otherwise the registered handler
 * runs (or, for a command without one, the context's command executor), and
 * whatever it returns or raises becomes an envelope: traced, reported to the
 * hooks, cut to the tool's result policy and stored when too large. A
 * mutation moves the ledger's generation on, which makes earlier reads new
 * actions again.
 *
 * @param self          Router.
 * @param context       Execution context of the call.
 * @param tool_call_id  Identifier of the call in the model's message.
 * @param name          Tool name.
 * @param arguments     The call's arguments; anything but a dict is refused.
 * @param toolset       Registry namespace; NULL reads as "default".
 * @return The envelope, whatever the outcome of the tool. NULL with a pending
 *         error only when the routing itself failed (the trace, a hook, the
 *         write gate, a scope check, the result store) or was interrupted.
 */

struct tool_result_envelope *tool_router_execute(struct tool_router *self,
						 struct tool_execution_context *context,
						 const char *tool_call_id, const char *name,
						 const sp_val *arguments, const char *toolset)
{
	const char *action_id = tracing_new_action_id(name);
	double started = monotonic();
	struct tool_result_envelope *envelope = NULL;
	struct gate_result gate = { 0 };
	struct trace_fields span_fields = { 0 };
	struct trace_fields fields = { 0 };
	struct tool_handler_result *normalized;
	struct tool_hook_event *hook_event;
	const char *tool_category;
	struct trace_span *span;
	sp_val *ledger;
	sp_val *failures;
	sp_val *cached;
	sp_val *safe_metadata;
	sp_val *trace_metadata;
	char *fingerprint;
	char *failure_key;
	int verdict;
	size_t i;

	toolset = sp_or(toolset, "default");
	verdict = policy_gate(self, context, tool_call_id, action_id, name, arguments, started,
			      toolset, &gate, &envelope);

	if (verdict < 0)
		return NULL;

	if (verdict > 0)
		return envelope;

	arguments = gate.arguments;
	tool_category = tool_category_str(gate.spec->category);

	/*
	 * Before anything runs: has this exact call already failed twice, or
	 * already been answered? Only the identical repetition is stopped.
	 */

	ledger = spv_setdefault(context->cache, TOOL_ROUTER_REPEAT_KEY,
				spv_dict_of("failed", spv_dict(), "cached", spv_dict(), "evidence",
					    spv_dict(), "generation", spv_int(0), NULL));
	failures = spv_get(ledger, "failed");
	cached = spv_get(ledger, "cached");

	/*
	 * A read is only stale once something was written, so its identity
	 * carries the generation; a call that keeps failing keeps failing, so
	 * its identity does not.
	 */

	fingerprint = tool_router_action_signature(name, arguments,
						   spv_get_int(ledger, "generation", 0), toolset);
	failure_key = tool_router_action_signature(name, arguments, 0, toolset);

	if (!fingerprint || !failure_key)
		return NULL;

	if (spv_get_int(failures, failure_key, 0) >= TOOL_ROUTER_MAX_FAILED_REPEATS) {
		int64_t count = bump(failures, failure_key);

		return suppressed_repeat(self, context, tool_call_id, action_id, name, started,
					 tool_category, gate.argument_keys, count,
					 "failed_action_repeated",
					 sp_fmt(REPEAT_REFUSAL, (long long)count),
					 count > TOOL_ROUTER_MAX_FAILED_REPEATS + 1);
	}

	/*
	 * Refused only while the observation really is where the refusal says
	 * it is: once compaction dropped it, the refusal would be false.
	 */

	if (spv_get_int(cached, fingerprint, 0) >= TOOL_ROUTER_MAX_CACHED_REPEATS &&
	    evidence_visible(context, ledger, fingerprint)) {
		int64_t count = bump(cached, fingerprint);

		return suppressed_repeat(self, context, tool_call_id, action_id, name, started,
					 tool_category, gate.argument_keys, count,
					 "cached_action_repeated", CACHED_REFUSAL,
					 count > TOOL_ROUTER_MAX_CACHED_REPEATS + 1);
	}

	safe_metadata = spv_dict_of("category", spv_str(tool_category), "mutability",
				    spv_str(tool_mutability_str(gate.spec->mutability)),
				    "argument_keys", spv_from_strv(gate.argument_keys),
				    "arguments_recorded", spv_bool(false), NULL);
	span_fields.action_id = action_id;
	span_fields.tool_name = name;
	span_fields.metadata = safe_metadata;
	span = trace_emitter_start_span(context->trace, EVENT_TYPE_TOOL_CALL_STARTED,
					EVENT_TYPE_TOOL_CALL_FINISHED, EVENT_TYPE_TOOL_CALL_FAILED,
					context->task_id, &span_fields);
	hook_manager_before_tool(self->hooks,
				 tool_hook_event_new("before_tool", context->task_id, action_id,
						     name, tool_category, gate.argument_keys, NULL,
						     NULL, NULL, NULL));

	/*
	 * Nothing below raises: a handler failure becomes a result the model
	 * can read, because an error here would lose the span and the hooks.
	 */

	normalized = run_handler(self, context, action_id, name, gate.spec, arguments, toolset);

	if (!normalized)
		return NULL;

	envelope = make_envelope(context, gate.spec, tool_call_id, action_id, normalized,
				 monotonic() - started);

	if (!envelope)
		return NULL;

	/*
	 * Consecutive identical failures are what the breaker counts; a call
	 * that worked clears its own history.
	 */

	if (envelope->status == TOOL_RESULT_STATUS_CACHED) {
		/* Counted first, so restoring lost evidence cannot look like progress. */

		bump(cached, fingerprint);

		if (!evidence_visible(context, ledger, fingerprint))
			envelope = rehydrated(envelope, ledger, fingerprint);
	} else if (envelope->success) {
		sp_val *evidence = spv_get(ledger, "evidence");
		bool seen = spv_has(evidence, fingerprint);

		spv_del(failures, failure_key);
		spv_set(evidence, fingerprint,
			spv_dict_of("tool_call_id", spv_str(tool_call_id), "content",
				    spv_str(envelope->model_content), "result_reference",
				    envelope->result_reference ? spv_str(envelope->result_reference)
							       : NULL,
				    NULL));

		/*
		 * The same observation, taken again, with nothing written since:
		 * whether the handler ran it afresh is not a difference in what
		 * the turn learned.
		 */

		if (seen) {
			struct trace_fields repeat = { 0 };
			int64_t count = bump(cached, fingerprint);

			repeat.status = EVENT_STATUS_DETECTED;
			repeat.tool_name = name;
			repeat.action_id = action_id;
			repeat.metadata = spv_dict_of("kind", spv_str("observation_repeated"),
						      "repeat_count", spv_int(count),
						      "arguments_recorded", spv_bool(false), NULL);
			trace_emitter_emit(context->trace, EVENT_TYPE_REPEATED_ACTION_DETECTED,
					   context->task_id, &repeat);
		}
	} else {
		bump(failures, failure_key);
	}

	/*
	 * Something may really have been written, so the generation moves on;
	 * nothing is cleared. The decision is the one the caller uses for its
	 * own read cache.
	 */

	if (tool_router_invalidates_reads(envelope->status, envelope->mutation,
					  envelope->metadata))
		spv_set_int(ledger, "generation", spv_get_int(ledger, "generation", 0) + 1);

	trace_metadata = spv_copy(safe_metadata);
	spv_set_int(trace_metadata, "output_bytes", envelope->output_bytes);
	spv_set(trace_metadata, "exit_code", envelope->exit_code);
	spv_set_bool(trace_metadata, "truncated_for_model", envelope->truncated_for_model);
	spv_set_bool(trace_metadata, "result_stored", envelope->result_reference != NULL);
	spv_set_bool(trace_metadata, "result_reference_present",
		     envelope->result_reference != NULL);
	spv_set_int(trace_metadata, "mutation_count", (int64_t)envelope->affected_paths->len);
	fields.tool_name = name;
	fields.metadata = trace_metadata;

	hook_event = tool_hook_event_new(envelope->success ? "after_tool" : "on_tool_failure",
					 context->task_id, action_id, name, tool_category,
					 gate.argument_keys, spv_bool(envelope->success),
					 tool_result_status_str(envelope->status),
					 spv_float(envelope->duration_seconds),
					 spv_dict_of("output_bytes", spv_int(envelope->output_bytes),
						     "stored",
						     spv_bool(envelope->result_reference != NULL),
						     NULL));

	if (envelope->success) {
		trace_span_finish(span, &fields);
		hook_manager_after_tool(self->hooks, hook_event);
	} else {
		const char *summary = envelope->error_summary;

		if (sp_empty(summary)) {
			struct sp_strv *lines = sp_splitlines(envelope->text, false);

			if (!lines->len)
				return static_cast<struct tool_result_envelope*>(sp_raise(&IndexError, "list index out of range"));

			summary = lines->items[0];
		}

		fields.status = envelope->status == TOOL_RESULT_STATUS_CANCELLED
					? EVENT_STATUS_CANCELLED
					: EVENT_STATUS_FAILED;
		fields.error_category = !sp_empty(envelope->error_category)
						? envelope->error_category
						: tool_result_status_str(envelope->status);
		trace_span_fail(span, NULL, summary, &fields);
		hook_manager_on_tool_failure(self->hooks, hook_event);
	}

	if (envelope->status == TOOL_RESULT_STATUS_CACHED) {
		struct trace_fields repeat = { 0 };

		repeat.status = EVENT_STATUS_DETECTED;
		repeat.tool_name = name;
		repeat.action_id = action_id;
		repeat.metadata = spv_dict_of("kind", spv_str("cached_tool_call"), NULL);
		trace_emitter_emit(context->trace, EVENT_TYPE_REPEATED_ACTION_DETECTED,
				   context->task_id, &repeat);
	}

	/*
	 * Paths come from the handler's own report rather than from the
	 * arguments, so what is traced is what the tool actually touched.
	 */

	for (i = 0; i < envelope->read_paths->len + envelope->affected_paths->len; i++) {
		struct trace_fields touched = { 0 };
		bool read = i < envelope->read_paths->len;
		const char *path = read ? envelope->read_paths->items[i]
					: envelope->affected_paths
						  ->items[i - envelope->read_paths->len];

		touched.status = EVENT_STATUS_OK;
		touched.tool_name = name;
		touched.action_id = action_id;
		touched.metadata = spv_dict_of("path", spv_str(path), "grounding",
					       spv_str("structured_tool_result"), NULL);
		trace_emitter_emit(context->trace,
				   read ? EVENT_TYPE_FILE_READ : EVENT_TYPE_FILE_MODIFIED,
				   context->task_id, &touched);
	}

	return envelope;
}

/**
 * @brief Turns a handler result into an envelope: sized, cut and stored.
 *
 * @param context       Execution context of the call.
 * @param spec          Spec of the tool.
 * @param tool_call_id  Identifier of the call.
 * @param action_id     Action identifier of the call.
 * @param result        What the handler returned.
 * @param duration      Seconds the call took.
 * @return The envelope; NULL with a pending error when the store failed.
 */

static struct tool_result_envelope *make_envelope(struct tool_execution_context *context,
						  const struct tool_spec *spec,
						  const char *tool_call_id, const char *action_id,
						  const struct tool_handler_result *result,
						  double duration)
{
	const char *raw = sp_or(result->text, "");
	size_t encoded_len = strlen(raw);
	const char *text = sp_utf8_replace(raw, encoded_len);
	const struct tool_result_policy *policy = spec->result_policy;
	const char *shown = result->model_text ? result->model_text : text;
	bool oversize = (int64_t)sp_cplen(text) > policy->model_context_chars;
	bool truncated = (int64_t)sp_cplen(shown) > policy->model_context_chars;
	const char *reference = NULL;
	struct tool_result_envelope *envelope;

	/*
	 * A large result is kept whole in the store and only referenced in the
	 * context, so the output stays retrievable without spending the window.
	 */

	if (oversize && policy->store_large_results && context->result_store) {
		struct sp_bytes encoded = { (const uint8_t *)raw, encoded_len };
		struct result_reference *stored;

		stored = result_store_put(context->result_store, encoded, context->task_id,
					  spv_dict_of("tool_name", spv_str(spec->name), "action_id",
						      spv_str(action_id), NULL));

		if (!stored)
			return NULL;

		reference = stored->reference;
	}

	envelope = tool_result_envelope_new();

	if (truncated)
		envelope->model_content = sp_fmt(
			"%s\n\n[tool output limited for model context: %zu bytes; %s",
			sp_cpslice(shown, 0, policy->preview_chars), encoded_len,
			reference ? sp_fmt("full result reference %s]", reference)
				  : "no result store configured]");
	else
		envelope->model_content = shown;

	envelope->tool_call_id = tool_call_id;
	envelope->action_id = action_id;
	envelope->tool_name = spec->name;

	/* A cached result is a success: the call was answered, just not re-run. */

	envelope->success = result->status == TOOL_RESULT_STATUS_OK ||
			    result->status == TOOL_RESULT_STATUS_CACHED;
	envelope->status = result->status;
	envelope->text = text;
	envelope->category = tool_category_str(spec->category);
	envelope->duration_seconds = duration;
	envelope->output_bytes = (int64_t)encoded_len;
	envelope->exit_code = result->exit_code;
	envelope->stdout = result->stdout;
	envelope->stderr = result->stderr;
	envelope->metadata = result->metadata ? spv_copy(result->metadata) : spv_dict();
	envelope->truncated_for_model = truncated;
	envelope->mutation = result->mutation;
	envelope->affected_paths = sp_strv_copy(result->affected_paths);
	envelope->read_paths = sp_strv_copy(result->read_paths);
	envelope->error_category = result->error_category;
	envelope->error_summary = result->error_summary;
	envelope->result_reference = reference;

	return envelope;
}

/**
 * @brief Tells whether a call's original result is still in the active context.
 *
 * Nothing recorded, or a caller that cannot answer, reads as present:
 * assuming the opposite would re-send every cached result.
 *
 * @param context      Execution context of the call.
 * @param ledger       The repeat ledger.
 * @param fingerprint  Signature of the call.
 * @return true while the model can still read the result.
 */

static bool evidence_visible(struct tool_execution_context *context, const sp_val *ledger,
			     const char *fingerprint)
{
	const sp_val *record = spv_get(spv_get(ledger, "evidence"), fingerprint);
	const sp_val *marker = spv_get(record, "tool_call_id");
	bool visible;

	if (!marker || !context->evidence_available)
		return true;

	visible = context->evidence_available(context->evidence_available_ctx,
					      spv_to_str(marker));

	if (sp_err()) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return true;
	}

	return visible;
}

/**
 * @brief Puts a lost observation back, without calling it new.
 *
 * The status stays cached and the count has already been taken. A result
 * too large to send whole comes back as the same preview and reference.
 *
 * @param envelope     Envelope of the cached answer.
 * @param ledger       The repeat ledger.
 * @param fingerprint  Signature of the call.
 * @return A new envelope carrying the recorded evidence, or @p envelope when
 *         none was recorded.
 */

static struct tool_result_envelope *rehydrated(struct tool_result_envelope *envelope,
					       const sp_val *ledger, const char *fingerprint)
{
	const sp_val *record = spv_get(spv_get(ledger, "evidence"), fingerprint);
	const sp_val *content = spv_get(record, "content");
	const sp_val *reference = spv_get(record, "result_reference");
	struct tool_result_envelope *out;

	if (!spv_truthy(content))
		return envelope;

	out = SP_NEW(struct tool_result_envelope);
	*out = *envelope;
	out->text = spv_to_str(content);
	out->model_content = out->text;
	out->result_reference = reference ? spv_to_str(reference) : NULL;
	out->metadata = spv_copy(envelope->metadata);
	spv_set_bool(out->metadata, "rehydrated_evidence", true);

	return out;
}

/**
 * @brief Refuses an identical call that has already had its answer.
 *
 * Announced as a repeated action, and answered with a result the model can
 * act on. terminal says the model was already told once and asked anyway,
 * the caller's cue to end the turn.
 *
 * @param self           Router.
 * @param context        Execution context of the call.
 * @param tool_call_id   Identifier of the call.
 * @param action_id      Action identifier of the call.
 * @param name           Tool name.
 * @param started        When the call started, on the monotonic clock.
 * @param tool_category  Category of the tool.
 * @param argument_keys  Names of the arguments.
 * @param count          How many times the call has been repeated.
 * @param kind           "failed_action_repeated" or "cached_action_repeated".
 * @param text           The refusal.
 * @param terminal       The model has already been told once.
 * @return The refusal envelope.
 */

static struct tool_result_envelope *suppressed_repeat(struct tool_router *self,
						      struct tool_execution_context *context,
						      const char *tool_call_id,
						      const char *action_id, const char *name,
						      double started, const char *tool_category,
						      const struct sp_strv *argument_keys,
						      int64_t count, const char *kind,
						      const char *text, bool terminal)
{
	struct trace_fields fields = { 0 };
	struct tool_result_envelope *envelope;
	struct tool_result_envelope *out;

	fields.status = EVENT_STATUS_DETECTED;
	fields.tool_name = name;
	fields.action_id = action_id;
	fields.metadata = spv_dict_of("kind", spv_str(kind), "repeat_count", spv_int(count),
				      "terminal_repeat", spv_bool(terminal), "argument_keys",
				      spv_from_strv(argument_keys), "arguments_recorded",
				      spv_bool(false), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_REPEATED_ACTION_DETECTED, context->task_id,
			   &fields);
	envelope = early_failure(self, context, tool_call_id, action_id, name, started,
				 TOOL_RESULT_STATUS_DENIED, kind, text, tool_category,
				 argument_keys);
	out = SP_NEW(struct tool_result_envelope);
	*out = *envelope;
	out->metadata = spv_dict_of("suppressed_repeat", spv_bool(true), "repeat_count",
				    spv_int(count), "repeat_kind", spv_str(kind),
				    "terminal_repeat", spv_bool(terminal), "category",
				    spv_str(tool_category), NULL);

	return out;
}

/**
 * @brief Refuses a call before it runs, still emitting a complete
 *        started/failed pair.
 *
 * The pair is emitted by hand rather than through a span: a trace reader
 * must still see a start for every failure.
 *
 * @param self           Router.
 * @param context        Execution context of the call.
 * @param tool_call_id   Identifier of the call.
 * @param action_id      Action identifier of the call.
 * @param name           Tool name.
 * @param started        When the call started, on the monotonic clock.
 * @param status         How the call ended.
 * @param category       Error category of the refusal.
 * @param text           The refusal.
 * @param tool_category  Category of the tool.
 * @param argument_keys  Names of the arguments; NULL for none.
 * @return The refusal envelope.
 */

static struct tool_result_envelope *early_failure(struct tool_router *self,
						  struct tool_execution_context *context,
						  const char *tool_call_id, const char *action_id,
						  const char *name, double started,
						  enum tool_result_status status,
						  const char *category, const char *text,
						  const char *tool_category,
						  const struct sp_strv *argument_keys)
{
	struct trace_fields fields = { 0 };
	struct tool_result_envelope *envelope;
	double duration;
	sp_val *keys = argument_keys ? spv_from_strv(argument_keys) : spv_list();

	fields.status = EVENT_STATUS_STARTED;
	fields.tool_name = name;
	fields.action_id = action_id;
	fields.metadata = spv_dict_of("category", spv_str(tool_category), "argument_keys", keys,
				      "arguments_recorded", spv_bool(false), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_TOOL_CALL_STARTED, context->task_id,
			   &fields);
	fields.status = EVENT_STATUS_FAILED;
	fields.error_category = category;
	fields.error_summary = sp_cpslice(text, 0, 240);
	fields.metadata = spv_dict_of("category", spv_str(tool_category), "argument_keys",
				      spv_copy(keys), "arguments_recorded", spv_bool(false), NULL);
	trace_emitter_emit(context->trace, EVENT_TYPE_TOOL_CALL_FAILED, context->task_id,
			   &fields);

	duration = monotonic() - started;
	hook_manager_on_tool_failure(self->hooks,
				     tool_hook_event_new("on_tool_failure", context->task_id,
							 action_id, name, tool_category,
							 argument_keys, spv_bool(false),
							 tool_result_status_str(status),
							 spv_float(duration), NULL));

	envelope = tool_result_envelope_new();
	envelope->tool_call_id = tool_call_id;
	envelope->action_id = action_id;
	envelope->tool_name = name;
	envelope->success = false;
	envelope->status = status;
	envelope->text = text;
	envelope->model_content = text;
	envelope->category = tool_category;
	envelope->duration_seconds = duration;
	envelope->output_bytes = (int64_t)strlen(text);
	envelope->error_category = category;
	envelope->error_summary = text;

	return envelope;
}

/**
 * @brief Reads a result out of the text protocol older handlers speak.
 *
 * The outcome is encoded in the text: a leading "CANCELLED" is a
 * cancellation, a leading "ERROR" a failure (a timeout when it says "timed
 * out"), a non-zero "(exit N)" a failure, a leading "(ALREADY EXECUTED" a
 * cached answer, anything else a success. A result that is neither ok nor
 * cached takes its status value as error category and the first 240 code
 * points of its first line as error summary.
 *
 * @param text  What the handler produced; NULL reads as "".
 * @return The structured result.
 */

struct tool_handler_result *tool_router_normalize_handler_result(const char *value)
{
	const char *text = sp_or(value, "");
	const struct sp_match *exit_match = sp_re_search_p("\\(exit\\s+(-?\\d+)\\)", 0, text);
	struct tool_handler_result *result = tool_handler_result_new(text);
	sp_val *exit_code = NULL;
	enum tool_result_status status;

	/*
	 * A legacy handler encodes its outcome in the text, so the status is
	 * read back out of the prefix and the trailing exit code.
	 */

	if (exit_match) {
		int64_t code;

		if (sp_parse_int(sp_match_group(exit_match, 1), &code))
			exit_code = spv_int(code);
		else
			exit_code = spv_float(sp_to_float(sp_match_group(exit_match, 1)));
	}

	if (sp_startswith(text, "CANCELLED"))
		status = TOOL_RESULT_STATUS_CANCELLED;
	else if (sp_startswith(text, "ERROR"))
		status = sp_contains(sp_lower(text), "timed out") ? TOOL_RESULT_STATUS_TIMEOUT
								 : TOOL_RESULT_STATUS_FAILED;
	else if (exit_code && !spv_eq(exit_code, spv_int(0)))
		status = TOOL_RESULT_STATUS_FAILED;
	else if (sp_startswith(text, "(ALREADY EXECUTED"))
		status = TOOL_RESULT_STATUS_CACHED;
	else
		status = TOOL_RESULT_STATUS_OK;

	result->status = status;
	result->exit_code = exit_code;

	if (status != TOOL_RESULT_STATUS_OK && status != TOOL_RESULT_STATUS_CACHED) {
		struct sp_strv *lines = sp_splitlines(text, false);

		result->error_category = tool_result_status_str(status);
		result->error_summary = sp_cpslice(lines->len ? lines->items[0] : "", 0, 240);
	}

	return result;
}

/**
 * @brief Checks the arguments against the schema before a handler sees them.
 *
 * An undeclared argument is left alone: the schema states what is required
 * and typed, not that nothing else may be passed.
 *
 * @param spec       Spec of the tool.
 * @param arguments  The call's arguments.
 * @return Why they do not fit, or NULL when they do.
 */

static const char *validate_arguments(const struct tool_spec *spec, const sp_val *arguments)
{
	const sp_val *schema = spec->input_schema;
	const sp_val *properties;
	const sp_val *required;
	const char *name;
	sp_val *value;
	size_t i;

	if (!spv_is_dict(arguments))
		return "arguments must be an object";

	properties = spv_has(schema, "properties") ? spv_get(schema, "properties") : spv_dict();
	required = spv_get(schema, "required");

	for (i = 0; spv_is_list(required) && i < spv_len(required); i++) {
		const char *wanted = spv_to_str(spv_at(required, (int64_t)i));

		if (!spv_has(arguments, wanted))
			return sp_fmt("missing required argument '%s'", wanted);
	}

	SPV_DICT_FOREACH(arguments, name, value) {
		const sp_val *property_schema = spv_get(properties, name);
		const char *type;
		bool fits;

		if (!spv_has(properties, name) || !property_schema)
			continue;

		type = spv_is_str(spv_get(property_schema, "type"))
			       ? spv_as_str(spv_get(property_schema, "type"))
			       : "";

		if (sp_streq(type, "string"))
			fits = spv_is_str(value);
		else if (sp_streq(type, "integer"))
			fits = spv_is_int(value);
		else if (sp_streq(type, "number"))
			fits = spv_is_number(value);
		else if (sp_streq(type, "boolean"))
			fits = spv_is_bool(value);
		else if (sp_streq(type, "array"))
			fits = spv_is_list(value);
		else if (sp_streq(type, "object"))
			fits = spv_is_dict(value);
		else
			continue;

		/* A boolean is never an integer or a number here. */

		if (!fits)
			return sp_fmt("argument '%s' must be %s", name, type);
	}

	return NULL;
}
