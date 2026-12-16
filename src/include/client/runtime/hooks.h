/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Failure-isolated, observer-only lifecycle hooks.
 */

#ifndef RUNTIME_HOOKS_H
#define RUNTIME_HOOKS_H

#include <common/sp.h>

class HookManager;
class ToolHookEvent;
class ToolLifecycleHook;

/**
 * @brief What a hook is told about one tool call.
 */

class ToolHookEvent {
public:
	const char *phase;		/**< "before_tool", "after_tool" or "on_tool_failure". */
	const char *task_id;
	const char *action_id;
	const char *tool_name;
	const char *category;
	Strv *argument_keys;	/**< Names only; argument values are never passed. */
	sp_val *success;		/**< Bool; NULL before the call ran. */
	const char *status;		/**< NULL before the call ran. */
	sp_val *duration_seconds;	/**< Float; NULL before the call ran. */
	sp_val *metadata;		/**< Dict; may be NULL. */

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

	static ToolHookEvent *create(const char *phase, const char *task_id,
					      const char *action_id, const char *tool_name,
					      const char *category,
					      const Strv *argument_keys, sp_val *success,
					      const char *status, sp_val *duration_seconds,
					      sp_val *metadata);
};

/**
 * @brief Observer contract: a hook is told about a call and cannot block it.
 *
 * A hook that fails leaves an error pending when it returns; the manager
 * records it and carries on. A method a hook does not override fails with
 * AttributeError, which the manager records the same way.
 */

class ToolLifecycleHook : public Object {
public:
	/**
	 * @brief Told that a call is about to run.
	 *
	 * @param event  The call.
	 */

	virtual void before_tool(const ToolHookEvent *event);

	/**
	 * @brief Told that a call has run.
	 *
	 * @param event  The call and its outcome.
	 */

	virtual void after_tool(const ToolHookEvent *event);

	/**
	 * @brief Told that a call failed.
	 *
	 * @param event  The call and its failure.
	 */

	virtual void on_tool_failure(const ToolHookEvent *event);
};

/**
 * @brief Runs observer hooks in registration order; hook failures are isolated.
 */

class HookManager {
public:
	Vec *hooks;		/**< Internal: ToolLifecycleHook *. */
	Vec *failures;	/**< Strv * of three items: the method
					 *   notified, the error type name, and the first
					 *   160 characters of its message. */

	/**
	 * @brief Creates a hook manager.
	 *
	 * @param hooks  struct tool_lifecycle_hook * items, copied; NULL means none.
	 * @return The manager, with no recorded failure.
	 */

	static HookManager *create(const Vec *hooks);

	/**
	 * @brief Tells every hook a tool call is about to run.
	 *
	 * Never leaves an error pending.
	 *
	 * @param event  Event to pass on.
	 */

	void before_tool(const ToolHookEvent *event);

	/**
	 * @brief Tells every hook a tool call succeeded.
	 *
	 * Never leaves an error pending.
	 *
	 * @param event  Event to pass on.
	 */

	void after_tool(const ToolHookEvent *event);

	/**
	 * @brief Tells every hook a tool call failed or was refused.
	 *
	 * Never leaves an error pending.
	 *
	 * @param event  Event to pass on.
	 */

	void on_tool_failure(const ToolHookEvent *event);
};

#endif
