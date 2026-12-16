/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/session_workspace: read-only commands, third-party headers,
 * command result text and the wording of mutation outcomes.
 */

#include <common/sp.h>
#include <common/sp_test.h>

#include <client/cli/session_workspace.h>
#include <client/harness/safeguards/mutation_boundary.h>
#include <client/harness/tool_primitives.h>

/**
 * @brief Every stage must be a known read-only command.
 */

static void test_readonly(void)
{
	SP_EXPECT(session_workspace_is_readonly_cmd("ls -la | grep x"));
	SP_EXPECT(session_workspace_is_readonly_cmd("git log && cat a"));
	SP_EXPECT(!session_workspace_is_readonly_cmd("git stash"));
	SP_EXPECT(!session_workspace_is_readonly_cmd("sed -i s/a/b/ f"));
	SP_EXPECT(!session_workspace_is_readonly_cmd("echo hi"));
	SP_EXPECT(!session_workspace_is_readonly_cmd("cat a > b"));
	SP_EXPECT(session_workspace_is_readonly_cmd("cd x; wc -l y"));
}

/**
 * @brief A third-party header comes back after a rewrite.
 */

static void test_header(void)
{
	SP_EXPECT_STR(session_workspace_preserve_third_party_header(
			      "/* Copyright Foo <a@foo.com> */\nint a;", "/* mine */\nint b;"),
		      "/* Copyright Foo <a@foo.com> */\nint b;");
	SP_EXPECT_STR(session_workspace_preserve_third_party_header("int a;", "/* x */ int b;"),
		      "/* x */ int b;");
}

/**
 * @brief Builds a command result.
 *
 * @param status  Its status.
 * @param out     Its output.
 * @param err     Its error output.
 * @param code    Its exit status, or NULL.
 * @return The result.
 */

static ToolResult *result_of(const char *status, const char *out, const char *err,
				     sp_val *code)
{
	ToolResult *r = SP_NEW(ToolResult);

	r->status = status;
	r->summary = "timed out (45s)";
	r->stdout = out;
	r->stderr = err;
	r->exit_code = code;
	r->changed_paths = Strv::create();

	return r;
}

/**
 * @brief The text of a command result.
 */

static void test_command_text(void)
{
	SP_EXPECT_STR(session_workspace_command_result_text(result_of("ok", "", "", spv_int(0))),
		      "(empty)");
	SP_EXPECT_STR(session_workspace_command_result_text(
			      result_of("failed", "out", "err", spv_int(2))), "out\nerr\n(exit 2)");
	SP_EXPECT_STR(session_workspace_command_result_text(result_of("ok", "a", "", spv_int(141))),
		      "a");
	SP_EXPECT_STR(session_workspace_command_result_text(result_of("timeout", "", "", NULL)),
		      "ERROR: timed out (45s)");
}

/**
 * @brief Builds an outcome.
 *
 * @param effect           The effect.
 * @param observed         Whether a change was observed.
 * @param detail           The detail.
 * @param recovery_failed  Whether the checkpoint failed.
 * @return The outcome.
 */

static MutationOutcome *outcome_of(enum mutation_effect effect, bool observed,
					   const char *detail, bool recovery_failed)
{
	MutationOutcome *o = SP_NEW(MutationOutcome);

	o->effect = effect;
	o->path = "p";
	o->observed = observed;
	o->detail = detail;
	o->recovery_failed = recovery_failed;

	return o;
}

/**
 * @brief The wording of each kind of outcome.
 */

static void test_mutation_text(void)
{
	bool ok = false;

	SP_EXPECT_STR(session_workspace_mutation_text(
			      outcome_of(MUTATION_EFFECT_NOOP, false, "same bytes", false), "edit",
			      "S", &ok),
		      "OK (no change): edit left the file exactly as it was -- same bytes.");
	SP_EXPECT(ok);
	SP_EXPECT_STR(session_workspace_mutation_text(
			      outcome_of(MUTATION_EFFECT_CHANGED, true, "", true), "edit", "S", &ok),
		      "ERROR: edit landed on disk (content changed), but the checkpoint could not "
		      "record it: /undo does NOT hold the file's previous content. The change "
		      "cannot be reported as a verified completion. Inspect the file before "
		      "trusting it.");
	SP_EXPECT(!ok);
	SP_EXPECT_STR(session_workspace_mutation_text(
			      outcome_of(MUTATION_EFFECT_PARTIAL, true, "half {x}", false), "write",
			      "S", &ok),
		      "ERROR: write could not be verified on disk (half {x}). Nothing may be "
		      "reported as changed that was not observed. The file WAS observed to "
		      "change; /undo restores what it held before.");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_readonly);
	SP_RUN(test_header);
	SP_RUN(test_command_text);
	SP_RUN(test_mutation_text);

	return sp_test_report();
}
