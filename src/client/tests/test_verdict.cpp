/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the evidence plane: evidence, canonical entries, verdict, qualified answer. */

#include <client/agent/host.h>
#include <client/completion/verdict.h>
#include <common/sp_test.h>

/**
 * @brief Checks which paths are a build's output.
 */

static void test_generated(void)
{
	SP_EXPECT(Verdict::generated_path("a/build/tmp/x"));
	SP_EXPECT(!Verdict::generated_path("src/generated.c"));
	SP_EXPECT(Verdict::generated_path("node_modules"));
}

/**
 * @brief Checks the compact text of a few calls.
 */

static void test_canonical_entry(void)
{
	ToolRecord *r;

	r = ToolRecord::create("1", "terminal", spv_dict_of("command", spv_str("make"), NULL),
			    "{\"output\": \"hello\"}", true);
	r->command = "make";
	r->exit_code = spv_int(2);
	SP_EXPECT_STR(Verdict::canonical_entry(r, NULL, NULL),
		      "terminal {\"command\": \"make\"}\nhello\n(exit 2)");
	r->exit_code = NULL;
	r->timed_out = true;
	SP_EXPECT_STR(Verdict::canonical_entry(r, NULL, NULL),
		      "terminal {\"command\": \"make\"}\nERROR: timed out\nhello");

	r = ToolRecord::create("1", "patch", spv_dict_of("path", spv_str("\xC3\xA9.c"), NULL), "bad",
			    false);
	r->refused = true;
	SP_EXPECT_STR(Verdict::canonical_entry(r, NULL, NULL),
		      "patch {\"path\": \"\xC3\xA9.c\"}\nERROR: bad");

	r = ToolRecord::create("1", "patch", spv_dict_of("path", spv_str("a.c"), NULL), "ok", true);
	r->changed_paths->push("/w/a.c");
	SP_EXPECT_STR(Verdict::canonical_entry(r, NULL, NULL),
		      "patch {\"path\": \"a.c\"}\nOK: /w/a.c updated");
}

/**
 * @brief Checks the evidence read from a failed mutation and from a command.
 */

static void test_evidence(void)
{
	ToolRecord *r = ToolRecord::create("1", "patch", spv_dict(), "", true);
	VerdictEvidence *ev;

	r->changed_paths->push("/w/a.c");
	r->metadata = spv_dict_of("mutation_effect", spv_str("partial"), "mutation_observed",
				  spv_bool(true), "mutation_path", spv_str("/w/b.c"), NULL);
	ev = Verdict::evidence(r, NULL, NULL);
	SP_EXPECT_STR(sp_join(",", ev->changed), "/w/a.c,/w/b.c");
	SP_EXPECT_STR(ev->failed_effect, "partial");

	r = ToolRecord::create("1", "terminal", spv_dict(), "{\"output\": \"o\"}", true);
	r->command = "ls";
	r->exit_code = spv_int(0);
	r->metadata = spv_dict_of("written", spv_list_of(1, spv_list_of(2, spv_str("1"),
									  spv_str("/x"))), NULL);
	ev = Verdict::evidence(r, NULL, NULL);
	SP_EXPECT_STR(ev->output, "o");
	SP_EXPECT_INT(ev->written->len, 1);
	SP_EXPECT_INT(((struct verdict_write_target *)ev->written->items[0])->stage, 1);
}

/**
 * @brief Checks the verdicts that need no command analysis.
 */

static void test_decide(void)
{
	Vec *log = Vec::create();
	VerdictEvidence *w = VerdictEvidence::create(), *p = VerdictEvidence::create();
	Verdict *v;

	v = Verdict::decide(log, NULL);
	SP_EXPECT_STR(v->state, "NO_CHANGE");

	w->name = "write_file";
	w->changed->push("a.c");
	log->push(w);
	v = Verdict::decide(log, NULL);
	SP_EXPECT_STR(v->state, "UNVERIFIED");
	SP_EXPECT_STR(v->reason, "a.c changed, and nothing was run afterwards that could show "
				 "the change works \xE2\x80\x94 no build, no test, no lint. Treat "
				 "the change above as unverified.");

	p->name = "patch";
	p->changed->push("b.c");
	p->failed_effect = "partial";
	log->push(p);
	v = Verdict::decide(log, NULL);
	SP_EXPECT_STR(v->reason, "a.c, b.c changed, but a mutation this turn could not be "
				 "verified (partial): what landed is not shown to be the intended "
				 "change. The turn is not a verified completion.");
}

/**
 * @brief Checks how an unverified answer is qualified.
 */

static void test_qualify(void)
{
	Verdict *v = Verdict::create();

	v->state = "UNVERIFIED";
	v->changed->push("a.c");
	SP_EXPECT_STR(Verdict::qualify("I fixed it. The build works \xE2\x9C\x93. It should work.\n"
				      "Tests pass now.", v),
		      "**UNVERIFIED** \xE2\x80\x94 a.c changed, and nothing this turn ran shows "
		      "that the change works.\n\nI fixed it. The build works . *(not verified)* "
		      "It should work.\nTests pass now.");
	v->state = "VERIFIED";
	SP_EXPECT_STR(Verdict::qualify("x", v), "x");
}

/**
 * @brief Checks that a denied command and an unexpanded word change no file.
 */

static void test_denied_and_unexpanded(void)
{
	ToolRecord *r;
	Vec *log;
	Verdict *v;

	r = ToolRecord::create("1", "terminal", spv_dict(), "{\"output\": \"\"}", false);
	r->command = "cp a.so $SIMBIN/ && cp b.c c.c";
	r->exit_code = spv_int(-1);
	r->metadata = spv_dict_of("execution_status", spv_str("denied"), NULL);
	log = Vec::create();
	log->push(Verdict::evidence(r, NULL, NULL));
	v = Verdict::decide(log, NULL);
	SP_EXPECT_STR(v->state, "NO_CHANGE");

	r->metadata = spv_dict_of("execution_status", spv_str("ok"), NULL);
	r->exit_code = spv_int(0);
	log = Vec::create();
	log->push(Verdict::evidence(r, NULL, NULL));
	v = Verdict::decide(log, NULL);
	SP_EXPECT_STR(sp_join(",", v->changed), "c.c");
}

/**
 * @brief Checks that the harness's verdict is taken off a replayed answer.
 */

static void test_strip_header(void)
{
	SP_EXPECT_STR(Verdict::strip_header("**UNVERIFIED** \xE2\x80\x94 a.c changed.\n\nDone."),
		      "Done.");
	SP_EXPECT_STR(Verdict::strip_header("**UNVERIFIED** \xE2\x80\x94 a.c changed."), "");
	SP_EXPECT_STR(Verdict::strip_header("\xE2\x9A\xA0 UNVERIFIED \xE2\x80\x94 x.\n\n"
					    "**UNVERIFIED** \xE2\x80\x94 y.\n\nok"),
		      "ok");
	SP_EXPECT_STR(Verdict::strip_header("Plain answer."), "Plain answer.");
	SP_EXPECT_STR(Verdict::strip_header(NULL), "");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_generated);
	SP_RUN(test_canonical_entry);
	SP_RUN(test_evidence);
	SP_RUN(test_decide);
	SP_RUN(test_qualify);
	SP_RUN(test_denied_and_unexpanded);
	SP_RUN(test_strip_header);

	return sp_test_report();
}
