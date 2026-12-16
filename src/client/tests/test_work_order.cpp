/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the work-order sections, acceptance checks and tally. */

#include <common/sp_test.h>
#include <client/task/work_order.h>

#define ORDER                                                                         \
	"intro\n## Scope\nnothing\n"                                                  \
	"## A. command_wire.h -- the subtype becomes a parameter\n"                   \
	"Edit src/command/command_wire.h and command_wire.c.\n"                       \
	"## B) cmdlink.c changes\n"                                                   \
	"Touch src/link/cmdlink.c, also ./x/command_wire.c and \xC3\xA9.rs\n"         \
	"### C. Style only\nno files here\n"                                          \
	"## Acceptance\n"                                                             \
	"A: grep -q CmdAckKind src/command/command_wire.h\n"                          \
	"B : make -C src   \n"                                                        \
	"*: cmake --build build\n"                                                    \
	"## After\nZ: ignored\n"

#define DIFF_HEAD                                                                     \
	"\n\n---\nWORK ORDER TALLY (written by the harness from the diff; the model "  \
	"neither sees nor writes it)\n"

#define CHECK_HEAD                                                                    \
	"\n\n---\nWORK ORDER TALLY (written by the harness by running the order's own " \
	"acceptance checks; the model neither sees nor writes it)\n"

#define DEMAND_TAIL                                                                   \
	" Changing the signature until the tree compiles is section A's work, not the " \
	"task. Make the edit each one needs, with a SHORT old_text copied verbatim "  \
	"from the file. If a section genuinely needs no change, say which and why -- " \
	"but do not report the task complete while its check fails."

/**
 * @brief A runner passing the checks that contain "grep".
 *
 * @param ctx      Unused.
 * @param command  The check.
 * @return True when the check contains "grep".
 */

static bool run_grep(void *ctx, const char *command)
{
	return strstr(command, "grep") != NULL;
}

/**
 * @brief A runner failing every check that contains "make".
 *
 * @param ctx      Unused.
 * @param command  The check.
 * @return True when the check does not contain "make".
 */

static bool run_no_make(void *ctx, const char *command)
{
	return strstr(command, "make") == NULL;
}

/**
 * @brief A runner passing the A check and the gate only.
 *
 * @param ctx      Unused.
 * @param command  The check.
 * @return True for the A check and the gate.
 */

static bool run_a_and_gate(void *ctx, const char *command)
{
	return strstr(command, "CmdAck") || strstr(command, "cmake");
}

/**
 * @brief Serialises a value the way the expected outputs were written.
 *
 * @param v  The value.
 * @return Its JSON text.
 */

static const char *json(const sp_val *v)
{
	return sp_json_dumps(v);
}

/**
 * @brief Sections, their files and the acceptance block.
 */

static void test_parse(void)
{
	SP_EXPECT_STR(json(work_order_sections(ORDER)),
		      "[{\"label\": \"A\", \"title\": \"command_wire.h -- the subtype becomes a "
		      "parameter\", \"files\": [\"command_wire.h\", \"command_wire.c\"]}, "
		      "{\"label\": \"B\", \"title\": \"cmdlink.c changes\", \"files\": "
		      "[\"cmdlink.c\", \"command_wire.c\", \"\\u00e9.rs\"]}, {\"label\": \"C\", "
		      "\"title\": \"Style only\", \"files\": [\"command_wire.h\"]}]");
	SP_EXPECT_STR(json(work_order_acceptance(ORDER)),
		      "[{\"label\": \"A\", \"check\": \"grep -q CmdAckKind "
		      "src/command/command_wire.h\"}, {\"label\": \"B\", \"check\": \"make -C "
		      "src\"}, {\"label\": \"*\", \"check\": \"cmake --build build\"}]");
	SP_EXPECT_INT(spv_len(work_order_acceptance("## A. x\n")), 0);
	SP_EXPECT_INT(spv_len(work_order_sections(NULL)), 0);
}

/**
 * @brief The diff tally and the untouched sections.
 */

static void test_diff(void)
{
	Strv *link = Strv::of("src/link/cmdlink.c", NULL);

	SP_EXPECT_STR(json(work_order_unaddressed(ORDER, link)),
		      "[{\"label\": \"A\", \"title\": \"command_wire.h -- the subtype becomes a "
		      "parameter\", \"files\": [\"command_wire.h\", \"command_wire.c\"]}, "
		      "{\"label\": \"C\", \"title\": \"Style only\", \"files\": "
		      "[\"command_wire.h\"]}]");
	SP_EXPECT_STR(work_order_record(ORDER, link, NULL),
		      DIFF_HEAD "Sections with a write this turn: B\nSections whose files were "
				"never written to: A (command_wire.h, command_wire.c); C "
				"(command_wire.h)");
	SP_EXPECT_STR(work_order_record(ORDER, Strv::of("a/command_wire.h", "cmdlink.c", NULL),
					NULL),
		      "");
	SP_EXPECT_STR(work_order_record(ORDER, Strv::create(), spv_list()), "");
}

/**
 * @brief Acceptance checks, the gate and the check tally.
 */

static void test_checks(void)
{
	const char *all = "[{\"label\": \"*\", \"check\": \"cmake --build build\"}, {\"label\": "
			  "\"A\", \"check\": \"grep -q CmdAckKind src/command/command_wire.h\"}, "
			  "{\"label\": \"B\", \"check\": \"make -C src\"}]";
	const char *gated = CHECK_HEAD "The order's gate check fails, so no section is verified: "
				       "`cmake --build build`\nSections not verified: A, B";
	sp_val *missing;

	SP_EXPECT_STR(json(work_order_unmet(ORDER, run_grep, NULL)), all);
	SP_EXPECT_STR(json(work_order_unmet(ORDER, run_no_make, NULL)), all);
	SP_EXPECT_STR(work_order_record(ORDER, NULL, work_order_unmet(ORDER, run_grep, NULL)),
		      gated);

	missing = work_order_unmet(ORDER, run_a_and_gate, NULL);
	SP_EXPECT_STR(json(missing), "[{\"label\": \"B\", \"check\": \"make -C src\"}]");
	SP_EXPECT_STR(work_order_record(ORDER, NULL, missing),
		      CHECK_HEAD "Sections whose check passes: A\nSections whose check fails: "
				 "B (`make -C src`)");
}

/**
 * @brief The demand, with and without checks.
 */

static void test_demand(void)
{
	sp_val *missing = work_order_unmet(ORDER, run_no_make, NULL);

	spv_set_str(spv_at(missing, 0), "output", sp_repeat("error: x", 20));
	SP_EXPECT_STR(work_order_record(ORDER, NULL, missing),
		      CHECK_HEAD "The order's gate check fails, so no section is verified: "
				 "`cmake --build build`\nSections not verified: A, B");
	SP_EXPECT_STR(
		work_order_demand(missing),
		"The work order has sections that are not done: * (`cmake --build build` -> "
		"error: xerror: xerror: xerror: xerror: xerror: xerror: xerror: xerror: xerror: "
		"xerror: xer); A (`grep -q CmdAckKind src/command/command_wire.h`); B (`make -C "
		"src`). Each one shows the command that decides it: RUN THAT COMMAND FIRST and "
		"read its output. Part of the section may already be done -- asked for a section "
		"it had half-written, a turn appended the same test functions a second time and "
		"the file stopped compiling on four redefinitions. Edit only what the check "
		"still needs." DEMAND_TAIL);
	SP_EXPECT_STR(work_order_demand(work_order_unaddressed(ORDER, NULL)),
		      "The work order has sections that are not done: A (command_wire.h, "
		      "command_wire.c); B (cmdlink.c, command_wire.c, \xC3\xA9.rs); C "
		      "(command_wire.h)." DEMAND_TAIL);
}

/**
 * @brief Runs the work-order tests.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_parse);
	SP_RUN(test_diff);
	SP_RUN(test_checks);
	SP_RUN(test_demand);

	return sp_test_report();
}
