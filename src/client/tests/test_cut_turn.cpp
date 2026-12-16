/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the entry a cut turn leaves in the history. */

#include <client/cli/cut_turn.h>
#include <common/sp_test.h>

/**
 * @brief A response that is not blank is kept, stripped, whatever the log.
 */

static void test_response_kept(void)
{
	SP_EXPECT_STR(cut_turn_cut_turn_reply("  done \n", Strv::of("a", NULL), "x"), "done");
}

/**
 * @brief A turn that left neither an answer nor a tool call leaves nothing.
 */

static void test_nothing_left(void)
{
	SP_EXPECT(cut_turn_cut_turn_reply("", Strv::create(), "x") == NULL);
	SP_EXPECT(cut_turn_cut_turn_reply(NULL, NULL, "x") == NULL);
	SP_EXPECT(!sp_err());
}

/**
 * @brief The note names the reason, counts every call and quotes the last three.
 */

static void test_note(void)
{
	SP_EXPECT_STR(cut_turn_cut_turn_reply(" \n", Strv::of("read a.c", "edit b.c", NULL),
					      "interrupted"),
		      "[turn cut: interrupted after 2 tool calls. Work already done this turn:\n"
		      "read a.c\nedit b.c\n]");
	SP_EXPECT_STR(cut_turn_cut_turn_reply("", Strv::of("t1", "t2", "t3", "t4", "t5", NULL),
					      "tool_budget_exhausted"),
		      "[turn cut: tool_budget_exhausted after 5 tool calls. "
		      "Work already done this turn:\nt3\nt4\nt5\n]");
}

/**
 * @brief The quoted log is cut at 1200 characters, not bytes.
 */

static void test_note_cut_in_characters(void)
{
	Strv *log = Strv::of(sp_repeat("\xC3\xA9", 700), sp_repeat("\xC3\xBC", 700), NULL);
	char *reply = cut_turn_cut_turn_reply("", log, "round_budget_exhausted");

	SP_EXPECT_INT(sp_cplen(reply), 1285);
	SP_EXPECT_INT(sp_count(reply, "\xC3\xBC"), 499);
	SP_EXPECT(sp_endswith(reply, "\xC3\xBC\n]"));
	SP_EXPECT(sp_startswith(reply, "[turn cut: round_budget_exhausted after 2 tool calls. "));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_response_kept);
	SP_RUN(test_nothing_left);
	SP_RUN(test_note);
	SP_RUN(test_note_cut_in_characters);

	return sp_test_report();
}
