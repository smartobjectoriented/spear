/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Failure-isolated, observer-only lifecycle hooks.
 */

#include <client/runtime/hooks.h>

/**
 * @brief Which entry of a hook a notification goes to.
 */

enum hook_method {
	HOOK_BEFORE_TOOL,
	HOOK_AFTER_TOOL,
	HOOK_ON_TOOL_FAILURE,
};

static const char *const hook_method_names[] = {
	"before_tool", /* HOOK_BEFORE_TOOL */
	"after_tool", /* HOOK_AFTER_TOOL */
	"on_tool_failure", /* HOOK_ON_TOOL_FAILURE */
};
static_assert(HOOK_BEFORE_TOOL == 0 && HOOK_AFTER_TOOL == 1 && HOOK_ON_TOOL_FAILURE == 2, "the table follows the order of its enum");

/**
 * @brief Creates a hook event.
 *
 * @param phase             Lifecycle point the event describes.
 * @param task_id           Task the call belongs to.
 * @param action_id         Identifier of the call.
 * @param tool_name         Tool called.
 * @param category          Category of the tool.
 * @param argument_keys     Argument names; NULL means none.
 * @param success           Bool outcome; NULL when not known yet.
 * @param status            Result status; NULL when not known yet.
 * @param duration_seconds  Float duration; NULL when not known yet.
 * @param metadata          Extra dict; may be NULL.
 * @return The event.
 */

struct tool_hook_event *tool_hook_event_new(const char *phase, const char *task_id,
					    const char *action_id, const char *tool_name,
					    const char *category,
					    const struct sp_strv *argument_keys, sp_val *success,
					    const char *status, sp_val *duration_seconds,
					    sp_val *metadata)
{
	struct tool_hook_event *self = SP_NEW(struct tool_hook_event);

	self->phase = phase;
	self->task_id = task_id;
	self->action_id = action_id;
	self->tool_name = tool_name;
	self->category = category;
	self->argument_keys = argument_keys ? sp_strv_copy(argument_keys) : sp_strv_new();
	self->success = success;
	self->status = status;
	self->duration_seconds = duration_seconds;
	self->metadata = metadata;

	return self;
}

/**
 * @brief Creates a hook manager.
 *
 * @param hooks  struct tool_lifecycle_hook * items, copied; NULL means none.
 * @return The manager, with no recorded failure.
 */

struct hook_manager *hook_manager_new(const struct sp_vec *hooks)
{
	struct hook_manager *self = SP_NEW(struct hook_manager);

	self->hooks = hooks ? sp_vec_copy(hooks) : sp_vec_new();
	self->failures = sp_vec_new();

	return self;
}

/**
 * @brief Calls one entry of every hook, in registration order.
 *
 * A hook is an observer: one that fails is recorded and stepped over, so a
 * faulty hook can never stop a tool from running or reporting. Only an error
 * that is not an Exception, an interrupt for instance, is left pending.
 *
 * @param self    Manager.
 * @param method  Entry to call.
 * @param event   Event to pass on.
 */

static void notify(struct hook_manager *self, enum hook_method method,
		   const struct tool_hook_event *event)
{
	const char *name = hook_method_names[method];
	size_t i;

	for (i = 0; i < self->hooks->len; i++) {
		struct tool_lifecycle_hook *hook = SP_VEC_AT(struct tool_lifecycle_hook, self->hooks, i);
		void (*entry)(void *self, const struct tool_hook_event *event);

		entry = method == HOOK_BEFORE_TOOL ? hook->before_tool
		      : method == HOOK_AFTER_TOOL ? hook->after_tool
		      : hook->on_tool_failure;

		if (entry)
			entry(hook->self, event);
		else
			sp_raise(&AttributeError, "'tool_lifecycle_hook' object has no attribute %s",
				 sp_repr(name));

		if (!sp_err())
			continue;

		if (!sp_err_is(&Exception))
			return;

		sp_vec_push(self->failures,
			    sp_strv_of(name, sp_err_type()->name,
				       sp_cpslice(sp_err_msg(), 0, 160), NULL));
		sp_err_clear();
	}
}

/**
 * @brief Tells every hook a tool call is about to run.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_before_tool(struct hook_manager *self, const struct tool_hook_event *event)
{
	notify(self, HOOK_BEFORE_TOOL, event);
}

/**
 * @brief Tells every hook a tool call succeeded.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_after_tool(struct hook_manager *self, const struct tool_hook_event *event)
{
	notify(self, HOOK_AFTER_TOOL, event);
}

/**
 * @brief Tells every hook a tool call failed or was refused.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_on_tool_failure(struct hook_manager *self, const struct tool_hook_event *event)
{
	notify(self, HOOK_ON_TOOL_FAILURE, event);
}
