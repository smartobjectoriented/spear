/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the fuzzy matching of file edits. The expected values are the
 * reference output for the same inputs.
 */

#include <client/agent/hermes/fuzzy_match.h>

#include <common/sp_test.h>

/**
 * @brief The strategy chain, its refusals and the replacement adjustments.
 */

static void test_find_and_replace(void)
{
	struct fuzzy_match_fuzzy_find_and_replace_result r;

	r = fuzzy_match_fuzzy_find_and_replace("def foo():\n    pass\n",
		"def foo():",
		"def bar():", false);
	SP_EXPECT_STR(r.new_content,
		"def bar():\n    pass\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "exact");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("a\nb\na\nb\n",
		"a\nb",
		"x", false);
	SP_EXPECT_STR(r.new_content,
		"a\nb\na\nb\n");
	SP_EXPECT_INT(r.match_count, 0);
	SP_EXPECT_STR(r.strategy, NULL);
	SP_EXPECT_STR(r.error,
		"Found 2 matches for old_string. Provide more context to make it unique, "
		"or use replace_all=True. Matches:\n  L1: a\n  L3: a");

	r = fuzzy_match_fuzzy_find_and_replace("a\nb\na\nb\n",
		"a\nb",
		"x", true);
	SP_EXPECT_STR(r.new_content,
		"x\nx\n");
	SP_EXPECT_INT(r.match_count, 2);
	SP_EXPECT_STR(r.strategy, "exact");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("    x = 1\n    y = 2\n",
		"x = 1\ny = 2",
		"x = 10\ny = 20", false);
	SP_EXPECT_STR(r.new_content,
		"    x = 10\n    y = 20\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "line_trimmed");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("if a:\n    x  =\t1\n",
		"x = 1",
		"x = 2", false);
	SP_EXPECT_STR(r.new_content,
		"if a:\n    x = 2\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "whitespace_normalized");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("say \342\200\234hello\342\200\235 \342\200\224 now\n",
		"say \"hello\" -- now",
		"say \"bye\" -- now", false);
	SP_EXPECT_STR(r.new_content,
		"say \342\200\234bye\342\200\235 \342\200\224 now\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "unicode_normalized");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("line1\n\tval = 1\nline3\n",
		"line1\\n\tval = 1",
		"line1\\n\tval = 2", false);
	SP_EXPECT_STR(r.new_content,
		"line1\\n\tval = 2\nline3\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "escape_normalized");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("def f():\n  a = 1\n  b = 2\n  c = 3\n",
		"def f():\n  a = 1\n  bb = 2\n  c = 3",
		"def f():\n  z = 0", false);
	SP_EXPECT_STR(r.new_content,
		"def f():\n  z = 0\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "block_anchor");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("x = 'it'\n",
		"x = \\'it\\'  ",
		"x = \\'that\\'", false);
	SP_EXPECT_STR(r.new_content,
		"x = 'it'\n");
	SP_EXPECT_INT(r.match_count, 0);
	SP_EXPECT_STR(r.strategy, NULL);
	SP_EXPECT_STR(r.error,
		"Escape-drift detected: old_string and new_string contain the literal seq"
		"uence \"\\\\'\" but the matched region of the file does not. This is alm"
		"ost always a tool-call serialization artifact where an apostrophe or quo"
		"te got prefixed with a spurious backslash. Re-read the file with read_fi"
		"le and pass old_string/new_string without backslash-escaping \"'\" chara"
		"cters.");

	r = fuzzy_match_fuzzy_find_and_replace("p = 'C:\\\\Users'\n",
		"p = 'C:\\\\\\\\Users'  ",
		"p = 'C:\\\\\\\\Home'", false);
	SP_EXPECT_STR(r.new_content,
		"p = 'C:\\\\Users'\n");
	SP_EXPECT_INT(r.match_count, 0);
	SP_EXPECT_STR(r.strategy, NULL);
	SP_EXPECT_STR(r.error,
		"Escape-drift detected: every backslash run in old_string is exactly twic"
		"e as long as in the matched region of the file (e.g. the file has `\\\\`"
		" where old_string has `\\\\\\\\`). The tool-call arguments were JSON-esc"
		"aped one extra time; applying new_string verbatim would double every bac"
		"kslash in the file. Re-read the file with read_file and resend old_strin"
		"g/new_string with the backslash counts exactly as they appear in the fil"
		"e.");

	r = fuzzy_match_fuzzy_find_and_replace("aaaa",
		"aa",
		"b", true);
	SP_EXPECT_STR(r.new_content,
		"bb");
	SP_EXPECT_INT(r.match_count, 2);
	SP_EXPECT_STR(r.strategy, "exact");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("caf\303\251 \342\200\224 x\n  y\303\251 = 1\n",
		"y\303\251 = 1",
		"y\303\251 = 2", false);
	SP_EXPECT_STR(r.new_content,
		"caf\303\251 \342\200\224 x\n  y\303\251 = 2\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "exact");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("one\ntwo\n",
		"   ",
		"x", false);
	SP_EXPECT_STR(r.new_content,
		"one\ntwo\n");
	SP_EXPECT_INT(r.match_count, 0);
	SP_EXPECT_STR(r.strategy, NULL);
	SP_EXPECT_STR(r.error,
		"old_string is only whitespace \342\200\224 provide non-blank text to mat"
		"ch");

	r = fuzzy_match_fuzzy_find_and_replace("one\ntwo\n",
		"zzz",
		"x", false);
	SP_EXPECT_STR(r.new_content,
		"one\ntwo\n");
	SP_EXPECT_INT(r.match_count, 0);
	SP_EXPECT_STR(r.strategy, NULL);
	SP_EXPECT_STR(r.error,
		"Could not find a match for old_string in the file");

	r = fuzzy_match_fuzzy_find_and_replace("x = 1\n\tif  a:\n\t\treturn  b\n",
		"if a:\n  return b",
		"if a:\n  return c", false);
	SP_EXPECT_STR(r.new_content,
		"x = 1\n\tif a:\n  return c\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "whitespace_normalized");
	SP_EXPECT_STR(r.error,
		NULL);

	r = fuzzy_match_fuzzy_find_and_replace("\303\251\303\251  a  b\n",
		"a b",
		"a c", false);
	SP_EXPECT_STR(r.new_content,
		"\303\251\303\251  a c\n");
	SP_EXPECT_INT(r.match_count, 1);
	SP_EXPECT_STR(r.strategy, "whitespace_normalized");
	SP_EXPECT_STR(r.error,
		NULL);
}

/**
 * @brief The "did you mean" hints of a failed match.
 */

static void test_hints(void)
{
	SP_EXPECT_STR(fuzzy_match_find_closest_lines("def fooo():\n  pass",
		"x\ndef foo():\n    pass\n  def foo():\ny\n", 2, 3),
		"   1| x\n   2| def foo():\n   3|     pass\n   4|   def foo():\n   5| y\n"
		"---\n   2| def foo():\n   3|     pass\n   4|   def foo():\n   5| y");
	SP_EXPECT_STR(fuzzy_match_find_closest_lines("  foo(x)",
		"def g():\n    foo(x)\n", 2, 3),
		"   1| def g():\n   2|     foo(x)\n\nWhitespace difference detected (\342"
		"\206\222 = tab, \302\267 = space):\n  file has: \302\267\302\267\302\267"
		"\302\267foo(x)\n  you sent: \302\267\302\267foo(x)\nUse the exact whites"
		"pace shown in 'file has'.");
	SP_EXPECT_STR(fuzzy_match_format_no_match_hint("Could not find a match", 0,
		"  retrun x",
		"def f():\n    return x\n"),
		"\n\nDid you mean one of these sections?\n   1| def f():\n   2|     retur"
		"n x");
}

/**
 * @brief The detection of an edit sent again after it landed.
 */

static void test_already_applied(void)
{
	SP_EXPECT(fuzzy_match_is_already_applied("abc new text here", "old", "new text here"));
	SP_EXPECT(!fuzzy_match_is_already_applied("abc new", "old", "new"));
	SP_EXPECT(!fuzzy_match_is_already_applied("old new text here", "old", "new text here"));
}

/**
 * @brief The exact strategy finds nothing for an empty pattern.
 *
 * The original looped forever on it.
 */

static void test_empty_pattern(void)
{
	SP_EXPECT_INT(fuzzy_match_strategy_exact("abc", "")->len, 0);
	SP_EXPECT(fuzzy_match_strategy_lookup("block_anchor") == fuzzy_match_strategy_block_anchor);
	SP_EXPECT(!fuzzy_match_strategy_lookup("nope"));
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_find_and_replace);
	SP_RUN(test_hints);
	SP_RUN(test_already_applied);
	SP_RUN(test_empty_pattern);

	return sp_test_report();
}
