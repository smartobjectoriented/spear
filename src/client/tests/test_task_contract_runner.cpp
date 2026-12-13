/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the validation done by the task contract runner's types. */

#include <client/evidence/task_contract.h>
#include <common/sp_test.h>
#include <client/task/task_contract_runner.h>

/**
 * @brief Checks that the last call failed with a given error, and clears it.
 *
 * @param ok       Whether the call returned a result.
 * @param type     Exception expected.
 * @param message  Its message.
 */

static void expect_error(bool ok, const struct sp_exc_type *type, const char *message)
{
	SP_EXPECT(!ok);
	SP_EXPECT(sp_err_type() == type);
	SP_EXPECT_STR(sp_err_msg(), message);
	sp_err_clear();
}

/**
 * @brief Builds a check spec without the contract module's validation.
 *
 * @param check_id  Identifier.
 * @param required  Whether the check is required.
 * @return The spec.
 */

static struct check_spec *spec(const char *check_id, bool required)
{
	struct check_spec *s = SP_NEW(struct check_spec);

	s->check_id = check_id;
	s->required = required;
	s->scope = "s";

	return s;
}

/**
 * @brief A generation source returning the value it is handed.
 *
 * @param ctx  The value.
 * @return ctx.
 */

static sp_val *fixed_generation(void *ctx)
{
	return static_cast<sp_val*>(ctx);
}

/**
 * @brief Inconsistent check runs are refused.
 */

static void test_check_run(void)
{
	expect_error(check_run_new(CHECK_RUN_STATUS_COMPLETED, spv_bool(true), NULL), &TypeError,
		     "exit_code must be a real int or None, not bool");
	expect_error(check_run_new(CHECK_RUN_STATUS_COMPLETED, spv_float(1.0), NULL), &TypeError,
		     "exit_code must be a real int or None, not float");
	expect_error(check_run_new(CHECK_RUN_STATUS_COMPLETED, NULL, NULL), &ValueError,
		     "a completed check run must carry an exit code");
	expect_error(check_run_new(CHECK_RUN_STATUS_COMPLETED, spv_int(0), "x"), &ValueError,
		     "a completed check run must not be blocked");
	expect_error(check_run_new(CHECK_RUN_STATUS_BLOCKED, spv_int(0), NULL), &ValueError,
		     "a blocked check run must not carry an exit code");
	expect_error(check_run_new(CHECK_RUN_STATUS_BLOCKED, NULL, "  "), &ValueError,
		     "a blocked check run must say why it was blocked");
	SP_EXPECT(check_run_new(CHECK_RUN_STATUS_COMPLETED, spv_int(2), NULL) != NULL);
}

/**
 * @brief Declarations are validated and list their commands in order.
 */

static void test_declaration(void)
{
	struct declared_check *a = declared_check_new(spec("a", true), "make");
	struct declared_check *b = declared_check_new(spec("b", false), "test");
	struct sp_vec *checks = sp_vec_new();
	struct task_contract_declaration *declaration;

	expect_error(declared_check_new(spec("a", true), " \t"), &ValueError,
		     "a declared check must bind a non-empty command");

	sp_vec_push(checks, a);
	sp_vec_push(checks, a);
	expect_error(task_contract_declaration_new("c", checks), &ValueError,
		     "duplicate check id: 'a'");
	expect_error(task_contract_declaration_new("c", sp_vec_new()), &ValueError,
		     "a declaration must bind at least one check");

	checks = sp_vec_new();
	sp_vec_push(checks, b);
	expect_error(task_contract_declaration_new("c", checks), &ValueError,
		     "a declaration must include at least one required check");

	checks = sp_vec_new();
	sp_vec_push(checks, a);
	sp_vec_push(checks, b);
	declaration = task_contract_declaration_new("c", checks);
	SP_EXPECT_STR(sp_json_dumps(task_contract_declaration_commands(declaration)),
		      "[[\"a\", \"make\"], [\"b\", \"test\"]]");
}

/**
 * @brief A generation that is not a non-negative int stops the run.
 */

static void test_generation(void)
{
	struct sp_vec *checks = sp_vec_new();
	struct task_contract_declaration *declaration;
	struct contract_runner *runner;

	sp_vec_push(checks, declared_check_new(spec("a", true), "make"));
	declaration = task_contract_declaration_new("c", checks);

	runner = contract_runner_new(declaration, NULL, NULL, fixed_generation, spv_bool(true),
				     NULL, NULL);
	expect_error(contract_runner_run(runner) != NULL, &TypeError,
		     "generation must be a real int, got bool");

	runner = contract_runner_new(declaration, NULL, NULL, fixed_generation, spv_int(-1),
				     NULL, NULL);
	expect_error(contract_runner_run(runner) != NULL, &ValueError,
		     "generation must be non-negative");
}

/**
 * @brief Runs the task contract runner tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_check_run);
	SP_RUN(test_declaration);
	SP_RUN(test_generation);

	return sp_test_report();
}
