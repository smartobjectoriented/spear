/* SPDX-License-Identifier: Apache-2.0 */
/* Task focus is behavioral guidance, never an authorization boundary. */

#include <client/exploration/task_scope.h>

#include <common/sp_fs.h>

/**
 * @brief Allocates a scope with no focus and no non-goal.
 *
 * @return The scope.
 */

struct task_scope *task_scope_new(void)
{
	struct task_scope *self = SP_NEW(struct task_scope);

	self->focus = sp_strv_new();
	self->non_goals = sp_strv_new();

	return self;
}

/**
 * @brief Words the focus for the system prompt.
 *
 * @param self  Scope.
 * @return The note, which states that the focus is advisory.
 */

char *task_scope_prompt_note(const struct task_scope *self)
{
	const char *focus = sp_or(sp_join(", ", self->focus), "follow the objective");
	const char *non_goals = sp_or(sp_join("; ", self->non_goals), "none specified");

	return sp_fmt("\n\n## Operator task focus (advisory, not access control)\n"
		      "Task: %s\nObjective: %s\n"
		      "Initial focus: %s"
		      "\nNon-goals: %s"
		      "\nExplore dependencies, use existing tools, build and test normally. "
		      "Keep changes relevant to the objective. A necessary change outside "
		      "the initial focus is legitimate: explain its causal connection, "
		      "prefer the smallest useful extension and report it in the final answer. "
		      "Record unrelated findings separately rather than repairing them by default. "
		      "Do not treat this guidance as a filesystem permission or refuse "
		      "a useful operation merely because its path is outside the focus.\n",
		      self->scope_id, self->objective, focus, non_goals);
}

/**
 * @brief Tells whether a project-relative path falls inside the focus.
 *
 * @param focus     Focus entries; a trailing slash marks a subtree.
 * @param relative  Project-relative path.
 * @return true when an entry names the path or a subtree holding it.
 */

static bool in_focus(const struct sp_strv *focus, const char *relative)
{
	for (size_t i = 0; i < focus->len; i++) {
		const char *f = focus->items[i];

		if (sp_streq(relative, sp_rstrip_chars(f, "/")) ||
		    (sp_endswith(f, "/") && sp_startswith(relative, f)))
			return true;
	}

	return false;
}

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
					 const struct sp_strv *paths)
{
	struct sp_strv *outside = sp_strv_new();

	if (!self->focus || self->focus->len == 0)
		return outside;

	for (size_t i = 0; paths && i < paths->len; i++) {
		const char *path = paths->items[i];
		char *absolute, *relative;

		if (sp_empty(path))
			continue;

		absolute = sp_path_abspath(sp_path_join(self->root, path, NULL));
		relative = sp_path_relpath(absolute, self->root);
		if (!relative)
			return NULL;

		/* External scratch and other roots are not classified here. */

		if (sp_streq(relative, "..") || sp_startswith(relative, "../") ||
		    sp_streq(relative, "."))
			continue;

		if (!in_focus(self->focus, relative) && !sp_strv_contains(outside, relative))
			sp_strv_push(outside, relative);
	}

	return outside;
}

/**
 * @brief Creates a monitor for a scope.
 *
 * @param scope  Scope to watch.
 * @return The monitor.
 */

struct scope_monitor *scope_monitor_new(const struct task_scope *scope)
{
	struct scope_monitor *self = SP_NEW(struct scope_monitor);

	self->scope = scope;
	self->seen = sp_set_new();

	return self;
}

/**
 * @brief Records changed paths and returns those worth a reminder.
 *
 * @param self   Monitor.
 * @param paths  Changed paths.
 * @return Up to 8 paths outside the focus not reported before; NULL when
 *         there is none or the monitor has reported its fill.
 */

struct sp_strv *scope_monitor_observe(struct scope_monitor *self, const struct sp_strv *paths)
{
	struct sp_strv *outside = task_scope_outside_focus(self->scope, paths);
	struct sp_strv *fresh = sp_strv_new();
	size_t room;

	if (!outside)
		return NULL;

	for (size_t i = 0; i < outside->len; i++)
		if (!sp_set_has(self->seen, outside->items[i]))
			sp_strv_push(fresh, outside->items[i]);

	if (fresh->len == 0 || sp_set_len(self->seen) >= 256)
		return NULL;

	room = 256 - sp_set_len(self->seen);
	for (size_t i = 0; i < fresh->len && i < room; i++)
		sp_set_add(self->seen, fresh->items[i]);

	return sp_strv_slice(fresh, 0, 8);
}

/**
 * @brief Words the reminder for the model.
 *
 * @param self   Monitor.
 * @param paths  Paths returned by scope_monitor_observe().
 * @return The diagnostic text, the paths as an ASCII JSON list.
 */

char *scope_monitor_diagnostic(const struct scope_monitor *self, const struct sp_strv *paths)
{
	char *listed = sp_json_dumps(spv_from_strv(paths));

	return sp_fmt("Task focus review: observed project changes outside the initial focus: "
		      "%s"
		      ". Check whether they are causally necessary for the objective. "
		      "If so, continue and explain the extension; otherwise avoid further "
		      "unrelated work and report the finding. No permission has changed.",
		      listed);
}

/**
 * @brief Validates one text field of the scope.
 *
 * @param value  Field value.
 * @param limit  Largest length accepted, in characters.
 * @return The stripped text; NULL with a pending error on failure.
 * @exception ValueError when the value is not a non-blank string within the limit.
 */

static char *scope_field(const sp_val *value, size_t limit)
{
	char *stripped;

	if (!spv_is_str(value))
		return static_cast<char*>(sp_raise(&ValueError, "invalid scope text"));

	stripped = sp_strip(value->u.s);
	if (sp_empty(stripped) || sp_cplen(value->u.s) > limit)
		return static_cast<char*>(sp_raise(&ValueError, "invalid scope text"));

	return stripped;
}

/**
 * @brief Validates one list field of the scope.
 *
 * @param raw    Scope object.
 * @param key    Field name; a missing field is an empty list.
 * @param limit  Largest length of an item, in characters.
 * @return The stripped items; NULL with a pending error on failure.
 * @exception ValueError when the field is not a list of at most 64 valid texts.
 */

static struct sp_strv *scope_sequence(const sp_val *raw, const char *key, size_t limit)
{
	struct sp_strv *result = sp_strv_new();
	sp_val *values = spv_has(raw, key) ? spv_get(raw, key) : spv_list();
	sp_val *item;

	if (!spv_is_list(values) || spv_len(values) > 64)
		return static_cast<struct sp_strv*>(sp_raise(&ValueError, "invalid scope list: %s", key));

	SPV_LIST_FOREACH(values, item) {
		char *text = scope_field(item, limit);

		if (!text)
			return NULL;

		sp_strv_push(result, text);
	}

	return result;
}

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

struct task_scope *task_scope_parse_scope(const char *text, const char *root)
{
	static const char *const allowed[] = { "id", "objective", "focus", "non_goals" };
	struct task_scope *scope;
	const char *dup_key = NULL;
	struct sp_strv *focus, *non_goals;
	const char *key;
	sp_val *raw, *value;
	char *scope_id, *objective;

	if (sp_cplen(text) > 32768)
		return static_cast<struct task_scope*>(sp_raise(&ValueError, "scope exceeds 32768 characters"));

	raw = sp_json_loads_dup(text, &dup_key);
	if (sp_err())
		return NULL;

	if (dup_key)
		return static_cast<struct task_scope*>(sp_raise(&ValueError, "duplicate scope field: %s", dup_key));

	if (!spv_is_dict(raw) || !spv_has(raw, "id") || !spv_has(raw, "objective"))
		goto shape;

	SPV_DICT_FOREACH(raw, key, value) {
		bool known = false;

		(void)value;
		for (size_t i = 0; i < SP_ARRAY_LEN(allowed); i++)
			known = known || sp_streq(key, allowed[i]);

		if (!known)
			goto shape;
	}

	focus = scope_sequence(raw, "focus", 1024);
	if (!focus)
		return NULL;

	for (size_t i = 0; i < focus->len; i++) {
		const char *path = focus->items[i];
		struct sp_strv *parts = sp_split(sp_rstrip_chars(path, "/"), "/");
		bool bad = sp_startswith(path, "/");

		for (size_t j = 0; !bad && j < parts->len; j++)
			bad = sp_empty(parts->items[j]) || sp_streq(parts->items[j], ".") ||
			      sp_streq(parts->items[j], "..");

		if (bad)
			return static_cast<struct task_scope*>(sp_raise(&ValueError, "focus paths must be project-relative files or "
				       "subtrees ending in /"));
	}

	root = sp_path_realpath(root);
	if (!root)
		return NULL;

	scope_id = scope_field(spv_get(raw, "id"), 128);
	if (!scope_id)
		return NULL;

	objective = scope_field(spv_get(raw, "objective"), 4096);
	if (!objective)
		return NULL;

	non_goals = scope_sequence(raw, "non_goals", 1024);
	if (!non_goals)
		return NULL;

	scope = task_scope_new();
	scope->root = root;
	scope->scope_id = scope_id;
	scope->objective = objective;
	scope->focus = focus;
	scope->non_goals = non_goals;

	return scope;

shape:
	return static_cast<struct task_scope*>(sp_raise(&ValueError, "scope requires id and objective; optional focus and "
		       "non_goals"));
}
