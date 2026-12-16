/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the task request's validation and defaults. */

#include <client/agent/integration/agent_context.h>
#include <common/sp_test.h>
#include <client/task/task_controller.h>
#include <client/task/working_state.h>

/**
 * @brief A bare context around a fresh working state.
 *
 * @return The context.
 */

static AgentContext *bare_context(void)
{
	AgentContext *context = SP_NEW(AgentContext);

	context->working_state = WorkingState::create("task_1");

	return context;
}

/**
 * @brief A blank objective and a conflicting binding are refused.
 */

static void test_refused(void)
{
	struct task_request_opts opts = TASK_REQUEST_OPTS_INIT;
	AgentContext *context = bare_context();

	SP_EXPECT(TaskRequest::create(" \n", context, NULL, NULL) == NULL);
	SP_EXPECT(sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "task objective must not be empty");
	sp_err_clear();

	context->standard_binding = spv_dict_of("standard_id", spv_str("a"), NULL);
	opts.standard_binding = spv_dict_of("standard_id", spv_str("b"), NULL);
	SP_EXPECT(TaskRequest::create("fix it", context, NULL, &opts) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "task request standard binding mismatch");
	sp_err_clear();
}

/**
 * @brief The defaults, and a binding copied onto the context.
 */

static void test_defaults(void)
{
	struct task_request_opts opts = TASK_REQUEST_OPTS_INIT;
	AgentContext *context = bare_context();
	TaskRequest *request;

	request = TaskRequest::create("fix it", context, Strv::of("/w", NULL), NULL);
	SP_EXPECT(request != NULL);
	if (!request)
		return;

	SP_EXPECT(request->web_enabled && request->memory_write_enabled);
	SP_EXPECT(request->enable_planning && request->enable_compaction);
	SP_EXPECT(request->selected_memory && request->role_aware_tools);
	SP_EXPECT(request->retrieval_available);
	SP_EXPECT(!request->enable_explorer && !request->enable_reviewer);
	SP_EXPECT(!request->coding_core && !request->gitlab_merge_enabled);
	SP_EXPECT_INT(request->project_rules->len, 0);

	opts.standard_binding = spv_dict_of("standard_id", spv_str("b"), NULL);
	SP_EXPECT(TaskRequest::create("fix it", context, NULL, &opts) != NULL);
	SP_EXPECT_STR(sp_json_dumps(context->standard_binding), "{\"standard_id\": \"b\"}");
	SP_EXPECT(context->standard_binding != opts.standard_binding);

	SP_EXPECT_STR(task_status_str(TASK_STATUS_BUDGET_EXHAUSTED), "budget_exhausted");
	SP_EXPECT_STR(task_status_str(TASK_STATUS_BLOCKED), "blocked");
	SP_EXPECT_INT(TaskResult::create()->warnings->len, 0);
}

/**
 * @brief Runs the task controller tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_refused);
	SP_RUN(test_defaults);

	return sp_test_report();
}
