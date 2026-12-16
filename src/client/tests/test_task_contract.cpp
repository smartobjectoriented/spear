/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the task contract: per-check status, the whole outcome, and refused inputs. */

#include <client/evidence/task_contract.h>
#include <common/sp_test.h>

/**
 * @brief Builds the contract the checks use: one required check, two optional ones.
 *
 * @return The contract.
 */

static TaskContract *contract(void)
{
	Vec *checks = Vec::create();

	checks->push(CheckSpec::create("build", true, "repo"));
	checks->push(CheckSpec::create("lint", false, "repo"));
	checks->push(CheckSpec::create("broad", false, "all"));

	return TaskContract::create("c", checks);
}

/**
 * @brief Builds a vector of observations from a NULL-terminated list.
 *
 * @param first  First observation.
 * @return The vector.
 */

static Vec *observations(TaskContractObservation *first, ...)
{
	Vec *found = Vec::create();
	TaskContractObservation *obs;
	va_list ap;

	va_start(ap, first);

	for (obs = first; obs; obs = va_arg(ap, TaskContractObservation *))
		found->push(obs);

	va_end(ap);

	return found;
}

/**
 * @brief Writes an evaluation as "outcome check:status:detail ...".
 *
 * @param e  The evaluation.
 * @return The text.
 */

static char *show(const ContractEvaluation *e)
{
	Buf *buf = Buf::create();
	size_t i;

	buf->add(contract_outcome_str(e->outcome));

	for (i = 0; i < e->results->len; i++) {
		const CheckResult *r = static_cast<const CheckResult*>(e->results->items[i]);

		buf->addf(" %s:%s:%s", r->check_id, check_status_str(r->status), r->detail);
	}

	return buf->str();
}

/**
 * @brief Three evaluations whose outcomes the reference implementation gave.
 */

static void test_evaluate(void)
{
	TaskContract *c = contract();
	ContractEvaluation *e;

	e = c->evaluate(observations(
		TaskContractObservation::create("build", spv_int(0), 2, NULL),
		TaskContractObservation::create("lint", NULL, 2, NULL),
		TaskContractObservation::create("broad", spv_int(1), 1, "no dep"), NULL), 2);
	SP_EXPECT_STR(show(e), "unverified build:verified:exit 0 at generation 2 "
		      "lint:unverified:observation recorded no exit status "
		      "broad:stale:observation at generation 1, tree at generation 2");

	e = c->evaluate(observations(
		TaskContractObservation::create("build", spv_int(0), 2, NULL),
		TaskContractObservation::create("broad", NULL, 2, "no dep"), NULL), 2);
	SP_EXPECT_STR(show(e), "blocked_external build:verified:exit 0 at generation 2 "
		      "lint:unverified:no recorded observation broad:blocked:no dep");
	SP_EXPECT_INT(e->blocked_optional()->len, 1);

	e = c->evaluate(observations(
		TaskContractObservation::create("build", spv_int(3), 1, NULL),
		TaskContractObservation::create("build", spv_int(0), 2, NULL),
		TaskContractObservation::create("lint", spv_int(2), 2, NULL), NULL), 2);
	SP_EXPECT_STR(show(e), "failed build:verified:exit 0 at generation 2 "
		      "lint:failed:exit 2 at generation 2 broad:unverified:no recorded observation");
	SP_EXPECT_INT(e->failed()->len, 1);
}

/**
 * @brief The refusals and their messages.
 */

static void test_refusals(void)
{
	TaskContract *c = contract();
	Vec *checks = Vec::create();

	SP_EXPECT(!TaskContractObservation::create("x", spv_float(1.0), 1, NULL));
	SP_EXPECT_STR(sp_err_format(), "TypeError: exit_code must be a real int or None, not float");
	sp_err_clear();
	SP_EXPECT(!TaskContractObservation::create("x", spv_bool(true), 1, NULL));
	SP_EXPECT_STR(sp_err_format(), "TypeError: exit_code must be a real int or None, not bool");
	sp_err_clear();
	SP_EXPECT(!c->evaluate(observations(
		TaskContractObservation::create("build", spv_int(0), 5, NULL), NULL), 2));
	SP_EXPECT_STR(sp_err_format(), "ValueError: observation for 'build' is from the future: "
		      "generation 5 > current 2");
	sp_err_clear();
	checks->push(CheckSpec::create("a", false, "s"));
	SP_EXPECT(!TaskContract::create("c", checks));
	SP_EXPECT_STR(sp_err_format(),
		      "ValueError: a contract must declare at least one required check");
	sp_err_clear();
	checks->push(CheckSpec::create("a", true, "s"));
	SP_EXPECT(!TaskContract::create("c", checks));
	SP_EXPECT_STR(sp_err_format(), "ValueError: duplicate check id: 'a'");
	sp_err_clear();
	SP_EXPECT(!c->spec_for("zz"));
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
