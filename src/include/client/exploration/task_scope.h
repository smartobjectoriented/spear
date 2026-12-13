/* SPDX-License-Identifier: Apache-2.0 */
/* Task focus is behavioral guidance, never an authorization boundary. */

#ifndef EXPLORATION_TASK_SCOPE_H
#define EXPLORATION_TASK_SCOPE_H

#include <common/sp.h>

/**
 * @brief The focus the operator gave a task.
 */

struct task_scope {
	const char *root;
	const char *scope_id;
	const char *objective;
	struct sp_strv *focus;     /**< project-relative files, or subtrees ending in / */
	struct sp_strv *non_goals;
};

/**
 * @brief Allocates a scope with no focus and no non-goal.
 *
 * @return The scope.
 */

struct task_scope *task_scope_new(void);

/**
 * @brief Words the focus for the system prompt.
 *
 * @param self  Scope.
 * @return The note, which states that the focus is advisory.
 */

char *task_scope_prompt_note(const struct task_scope *self);

/**
 * @brief Lists the known project changes outside the initial focus.
 *
 * Not a complete change audit: paths outside the project root are not
 * classified.
 *
 * @param self   Scope.
 * @param paths  Changed paths, absolute or relative to the root.
 * @return The project-relative paths outside the focus, first occurrences in
 *         order; empty when the scope has no focus.
 */

struct sp_strv *task_scope_outside_focus(const struct task_scope *self,
					 const struct sp_strv *paths);

/**
 * @brief A bounded, non-blocking reminder after observed changes.
 */

struct scope_monitor {
	const struct task_scope *scope;
	struct sp_set *seen; /**< internal: paths already reported, at most 256 */
};

/**
 * @brief Creates a monitor for a scope.
 *
 * @param scope  Scope to watch.
 * @return The monitor.
 */

struct scope_monitor *scope_monitor_new(const struct task_scope *scope);

/**
 * @brief Records changed paths and returns those worth a reminder.
 *
 * @param self   Monitor.
 * @param paths  Changed paths.
 * @return Up to 8 paths outside the focus not reported before; NULL when
 *         there is none or the monitor has reported its fill.
 */

struct sp_strv *scope_monitor_observe(struct scope_monitor *self, const struct sp_strv *paths);

/**
 * @brief Words the reminder for the model.
 *
 * @param self   Monitor.
 * @param paths  Paths returned by scope_monitor_observe().
 * @return The diagnostic text, the paths as an ASCII JSON list.
 */

char *scope_monitor_diagnostic(const struct scope_monitor *self, const struct sp_strv *paths);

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

struct task_scope *task_scope_parse_scope(const char *text, const char *root);

#endif
