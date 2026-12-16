/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the verification policy: command classification and the completion verdict. */

#include <client/evidence/verification.h>
#include <common/sp_test.h>
#include <client/task/working_state.h>

/**
 * @brief Classifies a command and writes "<category> <coverage>".
 *
 * @param policy   Policy to ask.
 * @param command  Command line.
 * @param changed  Files changed so far; NULL for none.
 * @return The two wire values, separated by a space.
 */

static char *classified(const VerificationPolicy *policy, const char *command,
			Strv *changed)
{
	enum verification_coverage coverage;
	enum verification_category category;

	category = policy->classify_command(command, false, changed, &coverage);

	return sp_fmt("%s %s", verification_category_str(category),
		      verification_coverage_str(coverage));
}

/**
 * @brief The built-in patterns, with and without changed files.
 */

static void test_classify(void)
{
	VerificationPolicy *p = VerificationPolicy::create(NULL);
	Strv *add = Strv::of("src/add.c", NULL);

	SP_EXPECT_STR(classified(p, "ls -la", NULL), "general_inspection none");
	SP_EXPECT_STR(classified(p, "git status", NULL), "general_inspection none");
	SP_EXPECT_STR(classified(p, "git statusx", NULL), "unknown unknown");
	SP_EXPECT_STR(classified(p, "ls \"unbalanced", NULL), "general_inspection none");
	SP_EXPECT_STR(classified(p, "pytest tests/", NULL), "unit_test full");
	SP_EXPECT_STR(classified(p, "pytest tests/test_a.c", NULL), "unit_test partial");
	SP_EXPECT_STR(classified(p, "pytest -k foo", NULL), "unit_test full");
	SP_EXPECT_STR(classified(p, "PYTEST  Tests", NULL), "unit_test full");
	SP_EXPECT_STR(classified(p, "npm run e2e integration -- jest", NULL),
		      "integration_test full");
	SP_EXPECT_STR(classified(p, "make -j4", NULL), "build full");
	SP_EXPECT_STR(classified(p, "make 2>&1", NULL), "build full");
	SP_EXPECT_STR(classified(p, "sleep 1 & echo", NULL), "unknown unknown");
	SP_EXPECT_STR(classified(p, "cd x && ./build.sh", NULL), "build full");
	SP_EXPECT_STR(classified(p, "cat build.sh", NULL), "unknown unknown");
	SP_EXPECT_STR(classified(p, "gcc -c add.c", add), "build full");
	SP_EXPECT_STR(classified(p, "gcc -c other.c", add), "build partial");
	SP_EXPECT_STR(classified(p, "gcc -c other.c", Strv::of("README.md", NULL)),
		      "unrelated none");
	SP_EXPECT_STR(classified(p, "ruff check .", NULL), "lint partial");
	SP_EXPECT_STR(classified(p, "mypy x", NULL), "static_analysis partial");
	SP_EXPECT_STR(classified(p, "node x.js", Strv::of("a.js", NULL)), "execution partial");
	SP_EXPECT_STR(classified(p, "node x.js", Strv::of("a.c", NULL)), "unrelated none");
	SP_EXPECT_STR(classified(p, "./prog arg", Strv::of("m.c", NULL)), "execution partial");
	SP_EXPECT_STR(classified(p, "cargo run", Strv::of("lib.rs", NULL)), "execution partial");
	SP_EXPECT_STR(classified(p, "grep \"a\\|node b\" f", NULL), "targeted_inspection unknown");
	SP_EXPECT_STR(classified(p, "grep foo src/add.c", add), "targeted_inspection partial");
	SP_EXPECT_STR(classified(p, "echo hi", NULL), "unknown unknown");
}

/**
 * @brief Project hints win over the patterns; blank and non-list values are dropped.
 */

static void test_hints(void)
{
	sp_val *raw = sp_json_loads("{\"test_commands\": \"./run-tests\", "
				    "\"build_commands\": [\"make all\", \"  \", 3], "
				    "\"lint_commands\": 5}");
	VerificationHints *hints = VerificationHints::from_project(raw);
	VerificationPolicy *p = VerificationPolicy::create(hints);
	enum verification_coverage coverage;

	SP_EXPECT_INT(hints->build_commands->len, 2);
	SP_EXPECT_STR(hints->build_commands->items[1], "3");
	SP_EXPECT_INT(hints->lint_commands->len, 0);
	SP_EXPECT_STR(classified(p, "./run-tests -v", NULL), "unit_test full");
	SP_EXPECT_STR(classified(p, "make allx", NULL), "build full");
	SP_EXPECT(p->classify_command("ls", true, NULL, &coverage) ==
		  VERIFICATION_CATEGORY_INTEGRATION_TEST);
	SP_EXPECT(coverage == VERIFICATION_COVERAGE_FULL);
	SP_EXPECT(!VerificationEvidence::proves_change_for("unknown", "full"));
	SP_EXPECT(!VerificationEvidence::proves_change_for("build", "none"));
	SP_EXPECT(VerificationEvidence::proves_change_for("lint", "partial"));
}

/**
 * @brief Builds a record of generation 2 unless told otherwise.
 *
 * @param id          Its identifier.
 * @param category    Category wire value.
 * @param coverage    Coverage wire value.
 * @param outcome     How it ended.
 * @param generation  Generation it was observed on.
 * @return The record.
 */

static VerificationRecord *record(const char *id, const char *category,
					  const char *coverage, enum verification_outcome outcome,
					  int64_t generation)
{
	VerificationRecord *r = VerificationRecord::create();

	r->verification_id = id;
	r->kind = "command";
	r->executed = true;
	r->outcome = outcome;
	r->event_id = id;
	r->timestamp = "t";
	r->category = category;
	r->coverage = coverage;
	r->mutation_generation = generation;

	return r;
}

/**
 * @brief Evaluates a state of generation 2 holding the given records.
 *
 * @param records  The records, NULL-terminated.
 * @return The evaluation.
 */

static CompletionEvaluation *evaluate(VerificationRecord **records)
{
	WorkingState *state = WorkingState::create("t");

	state->mutation_generation = 2;
	state->verifications = Vec::create();

	for (; *records; records++)
		state->verifications->push(*records);

	return (VerificationPolicy::create(NULL))->evaluate_completion(state);
}

/**
 * @brief The latest meaningful result of the current generation decides.
 */

static void test_evaluate(void)
{
	enum verification_outcome P = VERIFICATION_OUTCOME_PASSED, F = VERIFICATION_OUTCOME_FAILED;
	CompletionEvaluation *e;

	e = evaluate(SP_ARRAY(VerificationRecord *, {
		record("v1", "build", "full", F, 2), record("v2", "build", "full", P, 2), NULL }));
	SP_EXPECT_STR(completion_verification_status_str(e->status), "verified");
	SP_EXPECT_INT(e->evidence->len, 1);

	e = evaluate(SP_ARRAY(VerificationRecord *, {
		record("v1", "build", "full", P, 2), record("v2", "lint", "partial", F, 2), NULL }));
	SP_EXPECT_STR(completion_verification_status_str(e->status), "failed");
	SP_EXPECT_INT(e->evidence->len, 2);
	SP_EXPECT_STR(e->reason, "latest meaningful verification failed");

	e = evaluate(SP_ARRAY(VerificationRecord *, {
		record("v1", "lint", "partial", P, 2), record("v2", "unknown", "full", P, 2), NULL }));
	SP_EXPECT_STR(completion_verification_status_str(e->status), "partially_verified");
	SP_EXPECT_INT(e->evidence->len, 1);

	e = evaluate(SP_ARRAY(VerificationRecord *, { record("v1", "build", "full", P, 1), NULL }));
	SP_EXPECT_STR(completion_verification_status_str(e->status), "unverified");
	SP_EXPECT_INT(e->evidence->len, 0);
	SP_EXPECT_STR(e->reason, "no meaningful current-generation evidence");

	e = evaluate(SP_ARRAY(VerificationRecord *, {
		record("v1", "build", "full", P, 2), record("v2", "unknown", "unknown", F, 2), NULL }));
	SP_EXPECT_STR(completion_verification_status_str(e->status), "verified");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_classify);
	SP_RUN(test_hints);
	SP_RUN(test_evaluate);

	return sp_test_report();
}
