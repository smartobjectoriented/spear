/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Failure-isolated, observer-only lifecycle hooks.
 */

#ifndef RUNTIME_HOOKS_H
#define RUNTIME_HOOKS_H

#include <common/sp.h>

/**
 * @brief What a hook is told about one tool call.
 */

struct tool_hook_event {
	const char *phase;		/**< "before_tool", "after_tool" or "on_tool_failure". */
	const char *task_id;
	const char *action_id;
	const char *tool_name;
	const char *category;
	struct sp_strv *argument_keys;	/**< Names only; argument values are never passed. */
	sp_val *success;		/**< Bool; NULL before the call ran. */
	const char *status;		/**< NULL before the call ran. */
	sp_val *duration_seconds;	/**< Float; NULL before the call ran. */
	sp_val *metadata;		/**< Dict; may be NULL. */
};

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
					    sp_val *metadata);

/**
 * @brief Observer contract: a hook is told about a call and cannot block it.
 *
 * A hook that fails leaves an error pending when it returns; the manager
 * records it and carries on.
 */

struct tool_lifecycle_hook {
	void *self;
	void (*before_tool)(void *self, const struct tool_hook_event *event);
	void (*after_tool)(void *self, const struct tool_hook_event *event);
	void (*on_tool_failure)(void *self, const struct tool_hook_event *event);
};

/**
 * @brief Runs observer hooks in registration order; hook failures are isolated.
 */

struct hook_manager {
	struct sp_vec *hooks;		/**< Internal: struct tool_lifecycle_hook *. */
	struct sp_vec *failures;	/**< struct sp_strv * of three items: the method
					 *   notified, the error type name, and the first
					 *   160 characters of its message. */
};

/**
 * @brief Creates a hook manager.
 *
 * @param hooks  struct tool_lifecycle_hook * items, copied; NULL means none.
 * @return The manager, with no recorded failure.
 */

struct hook_manager *hook_manager_new(const struct sp_vec *hooks);

/**
 * @brief Tells every hook a tool call is about to run.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_before_tool(struct hook_manager *self, const struct tool_hook_event *event);

/**
 * @brief Tells every hook a tool call succeeded.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_after_tool(struct hook_manager *self, const struct tool_hook_event *event);

/**
 * @brief Tells every hook a tool call failed or was refused.
 *
 * Never leaves an error pending.
 *
 * @param self   Manager.
 * @param event  Event to pass on.
 */

void hook_manager_on_tool_failure(struct hook_manager *self, const struct tool_hook_event *event);

#endif
