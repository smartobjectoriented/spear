/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of what a turn changed and of the note an unverified change carries. */

#include <client/evidence/agent_verification.h>
#include <common/sp_test.h>

/**
 * @brief A log: a write, a failed edit, a second write, a failing build, a compile.
 *
 * @param n  How many of the five entries to keep.
 * @return The log.
 */

static Strv *tool_log(size_t n)
{
	Strv *log = Strv::of(
		"write_file {\"path\": \"src/a.c\", \"content\": \"x\"}\nOK: src/a.c updated",
		"edit_file {\"path\": \"b.c\"}\nERROR: no", "edit_file {\"path\": \"src/a.c\"}\nOK",
		"bash {\"command\": \"make clean\"}\nmake: *** No rule (exit 2)",
		"bash {\"command\": \"gcc -c src/a.c\"}\n", NULL);

	return Strv::slice(log, 0, (int64_t)n);
}

/**
 * @brief Builds a verification run.
 *
 * @param command  The command.
 * @param passed   Whether it passed.
 * @return The run.
 */

static struct agent_verification_run *run(const char *command, bool passed)
{
	struct agent_verification_run *r = SP_NEW(struct agent_verification_run);

	r->command = command;
	r->passed = passed;

	return r;
}

/**
 * @brief Changed files count successful writes only, once each.
 */

static void test_changed(void)
{
	SP_EXPECT_STR(sp_join(",", agent_verification_changed_files(tool_log(5))), "src/a.c");
	SP_EXPECT(!agent_verification_unverified_change(tool_log(5)));
	SP_EXPECT(agent_verification_unverified_change(tool_log(3)));
	SP_EXPECT(!agent_verification_unverified_change(Strv::create()));
}

/**
 * @brief The last verification decides, and nothing run is said plainly.
 */

static void test_unverified_write_note(void)
{
	SP_EXPECT_STR(agent_verification_unverified_write_note(tool_log(5), NULL, NULL), "");
	SP_EXPECT_STR(agent_verification_unverified_write_note(tool_log(4), NULL, NULL),
		      "\n\n⚠ UNVERIFIED: src/a.c changed, and the last verification to run did "
		      "not pass: `make clean`. The change above is not shown to work as written.");
	SP_EXPECT_STR(agent_verification_unverified_write_note(tool_log(3), NULL, NULL),
		      "\n\n⚠ UNVERIFIED: src/a.c changed, and nothing was run afterwards that "
		      "could show the change works — no build, no test, no lint. Treat the "
		      "change above as unverified.");
	SP_EXPECT_STR(agent_verification_unverified_write_note(Strv::create(), NULL, NULL), "");
}

/**
 * @brief A project run that passed or failed silences the note; one not run does not.
 */

static void test_write_note(void)
{
	struct agent_verification_project_run not_run = { "make", "not_run", "" };
	struct agent_verification_project_run passed = { "make", "passed", "" };
	Vec *runs = Vec::create();
	Vec *projects = Vec::create();

	projects->push(&passed);
	SP_EXPECT_STR(agent_verification_write_note(Strv::of("a.c", NULL), NULL, projects, NULL),
		      "");

	projects = Vec::create();
	projects->push(&not_run);
	runs->push(run("gcc -c a.c", false));
	SP_EXPECT_STR(agent_verification_write_note(Strv::of("a.c", "b.c", NULL), runs, projects,
						    NULL),
		      "\n\n⚠ UNVERIFIED: a.c, b.c changed, and the last verification to run did "
		      "not pass: `gcc -c a.c`. The change above is not shown to work as written.");
}

/**
 * @brief Only compiler calls that produce no program are syntax-only.
 */

static void test_syntax_only(void)
{
	Vec *runs = Vec::create();
	Vec *linked = Vec::create();

	runs->push(run("gcc -c a.c", true));
	runs->push(run("clang -fsyntax-only x.c", false));
	linked->push(run("gcc -o p a.c", true));
	SP_EXPECT(agent_verification_syntax_only_verification(runs));
	SP_EXPECT(!agent_verification_syntax_only_verification(linked));
	SP_EXPECT(!agent_verification_syntax_only_verification(Vec::create()));
	SP_EXPECT(!agent_verification_syntax_only_verification(NULL));
}

/**
 * @brief The demand names "a file" when the log names none; any write attempt counts.
 */

static void test_demand_and_ask(void)
{
	sp_val *yes = spv_bool(true);

	SP_EXPECT(sp_startswith(agent_verification_verify_demand(Strv::create()),
				"You changed a file and ran nothing afterwards, so nothing shows "
				"the change works. Verify it now with bash: "));
	SP_EXPECT(agent_verification_asked_to_write_and_did_not(
		"fix it", Strv::of("read_file {}\nx", NULL), false, yes));
	SP_EXPECT(!agent_verification_asked_to_write_and_did_not(
		"fix it", Strv::of("edit_file {}\nERROR", NULL), false, yes));
	SP_EXPECT(!agent_verification_asked_to_write_and_did_not("fix it", Strv::create(), true,
								 yes));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_changed);
	SP_RUN(test_unverified_write_note);
	SP_RUN(test_write_note);
	SP_RUN(test_syntax_only);
	SP_RUN(test_demand_and_ask);

	return sp_test_report();
}
