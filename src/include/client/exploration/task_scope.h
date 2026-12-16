/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Task focus is behavioral guidance, never an authorization boundary. */

#ifndef EXPLORATION_TASK_SCOPE_H
#define EXPLORATION_TASK_SCOPE_H

#include <common/sp.h>

class ScopeMonitor;
class TaskScope;

/**
 * @brief The focus the operator gave a task.
 */

class TaskScope {
public:
	const char *root;
	const char *scope_id;
	const char *objective;
	Strv *focus;     /**< project-relative files, or subtrees ending in / */
	Strv *non_goals;

	/**
	 * @brief Allocates a scope with no focus and no non-goal.
	 *
	 * @return The scope.
	 */

	static TaskScope *create();

	/**
	 * @brief Words the focus for the system prompt.
	 *
	 * @return The note, which states that the focus is advisory.
	 */

	char *prompt_note() const;

	/**
	 * @brief Lists the known project changes outside the initial focus.
	 *
	 * Not a complete change audit: paths outside the project root are not
	 * classified.
	 *
	 * @param paths  Changed paths, absolute or relative to the root.
	 * @return The project-relative paths outside the focus, first occurrences in
	 *         order; empty when the scope has no focus.
	 */

	Strv *outside_focus(const Strv *paths) const;

	/**
	 * @brief Reads a task scope from the operator's JSON.
	 *
	 * The object requires id and objective and accepts focus and non_goals;
	 * a repeated field is refused.
	 *
	 * @param text  JSON text, at most 32768 characters.
	 * @param root  Project root; stored resolved.
	 * @return The scope; NULL with a pending error on failure.
	 * @exception ValueError when the text is too long, a field repeats, is
	 *            missing, unknown or invalid, or a focus path is not
	 *            project-relative.
	 * @exception JSONDecodeError when the text is not JSON.
	 */

	static TaskScope *parse_scope(const char *text, const char *root);
};

/**
 * @brief A bounded, non-blocking reminder after observed changes.
 */

class ScopeMonitor {
public:
	const TaskScope *scope;
	Set *seen; /**< internal: paths already reported, at most 256 */

	/**
	 * @brief Creates a monitor for a scope.
	 *
	 * @param scope  Scope to watch.
	 * @return The monitor.
	 */

	static ScopeMonitor *create(const TaskScope *scope);

	/**
	 * @brief Records changed paths and returns those worth a reminder.
	 *
	 * @param paths  Changed paths.
	 * @return Up to 8 paths outside the focus not reported before; NULL when
	 *         there is none or the monitor has reported its fill.
	 */

	Strv *observe(const Strv *paths);

	/**
	 * @brief Words the reminder for the model.
	 *
	 * @param paths  Paths returned by ScopeMonitor::observe().
	 * @return The diagnostic text, the paths as an ASCII JSON list.
	 */

	char *diagnostic(const Strv *paths) const;
};

#endif
