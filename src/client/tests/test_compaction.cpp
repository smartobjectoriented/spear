/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the compaction policy, the extractive summarizer and projection checks. */

#include <client/runtime/compaction.h>
#include <common/sp_test.h>
#include <client/task/working_state.h>

/**
 * @brief Invalid policies are refused; the trigger weighs pressure and size.
 */

static void test_policy(void)
{
	struct compaction_policy init = COMPACTION_POLICY_DEFAULT, *p;

	init.pressure_threshold = 0;
	SP_EXPECT(compaction_policy_new(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "pressure threshold must be in (0, 1]");
	sp_err_clear();

	init = (struct compaction_policy)COMPACTION_POLICY_DEFAULT;
	init.max_summary_chars = 0;
	SP_EXPECT(compaction_policy_new(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "max_summary_chars must be positive");
	sp_err_clear();

	init = (struct compaction_policy)COMPACTION_POLICY_DEFAULT;
	init.max_retries = -2;
	SP_EXPECT(compaction_policy_new(&init) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "max_retries must be non-negative");
	sp_err_clear();

	p = compaction_policy_new(NULL);
	SP_EXPECT(compaction_policy_triggered(p, 80, 100, 128));
	SP_EXPECT(!compaction_policy_triggered(p, 79, 100, 500));
	SP_EXPECT(compaction_policy_triggered(p, 10, 0, 128));
	p->mode = COMPACTION_MODE_MANUAL;
	SP_EXPECT(compaction_policy_triggered(p, 0, 0, 1));
}

/**
 * @brief The fallback summary keeps the tail, counted in characters.
 */

static void test_extractive(void)
{
	struct extractive_summarizer *s = extractive_summarizer_new();

	SP_EXPECT_STR(extractive_summarizer_summarize(s, NULL, "\xC3\xA9\xC3\xA9", "abcdef", 4),
		      "{\"narrative_summary\": \"cdef\"}");
	SP_EXPECT_STR(extractive_summarizer_summarize(s, NULL, "\xC3\xA9\xC3\xA9", "ab", 4),
		      "{\"narrative_summary\": \"\xC3\xA9\\nab\"}");
	SP_EXPECT_STR(extractive_summarizer_summarize(s, NULL, NULL, "", 4),
		      "{\"narrative_summary\": \"\"}");
}

/**
 * @brief A claimed projection is re-typed field by field.
 */

static void test_from_val(void)
{
	struct working_state *state = working_state_start("t1", "obj", NULL, NULL);
	struct structured_compaction_state *x = structured_compaction_state_from_working_state(state);
	char *text = sp_json_dumps(structured_compaction_state_to_val(x));
	sp_val *raw;

	SP_EXPECT_STR(text, "{\"schema_version\": 1, \"task_id\": \"t1\", \"objective\": \"obj\", "
		      "\"user_constraints\": [], \"acceptance_criteria\": [], \"plan\": [], "
		      "\"discoveries\": [], \"decisions\": [], \"important_actions\": [], "
		      "\"unresolved_failures\": [], \"verifications\": [], \"files_read\": [], "
		      "\"files_modified\": [], \"files_created\": [], \"files_deleted\": [], "
		      "\"open_work\": [], \"evidence\": [], \"terminal_status\": \"running\"}");
	SP_EXPECT(structured_compaction_state_from_val(sp_json_loads(text)) != NULL);

	raw = sp_json_loads(text);
	spv_set(raw, "verifications", sp_json_loads(
			"[{\"verification_id\": \"v\", \"kind\": \"k\", \"executed\": true, "
			"\"outcome\": \"passed\", \"mutation_generation\": null}]"));
	SP_EXPECT(structured_compaction_state_from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "malformed structured_state: int() argument must be a string, "
		      "a bytes-like object or a real number, not 'NoneType'");
	sp_err_clear();

	spv_set(raw, "verifications", sp_json_loads(
			"[{\"verification_id\": \"v\", \"kind\": \"k\", \"executed\": true, "
			"\"outcome\": \"passed\", \"mutation_generation\": \"x\"}]"));
	SP_EXPECT(structured_compaction_state_from_val(raw) == NULL);
	SP_EXPECT(sp_err_is(&ValueError) && !sp_err_is(&CompactionError));
	SP_EXPECT_STR(sp_err_msg(), "invalid literal for int() with base 10: 'x'");
	sp_err_clear();

	raw = sp_json_loads(text);
	spv_set(raw, "important_actions", sp_json_loads(
			"[{\"action_id\": \"a\", \"kind\": \"k\", \"name\": \"n\", \"status\": \"s\", "
			"\"exit_code\": true}]"));
	SP_EXPECT(structured_compaction_state_from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "exit_code must be an integer or null");
	sp_err_clear();

	raw = sp_json_loads(text);
	spv_set(raw, "files_read", spv_str("ab"));
	SP_EXPECT(structured_compaction_state_from_val(raw) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "files_read must be an array of text");
	sp_err_clear();

	SP_EXPECT(structured_compaction_state_from_val(spv_list()) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "structured_state must be an object");
	sp_err_clear();
}

/**
 * @brief A narrative may not claim a pass the working state does not hold.
 */

static void test_validate(void)
{
	struct working_state *state = working_state_start("t1", "obj", NULL, NULL);
	struct structured_compaction_state *x = structured_compaction_state_from_working_state(state);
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
