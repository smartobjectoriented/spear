/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the evidence plane: evidence, canonical entries, verdict, qualified answer. */

#include <client/agent/host.h>
#include <client/completion/verdict.h>
#include <common/sp_test.h>

/**
 * @brief Checks which paths are a build's output.
 */

static void test_generated(void)
{
	SP_EXPECT(verdict_generated_path("a/build/tmp/x"));
	SP_EXPECT(!verdict_generated_path("src/generated.c"));
	SP_EXPECT(verdict_generated_path("node_modules"));
}

/**
 * @brief Checks the compact text of a few calls.
 */

static void test_canonical_entry(void)
{
	struct tool_record *r;

	r = tool_record_new("1", "terminal", spv_dict_of("command", spv_str("make"), NULL),
			    "{\"output\": \"hello\"}", true);
	r->command = "make";
	r->exit_code = spv_int(2);
	SP_EXPECT_STR(verdict_canonical_entry(r, NULL, NULL),
		      "terminal {\"command\": \"make\"}\nhello\n(exit 2)");
	r->exit_code = NULL;
	r->timed_out = true;
	SP_EXPECT_STR(verdict_canonical_entry(r, NULL, NULL),
		      "terminal {\"command\": \"make\"}\nERROR: timed out\nhello");

	r = tool_record_new("1", "patch", spv_dict_of("path", spv_str("\xC3\xA9.c"), NULL), "bad",
			    false);
	r->refused = true;
	SP_EXPECT_STR(verdict_canonical_entry(r, NULL, NULL),
		      "patch {\"path\": \"\xC3\xA9.c\"}\nERROR: bad");

	r = tool_record_new("1", "patch", spv_dict_of("path", spv_str("a.c"), NULL), "ok", true);
	sp_strv_push(r->changed_paths, "/w/a.c");
	SP_EXPECT_STR(verdict_canonical_entry(r, NULL, NULL),
		      "patch {\"path\": \"a.c\"}\nOK: /w/a.c updated");
}

/**
 * @brief Checks the evidence read from a failed mutation and from a command.
 */

static void test_evidence(void)
{
	struct tool_record *r = tool_record_new("1", "patch", spv_dict(), "", true);
	struct verdict_evidence *ev;

	sp_strv_push(r->changed_paths, "/w/a.c");
	r->metadata = spv_dict_of("mutation_effect", spv_str("partial"), "mutation_observed",
				  spv_bool(true), "mutation_path", spv_str("/w/b.c"), NULL);
	ev = verdict_evidence(r, NULL, NULL);
	SP_EXPECT_STR(sp_join(",", ev->changed), "/w/a.c,/w/b.c");
	SP_EXPECT_STR(ev->failed_effect, "partial");

	r = tool_record_new("1", "terminal", spv_dict(), "{\"output\": \"o\"}", true);
	r->command = "ls";
	r->exit_code = spv_int(0);
	r->metadata = spv_dict_of("written", spv_list_of(1, spv_list_of(2, spv_str("1"),
									  spv_str("/x"))), NULL);
	ev = verdict_evidence(r, NULL, NULL);
	SP_EXPECT_STR(ev->output, "o");
	SP_EXPECT_INT(ev->written->len, 1);
	SP_EXPECT_INT(((struct verdict_write_target *)ev->written->items[0])->stage, 1);
}

/**
 * @brief Checks the verdicts that need no command analysis.
 */

static void test_decide(void)
{
	struct sp_vec *log = sp_vec_new();
	struct verdict_evidence *w = verdict_evidence_new(), *p = verdict_evidence_new();
	struct verdict *v;

	v = verdict_decide(log, NULL);
	SP_EXPECT_STR(v->state, "NO_CHANGE");

	w->name = "write_file";
	sp_strv_push(w->changed, "a.c");
	sp_vec_push(log, w);
	v = verdict_decide(log, NULL);
	SP_EXPECT_STR(v->state, "UNVERIFIED");
	SP_EXPECT_STR(v->reason, "a.c changed, and nothing was run afterwards that could show "
				 "the change works \xE2\x80\x94 no build, no test, no lint. Treat "
				 "the change above as unverified.");

	p->name = "patch";
	sp_strv_push(p->changed, "b.c");
	p->failed_effect = "partial";
	sp_vec_push(log, p);
	v = verdict_decide(log, NULL);
	SP_EXPECT_STR(v->reason, "a.c, b.c changed, but a mutation this turn could not be "
				 "verified (partial): what landed is not shown to be the intended "
				 "change. The turn is not a verified completion.");
}

/**
 * @brief Checks how an unverified answer is qualified.
 */

static void test_qualify(void)
{
	struct verdict *v = verdict_new();

	v->state = "UNVERIFIED";
	sp_strv_push(v->changed, "a.c");
	SP_EXPECT_STR(verdict_qualify("I fixed it. The build works \xE2\x9C\x93. It should work.\n"
				      "Tests pass now.", v),
		      "**UNVERIFIED** \xE2\x80\x94 a.c changed, and nothing this turn ran shows "
		      "that the change works.\n\nI fixed it. The build works . *(not verified)* "
		      "It should work.\nTests pass now.");
	v->state = "VERIFIED";
	SP_EXPECT_STR(verdict_qualify("x", v), "x");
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

	return sp_test_report();
}
