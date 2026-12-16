/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the patch guard's literal-text rules and of the prompt's coding block. */

#include <client/agent/hermes/prompt_text.h>
#include <client/agent/patch_guard.h>
#include <client/agent/prompt.h>
#include <common/sp_test.h>

/**
 * @brief A span of a content.
 *
 * @param start  First byte.
 * @param end    One past the last byte.
 * @return A vector holding the span.
 */

static Vec *span(int64_t start, int64_t end)
{
	struct fuzzy_match_span *s = SP_NEW(struct fuzzy_match_span);
	Vec *v = Vec::create();

	s->start = start;
	s->end = end;
	v->push(s);

	return v;
}

/**
 * @brief A diff needs both a hunk header and a file header; a marker drift is named.
 */

static void test_guard(void)
{
	SP_EXPECT(patch_guard_is_unified_diff("--- a/x\n+++ b/x\n@@ -1,2 +1,3 @@\n x"));
	SP_EXPECT(!patch_guard_is_unified_diff("@@ -1 +1 @@\n"));
	SP_EXPECT_STR(patch_guard_marker_drift("int a;\n+int b;\n", span(0, 15), "int a;\nint b;"),
		      "old_string only resembles the file here: line 2 of old_string starts with "
		      "'i' where the file's line starts with '+'. A leading '+' or '-' is text, "
		      "not indentation; copy the lines exactly as the file has them.");
	SP_EXPECT(patch_guard_marker_drift("int a;\n", span(0, 6), "  int a;") == NULL);
}

/**
 * @brief The todo_list advice is dropped when that tool is not offered.
 */

static void test_coding_block(void)
{
	SP_EXPECT_STR(prompt_coding_block(Strv::of("todo_list", NULL)),
		      PROMPT_TEXT_CODING_AGENT_GUIDANCE "\n" PROMPT_TEXT_EDIT_FORMAT_LINE_QWEN);
	SP_EXPECT(!sp_contains(prompt_coding_block(Strv::of("x", NULL)), "todo_list"));
	SP_EXPECT(sp_endswith(prompt_coding_block(NULL), PROMPT_TEXT_EDIT_FORMAT_LINE_QWEN));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_guard);
	SP_RUN(test_coding_block);

	return sp_test_report();
}
