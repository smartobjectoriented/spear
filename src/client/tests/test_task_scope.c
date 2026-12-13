/* SPDX-License-Identifier: Apache-2.0 */
/* Checks the reading of a task scope and the changes found outside its focus. */

#include <common/sp_test.h>

#include <client/exploration/task_scope.h>

/**
 * @brief Checks parsing, the focus test and the monitor's reminder.
 */

static void test_scope(void)
{
	struct task_scope *s = task_scope_parse_scope(
		"{\"id\":\" t1 \",\"objective\":\"fix\",\"focus\":[\"src/\",\"README.md\"],"
		"\"non_goals\":[\"docs\"]}", "/tmp");
	struct scope_monitor *mon;
	struct sp_strv *fresh;

	SP_EXPECT_STR(s->scope_id, "t1");
	SP_EXPECT_STR(sp_join("|", task_scope_outside_focus(s, sp_strv_of(
				"src/a.c", "lib/b.c", "README.md", "/etc/x", "lib/b.c", "src",
				NULL))),
		      "lib/b.c");
	SP_EXPECT(sp_startswith(task_scope_prompt_note(s),
				"\n\n## Operator task focus (advisory, not access control)\n"
				"Task: t1\nObjective: fix\nInitial focus: src/, README.md\n"
				"Non-goals: docs\nExplore dependencies"));
	mon = scope_monitor_new(s);
	fresh = scope_monitor_observe(mon, sp_strv_of("lib/b.c", "x/y", NULL));
	SP_EXPECT_STR(scope_monitor_diagnostic(mon, fresh),
		      "Task focus review: observed project changes outside the initial focus: "
		      "[\"lib/b.c\", \"x/y\"]. Check whether they are causally necessary for the "
		      "objective. If so, continue and explain the extension; otherwise avoid "
		      "further unrelated work and report the finding. No permission has changed.");
	SP_EXPECT(scope_monitor_observe(mon, sp_strv_of("lib/b.c", NULL)) == NULL);
}

/**
 * @brief Checks the errors of malformed scopes.
 */

static void test_errors(void)
{
	static const char *const bad[][2] = {
		{ "{\"id\":\"a\"}", "scope requires id and objective; optional focus and non_goals" },
		{ "{\"id\":\"a\",\"objective\":\"b\",\"focus\":[\"../x\"]}",
		  "focus paths must be project-relative files or subtrees ending in /" },
		{ "{\"id\":\"a\",\"id\":\"b\"}", "duplicate scope field: id" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(bad); i++) {
		SP_EXPECT(task_scope_parse_scope(bad[i][0], "/tmp") == NULL);
		SP_EXPECT_STR(sp_err_msg(), bad[i][1]);
		sp_err_clear();
	}
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_scope);
	SP_RUN(test_errors);

	return sp_test_report();
}
