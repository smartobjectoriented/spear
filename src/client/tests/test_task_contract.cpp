/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the task contract: per-check status, the whole outcome, and refused inputs. */

#include <client/evidence/task_contract.h>
#include <common/sp_test.h>

/**
 * @brief Builds the contract the checks use: one required check, two optional ones.
 *
 * @return The contract.
 */

static struct task_contract *contract(void)
{
	struct sp_vec *checks = sp_vec_new();

	sp_vec_push(checks, check_spec_new("build", true, "repo"));
	sp_vec_push(checks, check_spec_new("lint", false, "repo"));
	sp_vec_push(checks, check_spec_new("broad", false, "all"));

	return task_contract_new("c", checks);
}

/**
 * @brief Builds a vector of observations from a NULL-terminated list.
 *
 * @param first  First observation.
 * @return The vector.
 */

static struct sp_vec *observations(struct task_contract_observation *first, ...)
{
	struct sp_vec *found = sp_vec_new();
	struct task_contract_observation *obs;
	va_list ap;

	va_start(ap, first);

	for (obs = first; obs; obs = va_arg(ap, struct task_contract_observation *))
		sp_vec_push(found, obs);

	va_end(ap);

	return found;
}

/**
 * @brief Writes an evaluation as "outcome check:status:detail ...".
 *
 * @param e  The evaluation.
 * @return The text.
 */

static char *show(const struct contract_evaluation *e)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	sp_buf_add(buf, contract_outcome_str(e->outcome));

	for (i = 0; i < e->results->len; i++) {
		const struct check_result *r = static_cast<const struct check_result*>(e->results->items[i]);

		sp_buf_addf(buf, " %s:%s:%s", r->check_id, check_status_str(r->status), r->detail);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Three evaluations whose outcomes the reference implementation gave.
 */

static void test_evaluate(void)
{
	struct task_contract *c = contract();
	struct contract_evaluation *e;

	e = task_contract_evaluate(c, observations(
		task_contract_observation_new("build", spv_int(0), 2, NULL),
		task_contract_observation_new("lint", NULL, 2, NULL),
		task_contract_observation_new("broad", spv_int(1), 1, "no dep"), NULL), 2);
	SP_EXPECT_STR(show(e), "unverified build:verified:exit 0 at generation 2 "
		      "lint:unverified:observation recorded no exit status "
		      "broad:stale:observation at generation 1, tree at generation 2");

	e = task_contract_evaluate(c, observations(
		task_contract_observation_new("build", spv_int(0), 2, NULL),
		task_contract_observation_new("broad", NULL, 2, "no dep"), NULL), 2);
	SP_EXPECT_STR(show(e), "blocked_external build:verified:exit 0 at generation 2 "
		      "lint:unverified:no recorded observation broad:blocked:no dep");
	SP_EXPECT_INT(contract_evaluation_blocked_optional(e)->len, 1);

	e = task_contract_evaluate(c, observations(
		task_contract_observation_new("build", spv_int(3), 1, NULL),
		task_contract_observation_new("build", spv_int(0), 2, NULL),
		task_contract_observation_new("lint", spv_int(2), 2, NULL), NULL), 2);
	SP_EXPECT_STR(show(e), "failed build:verified:exit 0 at generation 2 "
		      "lint:failed:exit 2 at generation 2 broad:unverified:no recorded observation");
	SP_EXPECT_INT(contract_evaluation_failed(e)->len, 1);
}

/**
 * @brief The refusals and their messages.
 */

static void test_refusals(void)
{
	struct task_contract *c = contract();
	struct sp_vec *checks = sp_vec_new();

	SP_EXPECT(!task_contract_observation_new("x", spv_float(1.0), 1, NULL));
	SP_EXPECT_STR(sp_err_format(), "TypeError: exit_code must be a real int or None, not float");
	sp_err_clear();
	SP_EXPECT(!task_contract_observation_new("x", spv_bool(true), 1, NULL));
	SP_EXPECT_STR(sp_err_format(), "TypeError: exit_code must be a real int or None, not bool");
	sp_err_clear();
	SP_EXPECT(!task_contract_evaluate(c, observations(
		task_contract_observation_new("build", spv_int(0), 5, NULL), NULL), 2));
	SP_EXPECT_STR(sp_err_format(), "ValueError: observation for 'build' is from the future: "
		      "generation 5 > current 2");
	sp_err_clear();
	sp_vec_push(checks, check_spec_new("a", false, "s"));
	SP_EXPECT(!task_contract_new("c", checks));
	SP_EXPECT_STR(sp_err_format(),
		      "ValueError: a contract must declare at least one required check");
	sp_err_clear();
	sp_vec_push(checks, check_spec_new("a", true, "s"));
	SP_EXPECT(!task_contract_new("c", checks));
	SP_EXPECT_STR(sp_err_format(), "ValueError: duplicate check id: 'a'");
	sp_err_clear();
	SP_EXPECT(!task_contract_spec_for(c, "zz"));
	SP_EXPECT(sp_err_is(&KeyError));
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_evaluate);
	SP_RUN(test_refusals);

	return sp_test_report();
}
