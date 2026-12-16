/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

ToolHookEvent *ToolHookEvent::create(const char *phase, const char *task_id,
					      const char *action_id, const char *tool_name,
					      const char *category,
					      const Strv *argument_keys, sp_val *success,
					      const char *status, sp_val *duration_seconds,
					      sp_val *metadata)
{
	ToolHookEvent *self = SP_NEW(ToolHookEvent);

	self->phase = phase;
	self->task_id = task_id;
	self->action_id = action_id;
	self->tool_name = tool_name;
	self->category = category;
	self->argument_keys = argument_keys ? argument_keys->copy() : Strv::create();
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

HookManager *HookManager::create(const Vec *hooks)
{
	HookManager *self = SP_NEW(HookManager);

	self->hooks = hooks ? hooks->copy() : Vec::create();
	self->failures = Vec::create();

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

static void notify(HookManager *self, enum hook_method method,
		   const ToolHookEvent *event)
{
	const char *name = hook_method_names[method];
	size_t i;

	for (i = 0; i < self->hooks->len; i++) {
		ToolLifecycleHook *hook = SP_VEC_AT(ToolLifecycleHook, self->hooks, i);

		if (method == HOOK_BEFORE_TOOL)
			hook->before_tool(event);
		else if (method == HOOK_AFTER_TOOL)
			hook->after_tool(event);
		else
			hook->on_tool_failure(event);

		if (!sp_err())
			continue;

		if (!sp_err_is(&Exception))
			return;

		self->failures->push(
			    Strv::of(name, sp_err_type()->name,
				       sp_cpslice(sp_err_msg(), 0, 160), NULL));
		sp_err_clear();
	}
}

/**
 * @brief Raises the AttributeError of a hook method left out.
 *
 * @param name  The method.
 */

static void missing(const char *name)
{
	sp_raise(&AttributeError, "'tool_lifecycle_hook' object has no attribute %s", sp_repr(name));
}

/**
 * @brief A hook that does not watch calls starting.
 *
 * @param event  Ignored.
 */

void ToolLifecycleHook::before_tool(const ToolHookEvent *event)
{
	missing("before_tool");
}

/**
 * @brief A hook that does not watch calls ending.
 *
 * @param event  Ignored.
 */

void ToolLifecycleHook::after_tool(const ToolHookEvent *event)
{
	missing("after_tool");
}

/**
 * @brief A hook that does not watch failures.
 *
 * @param event  Ignored.
 */

void ToolLifecycleHook::on_tool_failure(const ToolHookEvent *event)
{
	missing("on_tool_failure");
}

/**
 * @brief Tells every hook a tool call is about to run.
 *
 * Never leaves an error pending.
 *
 * @param event  Event to pass on.
 */

void HookManager::before_tool(const ToolHookEvent *event)
{
	notify(this, HOOK_BEFORE_TOOL, event);
}

/**
 * @brief Tells every hook a tool call succeeded.
 *
 * Never leaves an error pending.
 *
 * @param event  Event to pass on.
 */

void HookManager::after_tool(const ToolHookEvent *event)
{
	notify(this, HOOK_AFTER_TOOL, event);
}

/**
 * @brief Tells every hook a tool call failed or was refused.
 *
 * Never leaves an error pending.
 *
 * @param event  Event to pass on.
 */

void HookManager::on_tool_failure(const ToolHookEvent *event)
{
	notify(this, HOOK_ON_TOOL_FAILURE, event);
}
