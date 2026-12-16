/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of normative/normative_evidence: bindings read from a project spec,
 * and project checks run as evidence. The expected values are the reference
 * output on the same inputs.
 */

#include <common/sp_test.h>
#include <client/normative/normative_constraints.h>
#include <client/normative/normative_evidence.h>

/**
 * @brief Malformed and foreign entries are reported, never guessed at.
 */

static void test_load(void)
{
	sp_val *spec = sp_json_loads(
		"{\"normative_checks\": [{\"id\": \"ack\", \"standard\": \"STD\", \"revision\": \"1\", "
		"\"provisions\": [\"Rule 8.4-1@abc\", \" \"], \"command\": \" ctest -R ack \", "
		"\"evidence\": {\"semantics\": \"pass_and_fail_decisive\"}, \"enabled\": null}, "
		"{\"id\": \"x\", \"command\": \"c\", \"provisions\": [\"p\"], \"standard\": \"OTHER\"}, "
		"{\"id\": \"y\", \"command\": \"c\", \"provisions\": [\"p\"], \"standard\": \"STD\", "
		"\"evidence\": {\"success\": \"output\"}}, \"junk\", {\"command\": \"c\"}], "
		"\"normative_applicability\": [{\"provision\": \"Rule 8.4-2\", \"applicability\": "
		"\"not_applicable\", \"reason\": \"no acks\"}, {\"provision\": \"P\", "
		"\"applicability\": \"APPLICABLE\", \"reason\": \" \"}, 3]}");
	Vec *bindings, *declarations;
	Strv *problems;
	const ConstraintCheckBinding *b;
	const ApplicabilityDeclaration *d;

	SP_EXPECT_INT(normative_evidence_load(spec, "STD", "1", "projects.json", &bindings,
					      &declarations, &problems),
		      0);
	SP_EXPECT_INT(bindings->len, 1);
	b = static_cast<const ConstraintCheckBinding*>(bindings->items[0]);
	SP_EXPECT_STR(b->binding_id, "ack");
	SP_EXPECT_STR(sp_join("|", b->provisions), "Rule 8.4-1@abc");
	SP_EXPECT_STR(b->command, "ctest -R ack");
	SP_EXPECT_STR(b->semantics, "PASS_AND_FAIL_DECISIVE");
	SP_EXPECT_STR(b->check_kind, "test");
	SP_EXPECT(!b->enabled);
	SP_EXPECT_INT(declarations->len, 1);
	d = static_cast<const ApplicabilityDeclaration*>(declarations->items[0]);
	SP_EXPECT_STR(d->status, "NOT_APPLICABLE");
	SP_EXPECT_STR(d->reason, "no acks");
	SP_EXPECT_STR(sp_join("\n", problems),
		      "normative_checks[1] (x): bound to another standard or revision\n"
		      "normative_checks[2] (y): unsupported evidence semantics\n"
		      "normative_checks[3]: not an object\n"
		      "normative_checks[4]: needs an id, a command and provisions\n"
		      "normative_applicability[1]: needs a provision, an applicability and a "
		      "reason\n"
		      "normative_applicability[2]: needs a provision, an applicability and a reason");
}

/**
 * @brief Names the constraints a binding covers.
 *
 * @param ctx      Unused.
 * @param binding  Binding.
 * @return C1 and C2 for b1, C3 otherwise.
 */

static Vec *bound(void *ctx, const ConstraintCheckBinding *binding)
{
	Vec *found = Vec::create();
	const char *ids[] = { "C1", "C2", "C3" };
	size_t i, from = sp_streq(binding->binding_id, "b1") ? 0 : 2;
	size_t to = from ? 3 : 2;

	for (i = from; i < to; i++) {
		Constraint *c = Constraint::create();

		c->constraint_id = ids[i];
		found->push(c);
	}

	return found;
}

/**
 * @brief Fails the first command, breaks on "boom".
 *
 * @param ctx        Unused.
 * @param command    Command.
 * @param status     Receives the outcome.
 * @param exit_code  Receives the exit code.
 * @param output     Receives 700 characters of output.
 * @return 0; -1 with a RuntimeError for "boom".
 */

static int runner(void *ctx, const char *command, const char **status, sp_val **exit_code,
		  const char **output)
{
	if (sp_streq(command, "boom"))
		return SP_RAISE_INT(&RuntimeError, "no shell");

	*status = "FAILED";
	*exit_code = spv_int(2);
	*output = sp_repeat("x", 700);

	return 0;
}

/**
 * @brief Gives E1 three times, then E2.
 *
 * @param ctx  Counter.
 * @return The epoch.
 */

static const char *fingerprint(void *ctx)
{
	int *calls = static_cast<int*>(ctx);

	return ++*calls > 3 ? "E2" : "E1";
}

/**
 * @brief Records each audited event as JSON.
 *
 * @param ctx       List the events go to.
 * @param event     Event name.
 * @param metadata  Its metadata.
 */

static void notice(void *ctx, const char *event, sp_val *metadata)
{
	spv_append(static_cast<sp_val*>(ctx), spv_list_of(2, spv_str(event), metadata));
}

/**
 * @brief A decisive failure, a broken check that changed the source, and no runner.
 */

static void test_checks(void)
{
	ConstraintCheckBinding *b1 = ConstraintCheckBinding::create();
	ConstraintCheckBinding *b2 = ConstraintCheckBinding::create();
	ProjectCheckProvider *provider;
	NormativeEvidenceEvidence *e;
	ConstraintCheckEvidence *run;
	Vec *bindings = Vec::create(), *found;
	sp_val *events = spv_list();
	int calls = 0;

	b1->binding_id = "b1";
	b1->command = "ctest one";
	b1->semantics = NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE;
	b2->binding_id = "b2";
	b2->command = "boom";
	bindings->push(b1);
	bindings->push(b2);
	provider = ProjectCheckProvider::create(bindings, bound, NULL, runner, NULL, fingerprint,
					      &calls, notice, events);
	found = provider->evidence(NULL, NULL, "E1");
	SP_EXPECT_INT(found->len, 3);
	e = static_cast<NormativeEvidenceEvidence*>(found->items[1]);
	SP_EXPECT_STR(e->status, "VIOLATED");
	SP_EXPECT(e->decisive);
	SP_EXPECT_STR(e->reason, "project check b1 (`ctest one`) failed (exit 2); its binding "
				 "makes a failure decisive");
	e = static_cast<NormativeEvidenceEvidence*>(found->items[2]);
	SP_EXPECT_STR(e->status, "NOT_DEMONSTRATED");
	SP_EXPECT_STR(e->source_epoch, "changed-by-check:E2");
	SP_EXPECT_STR(e->reason, "project check b2 (`boom`) could not complete (infrastructure "
				 "error)");
	SP_EXPECT_STR(sp_json_dumps(events),
		      "[[\"normative_check_started\", {\"binding_id\": \"b1\", \"constraints\": "
		      "[\"C1\", \"C2\"], \"command\": \"ctest one\", \"authority\": \"\"}], "
		      "[\"normative_check_finished\", {\"binding_id\": \"b1\", \"constraints\": "
		      "[\"C1\", \"C2\"], \"status\": \"FAILED\", \"exit_code\": 2, "
		      "\"output_sha256\": "
		      "\"12f6b82c283303ae5e6a08094c81feeecb75a2ddce8e30582151da9efb97d3c9\", "
		      "\"source_epoch_matches\": true}], [\"normative_check_started\", "
		      "{\"binding_id\": \"b2\", \"constraints\": [\"C3\"], \"command\": \"boom\", "
		      "\"authority\": \"\"}], [\"normative_check_finished\", {\"binding_id\": "
		      "\"b2\", \"constraints\": [\"C3\"], \"status\": \"ERROR\", \"exit_code\": "
		      "null, \"output_sha256\": "
		      "\"968a0151382dd4b3bf9e85cf45395701c6ff50c32eb9c678c9a2ce59886565e5\", "
		      "\"source_epoch_matches\": false}]]");
	run = static_cast<ConstraintCheckEvidence*>(provider->runs->items[0]);
	SP_EXPECT_INT(sp_cplen(run->output_tail), 600);
	provider = ProjectCheckProvider::create(Vec::slice(bindings, 0, 1), bound, NULL, NULL,
					      NULL, fingerprint, &calls, NULL, NULL);
	found = provider->evidence(NULL, NULL, "E2");
	e = static_cast<NormativeEvidenceEvidence*>(found->items[0]);
	SP_EXPECT_STR(e->reason, "project check b1 (`ctest one`) did not run");
	SP_EXPECT(!e->decisive);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_load);
	SP_RUN(test_checks);

	return sp_test_report();
}
