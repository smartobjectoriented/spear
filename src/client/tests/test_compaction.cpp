/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the compaction policy, the extractive summarizer and projection checks. */

#include <client/runtime/compaction.h>
#include <common/sp_test.h>
#include <client/task/working_state.h>

/**
 * @brief Invalid policies are refused; the trigger weighs pressure and size.
 */

static void test_policy(void)
{
	CompactionPolicy init = COMPACTION_POLICY_DEFAULT, *p;

	init.pressure_threshold = 0;
	SP_EXPECT(CompactionPolicy::create(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "pressure threshold must be in (0, 1]");
	sp_err_clear();

	init = (CompactionPolicy)COMPACTION_POLICY_DEFAULT;
	init.max_summary_chars = 0;
	SP_EXPECT(CompactionPolicy::create(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "max_summary_chars must be positive");
	sp_err_clear();

	init = (CompactionPolicy)COMPACTION_POLICY_DEFAULT;
	init.max_retries = -2;
	SP_EXPECT(CompactionPolicy::create(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "max_retries must be non-negative");
	sp_err_clear();

	p = CompactionPolicy::create(NULL);
	SP_EXPECT(p->triggered(80, 100, 128));
	SP_EXPECT(!p->triggered(79, 100, 500));
	SP_EXPECT(p->triggered(10, 0, 128));
	p->mode = COMPACTION_MODE_MANUAL;
	SP_EXPECT(p->triggered(0, 0, 1));
}

/**
 * @brief The fallback summary keeps the tail, counted in characters.
 */

static void test_extractive(void)
{
	ExtractiveSummarizer *s = ExtractiveSummarizer::create();

	SP_EXPECT_STR(s->summarize(NULL, "\xC3\xA9\xC3\xA9", "abcdef", 4),
		      "{\"narrative_summary\": \"cdef\"}");
	SP_EXPECT_STR(s->summarize(NULL, "\xC3\xA9\xC3\xA9", "ab", 4),
		      "{\"narrative_summary\": \"\xC3\xA9\\nab\"}");
	SP_EXPECT_STR(s->summarize(NULL, NULL, "", 4),
		      "{\"narrative_summary\": \"\"}");
}

/**
 * @brief A claimed projection is re-typed field by field.
 */

static void test_from_val(void)
{
	WorkingState *state = WorkingState::start("t1", "obj", NULL, NULL);
	StructuredCompactionState *x = StructuredCompactionState::from_working_state(state);
	char *text = sp_json_dumps(x->to_val());
	sp_val *raw;

	SP_EXPECT_STR(text, "{\"schema_version\": 1, \"task_id\": \"t1\", \"objective\": \"obj\", "
		      "\"user_constraints\": [], \"acceptance_criteria\": [], \"plan\": [], "
		      "\"discoveries\": [], \"decisions\": [], \"important_actions\": [], "
		      "\"unresolved_failures\": [], \"verifications\": [], \"files_read\": [], "
		      "\"files_modified\": [], \"files_created\": [], \"files_deleted\": [], "
		      "\"open_work\": [], \"evidence\": [], \"terminal_status\": \"running\"}");
	SP_EXPECT(StructuredCompactionState::from_val(sp_json_loads(text)) != NULL);

	raw = sp_json_loads(text);
	spv_set(raw, "verifications", sp_json_loads(
			"[{\"verification_id\": \"v\", \"kind\": \"k\", \"executed\": true, "
			"\"outcome\": \"passed\", \"mutation_generation\": null}]"));
	SP_EXPECT(StructuredCompactionState::from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "malformed structured_state: int() argument must be a string, "
		      "a bytes-like object or a real number, not 'NoneType'");
	sp_err_clear();

	spv_set(raw, "verifications", sp_json_loads(
			"[{\"verification_id\": \"v\", \"kind\": \"k\", \"executed\": true, "
			"\"outcome\": \"passed\", \"mutation_generation\": \"x\"}]"));
	SP_EXPECT(StructuredCompactionState::from_val(raw) == NULL);
	SP_EXPECT(sp_err_is(&ValueError) && !sp_err_is(&CompactionError));
	SP_EXPECT_STR(sp_err_msg(), "invalid literal for int() with base 10: 'x'");
	sp_err_clear();

	raw = sp_json_loads(text);
	spv_set(raw, "important_actions", sp_json_loads(
			"[{\"action_id\": \"a\", \"kind\": \"k\", \"name\": \"n\", \"status\": \"s\", "
			"\"exit_code\": true}]"));
	SP_EXPECT(StructuredCompactionState::from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "exit_code must be an integer or null");
	sp_err_clear();

	raw = sp_json_loads(text);
	spv_set(raw, "files_read", spv_str("ab"));
	SP_EXPECT(StructuredCompactionState::from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "files_read must be an array of text");
	sp_err_clear();

	SP_EXPECT(StructuredCompactionState::from_val(spv_list()) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "structured_state must be an object");
	sp_err_clear();
}

/**
 * @brief A narrative may not claim a pass the working state does not hold.
 */

static void test_validate(void)
{
	WorkingState *state = WorkingState::start("t1", "obj", NULL, NULL);
	StructuredCompactionState *x = StructuredCompactionState::from_working_state(state);
	struct compaction_validation_result *v;

	v = compaction_validate_compaction(state, x, "All tests passed.", NULL);
	SP_EXPECT(!v->valid);
	SP_EXPECT_STR(sp_join("|", v->errors), "narrative invents passed verification");
	v = compaction_validate_compaction(state, x, "Nothing ran.", NULL);
	SP_EXPECT(v->valid);
	v = compaction_validate_compaction(state, x, "the bench clearly passed", x);
	SP_EXPECT(!v->valid);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_policy);
	SP_RUN(test_extractive);
	SP_RUN(test_from_val);
	SP_RUN(test_validate);

	return sp_test_report();
}
