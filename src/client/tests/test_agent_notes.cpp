/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the legacy loop's notes, of its role policies and of the
 * runtime's retrieval-only check. The expected values are the reference
 * output on the same inputs.
 */

#include <common/sp_test.h>

#include <client/agent/integration/agent_notes.h>
#include <client/agent/integration/agent_roles.h>
#include <client/agent/integration/agent_runtime.h>

/** @brief The note appended to an answer that claims a write never made. */

#define UNSUPPORTED_NOTE                                                              \
	"\n\n⚠ Nothing was written this turn: no file was created or modified, and the " \
	"tool log holds only reads. Any claim above that a file was created or updated " \
	"describes work that did not happen here — treat it as a plan, not a result."

/**
 * @brief The text classifiers: fabricated transcripts, preambles and claims.
 */

static void test_text(void)
{
	Strv *reads = Strv::of("bash ls", NULL);
	Strv *edit = Strv::of("edit_file {}", NULL);
	Strv *none = Strv::create();

	SP_EXPECT_STR(agent_notes_strip_fabrications("a\n  [tool] bash ls\nb"), "a\n\nb");
	SP_EXPECT(agent_notes_looks_like_preamble("Let me check the file."));
	SP_EXPECT(!agent_notes_looks_like_preamble("The answer is 4."));
	SP_EXPECT(!agent_notes_looks_like_preamble("   "));
	SP_EXPECT(agent_notes_announced_but_unmade_change("I will update main.c now", reads, false));
	SP_EXPECT(!agent_notes_announced_but_unmade_change("I will update main.c now", edit, false));
	SP_EXPECT(!agent_notes_announced_but_unmade_change("I will update it now", none, false));
	SP_EXPECT_STR(agent_notes_unsupported_change_claim("I have created doc/x.rst", reads, false),
		      UNSUPPORTED_NOTE);
	SP_EXPECT_STR(agent_notes_unsupported_change_claim(
			      "The value was written by the ISR in isr.c", none, false), "");
	SP_EXPECT_STR(agent_notes_unsupported_change_claim(
			      "The file has already been implemented in a.c", none, false),
		      UNSUPPORTED_NOTE);
}

/**
 * @brief The facts a demand quotes from the tool log.
 */

static void test_turn_evidence(void)
{
	Strv *log = Strv::of("bash {\"command\": \"make\"}\n(exit 2) fail",
					 "edit_file {\"path\": \"a.c\"}\nOK done",
					 "edit_file {\"path\": \"a.c\"}\nOK again", "bash ls\nERROR: x",
					 NULL);

	SP_EXPECT_STR(agent_notes_turn_evidence(log),
		      "\n\nFacts from this turn's tool log — 2 command(s) run, 2 of them exited "
		      "non-zero; files changed: a.c. Base your summary on tool results, not on "
		      "what you meant to do. If you report behaviour as working, name the cases "
		      "whose output you actually saw, and say which cases you did not test. A "
		      "command that printed nothing did not confirm anything.");
	SP_EXPECT_STR(agent_notes_turn_evidence(Strv::create()), "");
}

/**
 * @brief Write requests, the conclude nudge's branch, ceilings and labels.
 */

static void test_requests(void)
{
	SP_EXPECT(agent_notes_is_write_request("please fix the parser"));
	SP_EXPECT(!agent_notes_is_write_request("could we add a flag?"));
	SP_EXPECT(!agent_notes_is_write_request("what does main.c do?"));
	SP_EXPECT(agent_notes_is_write_request("Make timer_init() set up the counter"));
	SP_EXPECT(sp_startswith(agent_notes_conclude_demand("please do the modifications", NULL),
				"You have investigated enough. The user asked you to change the "
				"code, so this turn is not f"));
	SP_EXPECT(sp_contains(agent_notes_conclude_demand("could we add a flag to images/?", NULL),
			      "whether or how"));
	SP_EXPECT(!sp_contains(agent_notes_conclude_demand("what is x?", NULL), "whether or how"));
	SP_EXPECT_INT(agent_notes_investigation_ceiling(0), 12);
	SP_EXPECT_INT(agent_notes_investigation_ceiling(60), 12);
	SP_EXPECT_INT(agent_notes_investigation_ceiling(100), 20);
	SP_EXPECT_INT(agent_notes_investigation_ceiling(500), 40);
	SP_EXPECT_INT(agent_notes_investigation_ceiling(-7), 12);
	SP_EXPECT_STR(agent_notes_tool_activity("bash"), "bash…");
	SP_EXPECT(!AgentRuntime::retrieval_only(Strv::create()));
	SP_EXPECT(AgentRuntime::retrieval_only(Strv::of("search_corpus {}", "standard.fetch x",
							  NULL)));
	SP_EXPECT(!AgentRuntime::retrieval_only(Strv::of("search_corpus {}", "read_file x", NULL)));
}

/**
 * @brief Builds a role specification and returns the error it raised, or "ok".
 *
 * @param role  Role specified.
 * @param mode  Execution mode.
 * @param turns Model turn budget.
 * @param opts  Optional fields.
 * @return "ok", or the message of the ValueError raised.
 */

static const char *spec_error(enum agent_role role, const char *mode, int64_t turns,
			      const struct agent_role_spec_opts *opts)
{
	const char *message;

	if (AgentRoleSpec::create(role, "p", NULL, mode, turns, 1, 1, opts))
		return "ok";

	message = sp_err_is(&ValueError) ? sp_strdup(sp_err_msg()) : "other error";
	sp_err_clear();

	return message;
}

/**
 * @brief The invariants a role specification refuses to break.
 */

static void test_roles(void)
{
	struct agent_role_spec_opts web = { .web_access = true };
	struct agent_role_spec_opts recursive = { .recursive_delegation = true };
	AgentRoleSpec *explorer = agent_roles_explorer_role(NULL);

	SP_EXPECT_STR(spec_error(AGENT_ROLE_EXPLORER, "full", 2, NULL),
		      "explorer must use safe execution mode");
	SP_EXPECT_STR(spec_error(AGENT_ROLE_REVIEWER, "safe", 2, &web),
		      "reviewer cannot receive write, web, or checkpoint access");
	SP_EXPECT_STR(spec_error(AGENT_ROLE_PLANNING, "safe", 2, &recursive),
		      "planning cannot recursively delegate");
	SP_EXPECT_STR(spec_error(AGENT_ROLE_MAIN, "safe", 0, NULL), "role budgets must be positive");
	SP_EXPECT(explorer != NULL);
	SP_EXPECT_INT(explorer->max_tool_calls, 16);
	SP_EXPECT_INT(explorer->context_limit, 32768);
	SP_EXPECT(Set::has(explorer->allowed_tool_names, "search_corpus"));
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_text);
	SP_RUN(test_turn_evidence);
	SP_RUN(test_requests);
	SP_RUN(test_roles);

	return sp_test_report();
}
