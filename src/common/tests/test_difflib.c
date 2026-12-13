/* SPDX-License-Identifier: Apache-2.0 */
/* The expected values are what the reference interpreter prints for the same input. */

#include <common/sp_test.h>

#include <common/sp_difflib.h>

/**
 * @brief Writes edit operations as "tag i1:i2 j1:j2;" items.
 *
 * @param ops  Operations.
 * @return The text.
 */

static const char *ops_str(const struct sp_opcodes *ops)
{
	struct sp_buf *out = sp_buf_new();
	size_t i;

	for (i = 0; i < ops->len; i++)
		sp_buf_addf(out, "%s %lld:%lld %lld:%lld;", sp_diff_tag_str(ops->items[i].tag),
			    (long long)ops->items[i].i1, (long long)ops->items[i].i2,
			    (long long)ops->items[i].j1, (long long)ops->items[i].j2);

	return sp_buf_str(out);
}

/**
 * @brief Writes matching blocks as "a,b,size;" items.
 *
 * @param blocks  Blocks.
 * @return The text.
 */

static const char *blocks_str(const struct sp_matches *blocks)
{
	struct sp_buf *out = sp_buf_new();
	size_t i;

	for (i = 0; i < blocks->len; i++)
		sp_buf_addf(out, "%lld,%lld,%lld;", (long long)blocks->items[i].a,
			    (long long)blocks->items[i].b, (long long)blocks->items[i].size);

	return sp_buf_str(out);
}

/**
 * @brief Writes grouped operations, each group ended by "|".
 *
 * @param groups  Groups.
 * @return The text.
 */

static const char *groups_str(const struct sp_opcode_groups *groups)
{
	struct sp_buf *out = sp_buf_new();
	size_t g;

	for (g = 0; g < groups->len; g++) {
		sp_buf_add(out, ops_str(&groups->items[g]));
		sp_buf_addc(out, '|');
	}

	return sp_buf_str(out);
}

/**
 * @brief Writes one longest match as "a,b,size".
 *
 * @param x  Block.
 * @return The text.
 */

static const char *match_str(struct sp_diff_match x)
{
	return sp_fmt("%lld,%lld,%lld", (long long)x.a, (long long)x.b, (long long)x.size);
}

/**
 * @brief Closest matches joined by commas.
 *
 * @param word    Word to match.
 * @param among   Candidates.
 * @param n       Maximum number of results.
 * @param cutoff  Minimum ratio.
 * @return The matches, best first.
 */

static const char *closest(const char *word, const struct sp_strv *among, int64_t n, double cutoff)
{
	return sp_join(",", sp_get_close_matches(word, among, n, cutoff));
}

/**
 * @brief Unified diff of two lists of lines as one string.
 *
 * @param a      Old lines.
 * @param b      New lines.
 * @param from   Old name.
 * @param to     New name.
 * @param fdate  Old date.
 * @param tdate  New date.
 * @param n      Lines of context.
 * @return The diff.
 */

static const char *udiff(const struct sp_strv *a, const struct sp_strv *b, const char *from,
			 const char *to, const char *fdate, const char *tdate, int64_t n)
{
	return sp_join("", sp_unified_diff(a, b, from, to, fdate, tdate, n, NULL));
}

/**
 * @brief The numbers lo to hi - 1, one per line.
 *
 * @param lo  First number.
 * @param hi  Number after the last.
 * @return The lines, each ended by a newline.
 */

static struct sp_strv *numbered(int lo, int hi)
{
	struct sp_strv *out = sp_strv_new();
	int i;

	for (i = lo; i < hi; i++)
		sp_strv_push(out, sp_fmt("%d\n", i));

	return out;
}

/**
 * @brief ratio(), quick_ratio() and real_quick_ratio() on short string pairs.
 */

static void test_ratios(void)
{
	static const struct {
		const char *a;
		const char *b;
		const char *ratio;
		const char *quick;
		const char *real_quick;
	} cases[] = {
		{ "abcd",
		  "bcde",
		  "0.75", "0.75", "1.0" },
		{ "",
		  "",
		  "1.0", "1.0", "1.0" },
		{ "abc",
		  "",
		  "0.0", "0.0", "0.0" },
		{ "",
		  "abc",
		  "0.0", "0.0", "0.0" },
		{ "abc",
		  "abc",
		  "1.0", "1.0", "1.0" },
		{ "abc",
		  "xyz",
		  "0.0", "0.0", "1.0" },
		{ "qabxcd",
		  "abycdf",
		  "0.6666666666666666", "0.6666666666666666", "1.0" },
		{ "private Thread currentThread;",
		  "private volatile Thread currentThread;",
		  "0.8656716417910447", "0.8656716417910447", "0.8656716417910447" },
		{ "read_file",
		  "readfile",
		  "0.9411764705882353", "0.9411764705882353", "0.9411764705882353" },
		{ "read_file",
		  "write_file",
		  "0.7368421052631579", "0.7368421052631579", "0.9473684210526315" },
		{ "config.yaml",
		  "config.yml",
		  "0.9523809523809523", "0.9523809523809523", "0.9523809523809523" },
		{ "h\303\251llo w\303\266rld",
		  "hello world",
		  "0.8181818181818182", "0.8181818181818182", "1.0" },
		{ "\344\270\255\346\226\207\346\226\207\346\234\254",
		  "\344\270\255\346\226\207\346\234\254",
		  "0.8571428571428571", "0.8571428571428571", "0.8571428571428571" },
		{ "def foo(a, b):\n    return a + b\n",
		  "def foo(a, b, c):\n    return a + b + c\n",
		  "0.9014084507042254", "0.9014084507042254", "0.9014084507042254" },
		{ "the quick brown fox",
		  "the quick brown dog jumps",
		  "0.7727272727272727", "0.7727272727272727", "0.8636363636363636" },
		{ "aaaa",
		  "aa",
		  "0.6666666666666666", "0.6666666666666666", "0.6666666666666666" },
		{ "abab",
		  "baba",
		  "0.75", "1.0", "1.0" },
		{ "    return self.value",
		  "return self.value",
		  "0.8947368421052632", "0.8947368421052632", "0.8947368421052632" },
		{ "\360\237\230\200a\360\237\230\200",
		  "a\360\237\230\200a",
		  "0.6666666666666666", "0.6666666666666666", "1.0" },
	};
	struct sp_matcher *m;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		m = sp_matcher_new(cases[i].a, cases[i].b);
		SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), cases[i].ratio);
		SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), cases[i].quick);
		SP_EXPECT_STR(sp_float_repr(sp_matcher_real_quick_ratio(m)), cases[i].real_quick);
		SP_EXPECT_STR(sp_float_repr(sp_ratio(cases[i].a, cases[i].b)), cases[i].ratio);
	}

	SP_EXPECT_STR(sp_float_repr(sp_ratio(NULL, NULL)), "1.0");
	SP_EXPECT_STR(sp_float_repr(sp_ratio("abc", NULL)), "0.0");
}

/**
 * @brief Second sequences of 200 items or more: the automatic junk rule changes the result.
 */

static void test_autojunk(void)
{
	struct sp_matcher *m;
	const char *a, *b;

	a = sp_repeat("abcd ", 60);
	b = sp_repeat("abcd ", 59);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9915966386554622");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.9915966386554622");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,295;300,295,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9915966386554622");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,295;300,295,0;");

	a = sp_cat(sp_repeat("x = compute(a, b)\n", 12), "tail", NULL);
	b = sp_cat("head", sp_repeat("x = compute(a, c)\n", 12), NULL);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.0");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.9318181818181818");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "220,220,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9272727272727272");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,4,15;16,20,17;34,38,17;52,56,17;70,74,17;88,92,17;106,110,17;124,128,1"
		      "7;142,146,17;160,164,17;178,182,17;196,200,17;214,218,2;220,220,0;");

	a = sp_repeat("a", 250);
	b = sp_cat(sp_repeat("a", 100), "b", sp_repeat("a", 150), NULL);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.3992015968063872");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.998003992015968");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,100;250,251,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.5988023952095808");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,101,150;250,251,0;");

	a = sp_repeat("0123456789", 19);
	b = sp_cat(sp_repeat("0123456789", 19), "0123456789", NULL);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,190;190,200,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,190;190,200,0;");

	a = sp_repeat("0123456789", 20);
	b = sp_repeat("0123456789", 19);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,190;200,190,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9743589743589743");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,190;200,190,0;");

	a = sp_repeat("\303\251 word and more words\n", 20);
	b = sp_repeat("e word and more words\n", 20);
	m = sp_matcher_new(a, b);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.0");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.9545454545454546");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "440,440,0;");
	m = sp_matcher_new_ex(a, b, false);
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9545454545454546");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "1,1,21;23,23,21;45,45,21;67,67,21;89,89,21;111,111,21;133,133,21;155,155"
		      ",21;177,177,21;199,199,21;221,221,21;243,243,21;265,265,21;287,287,21;30"
		      "9,309,21;331,331,21;353,353,21;375,375,21;397,397,21;419,419,21;440,440,"
		      "0;");

	{
		struct sp_strv *la = sp_strv_new(), *lb = sp_strv_new();
		int i;

		for (i = 0; i < 300; i++) {
			sp_strv_push(la, sp_fmt("%d\n", i % 3));
			sp_strv_push(lb, sp_fmt("%d\n", (i + 1) % 3));
		}

		m = sp_matcher_new_lines(la, lb, true);
		SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.0");
		SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
			      "replace 0:300 0:300;");
		m = sp_matcher_new_lines(la, lb, false);
		SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.9966666666666667");
		SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
			      "delete 0:1 0:0;equal 1:300 0:299;insert 300:300 299:300;");
	}
}

/**
 * @brief Matching blocks, edit operations and longest matches, on strings and on lines.
 */

static void test_opcodes(void)
{
	struct sp_matcher *m;
	struct sp_strv *old, *new_;

	m = sp_matcher_new("qabxcd",
			   "abycdf");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "1,0,2;4,3,2;6,6,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "delete 0:1 0:0;equal 1:3 0:2;replace 3:4 2:3;equal 4:6 3:5;insert 6:6 5:"
		      "6;");

	m = sp_matcher_new("abxcd",
			   "abcd");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,2;3,2,2;5,4,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:2 0:2;delete 2:3 2:2;equal 3:5 2:4;");

	m = sp_matcher_new("",
			   "abc");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,3,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "insert 0:0 0:3;");

	m = sp_matcher_new("abc",
			   "");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "3,0,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "delete 0:3 0:0;");

	m = sp_matcher_new("",
			   "");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "");

	m = sp_matcher_new("same",
			   "same");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,4;4,4,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:4 0:4;");

	m = sp_matcher_new("h\303\251llo w\303\266rld \344\270\255",
			   "hello world \344\270\255\346\226\207");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,1;2,2,5;8,8,5;13,14,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:1 0:1;replace 1:2 1:2;equal 2:7 2:7;replace 7:8 7:8;equal 8:13 8"
		      ":13;insert 13:13 13:14;");

	m = sp_matcher_new("the cat sat on the mat",
			   "the dog sat on a mat today");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,4;7,7,8;18,16,4;22,26,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:4 0:4;replace 4:7 4:7;equal 7:15 7:15;replace 15:18 15:16;equal "
		      "18:22 16:20;insert 22:22 20:26;");

	m = sp_matcher_new("abcabcabc",
			   "cabcab");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "2,0,6;9,6,0;");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "delete 0:2 0:0;equal 2:8 0:6;delete 8:9 6:6;");

	m = sp_matcher_new(" abcd", "abcd abcd");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 0, 5, 0, 9)),
		      "0,4,5");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 0, 5, 1, 9)),
		      "0,4,5");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 1, 3, 2, 9)),
		      "1,5,2");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 2, 2, 0, 9)),
		      "2,0,0");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 0, 5, 9, 9)),
		      "0,9,0");
	SP_EXPECT_STR(match_str(sp_matcher_find_longest_match(m, 0, SP_END, 0, SP_END)),
		      "0,4,5");

	old = sp_split("one\ntwo\nthree\nfour\nfive", "\n");
	new_ = sp_split("one\n2\nthree\nfive\nsix\nseven", "\n");
	m = sp_matcher_new_lines(old, new_, false);
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:1 0:1;replace 1:2 1:2;equal 2:3 2:3;delete 3:4 3:3;equal 4:5 3:4"
		      ";insert 5:5 4:6;");
	SP_EXPECT_STR(blocks_str(sp_matcher_get_matching_blocks(m)),
		      "0,0,1;2,2,1;4,3,1;5,6,0;");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "0.5454545454545454");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_quick_ratio(m)), "0.5454545454545454");
	m = sp_matcher_new_lines(NULL, sp_strv_new(), false);
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)), "");
	SP_EXPECT_STR(sp_float_repr(sp_matcher_ratio(m)), "1.0");
	SP_EXPECT_STR(sp_diff_tag_str(SP_DIFF_INSERT), "insert");
}

/**
 * @brief Change clusters with their context, and the diffs written from them.
 */

static void test_grouped(void)
{
	struct sp_strv *a = numbered(1, 40), *b = numbered(1, 40);
	struct sp_matcher *m;

	sp_strv_insert(b, 8, "i\n");
	b->items[20] = "20x\n";
	sp_strv_pop(b, 23);
	sp_strv_pop(b, 23);
	sp_strv_pop(b, 23);
	sp_strv_pop(b, 23);
	sp_strv_pop(b, 23);
	b->items[30] = "35y\n";
	m = sp_matcher_new_lines(a, b, true);

	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 3)),
		      "equal 5:8 5:8;insert 8:8 8:9;equal 8:11 9:12;|equal 16:19 17:20;replace "
		      "19:20 20:21;equal 20:22 21:23;delete 22:27 23:23;equal 27:30 23:26;|equa"
		      "l 31:34 27:30;replace 34:35 30:31;equal 35:38 31:34;|");
	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 0)),
		      "equal 8:8 8:8;insert 8:8 8:9;equal 8:8 9:9;|equal 19:19 20:20;replace 19"
		      ":20 20:21;equal 20:20 21:21;|equal 22:22 23:23;delete 22:27 23:23;equal "
		      "27:27 23:23;|equal 34:34 30:30;replace 34:35 30:31;equal 35:35 31:31;|");
	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 1)),
		      "equal 7:8 7:8;insert 8:8 8:9;equal 8:9 9:10;|equal 18:19 19:20;replace 1"
		      "9:20 20:21;equal 20:22 21:23;delete 22:27 23:23;equal 27:28 23:24;|equal"
		      " 33:34 29:30;replace 34:35 30:31;equal 35:36 31:32;|");
	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 10)),
		      "equal 0:8 0:8;insert 8:8 8:9;equal 8:19 9:20;replace 19:20 20:21;equal 2"
		      "0:22 21:23;delete 22:27 23:23;equal 27:34 23:30;replace 34:35 30:31;equa"
		      "l 35:39 31:35;|");
	SP_EXPECT_STR(ops_str(sp_matcher_get_opcodes(m)),
		      "equal 0:8 0:8;insert 8:8 8:9;equal 8:19 9:20;replace 19:20 20:21;equal 2"
		      "0:22 21:23;delete 22:27 23:23;equal 27:34 23:30;replace 34:35 30:31;equa"
		      "l 35:39 31:35;");
	m = sp_matcher_new_lines(a, a, true);
	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 3)),
		      "");
	m = sp_matcher_new_lines(NULL, NULL, true);
	SP_EXPECT_STR(groups_str(sp_matcher_get_grouped_opcodes(m, 3)),
		      "");

	SP_EXPECT_STR(udiff(a, b, "a/numbers.txt", "b/numbers.txt", NULL, NULL, 3),
		      "--- a/numbers.txt\n+++ b/numbers.txt\n"
		      "@@ -6,6 +6,7 @@\n 6\n 7\n 8\n+i\n"
		      " 9\n 10\n 11\n@@ -17,14 +18,9 @@\n"
		      " 17\n 18\n 19\n-20\n+20x\n 21\n"
		      " 22\n-23\n-24\n-25\n-26\n-27\n 28\n"
		      " 29\n 30\n@@ -32,7 +28,7 @@\n 32\n"
		      " 33\n 34\n-35\n+35y\n 36\n 37\n"
		      " 38\n");
	SP_EXPECT_STR(udiff(a, b, "old", "new", "2024-01-01", "2024-02-02", 0),
		      "--- old\t2024-01-01\n+++ new\t2024-02-02\n"
		      "@@ -8,0 +9 @@\n+i\n@@ -20 +21 @@\n"
		      "-20\n+20x\n@@ -23,5 +23,0 @@\n-23\n"
		      "-24\n-25\n-26\n-27\n@@ -35 +31 @@\n"
		      "-35\n+35y\n");
	SP_EXPECT_STR(udiff(a, b, NULL, NULL, "", "then", 1),
		      "--- \n+++ \tthen\n@@ -8,2 +8,3 @@\n"
		      " 8\n+i\n 9\n@@ -19,10 +20,5 @@\n"
		      " 19\n-20\n+20x\n 21\n 22\n-23\n"
		      "-24\n-25\n-26\n-27\n 28\n@@ -34,3 +30,3 @@\n"
		      " 34\n-35\n+35y\n 36\n");

	{
		struct sp_strv *bare_a = sp_strv_new(), *bare_b = sp_strv_new(), *diff;
		size_t i;

		for (i = 0; i < 12; i++)
			sp_strv_push(bare_a, sp_rstrip(a->items[i]));

		for (i = 0; i < 13; i++)
			sp_strv_push(bare_b, sp_rstrip(b->items[i]));


		diff = sp_unified_diff(bare_a, bare_b, "x", "y", NULL, NULL, 2, "");
		SP_EXPECT_STR(sp_join("\n", diff),
			      "--- x\n+++ y\n@@ -7,4 +7,5 @@\n"
			      " 7\n 8\n+i\n 9\n 10");
	}
}

/**
 * @brief Unified diffs of whole texts: creation, deletion, missing final newline, several hunks.
 */

static void test_unified_text(void)
{
	const char *before, *after;

	before = "alpha\nbeta\ngamma\n";
	after = "alpha\nBETA\ngamma\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/f.txt", "b/f.txt"),
		      "--- a/f.txt\n+++ b/f.txt\n@@ -1,3 +1,3 @@\n"
		      " alpha\n-beta\n+BETA\n gamma\n");

	before = "";
	after = "first\nsecond\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "/dev/null", "b/new.txt"),
		      "--- /dev/null\n+++ b/new.txt\n@@ -0,0 +1,2 @@\n"
		      "+first\n+second\n");

	before = "first\nsecond\n";
	after = "";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/old.txt", "/dev/null"),
		      "--- a/old.txt\n+++ /dev/null\n@@ -1,2 +0,0 @@\n"
		      "-first\n-second\n");

	before = "only\n";
	after = "";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a", "b"),
		      "--- a\n+++ b\n@@ -1 +0,0 @@\n-only\n");

	before = "";
	after = "only\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a", "b"),
		      "--- a\n+++ b\n@@ -0,0 +1 @@\n+only\n");

	before = "same\n";
	after = "same\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a", "b"),
		      "");

	before = "no newline";
	after = "no newline at end\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/x", "b/x"),
		      "--- a/x\n+++ b/x\n@@ -1 +1 @@\n"
		      "-no newline+no newline at end\n");

	before = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\n"
		 "l\nm\nn\no\np\nq\nr\ns\nt\n";
	after = "a\nB\nc\nd\ne\nf\ng\nh\ni\nj\nk\n"
		"l\nm\nn\no\np\nq\nR\ns\nt\nu\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "cfg (current)", "cfg (generated)"),
		      "--- cfg (current)\n+++ cfg (generated)\n"
		      "@@ -1,5 +1,5 @@\n a\n-b\n+B\n c\n"
		      " d\n e\n@@ -15,6 +15,7 @@\n o\n"
		      " p\n q\n-r\n+R\n s\n t\n+u\n");

	before = "crlf\r\nline\r\nend\r\n";
	after = "crlf\r\nLINE\r\nend\r\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/w", "b/w"),
		      "--- a/w\n+++ b/w\n@@ -1,3 +1,3 @@\n"
		      " crlf\r\n-line\r\n+LINE\r\n end\r\n");

	before = "caf\303\251\n\344\270\255\346\226\207\n";
	after = "cafe\n\344\270\255\346\226\207\n"
		"\360\237\230\200\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/u", "b/u"),
		      "--- a/u\n+++ b/u\n@@ -1,2 +1,3 @@\n"
		      "-caf\303\251\n+cafe\n \344\270\255\346\226\207\n"
		      "+\360\237\230\200\n");

	before = "def f():\n    x = 1\n    y = 2\n"
		 "    return x + y\n\n\ndef g():\n"
		 "    pass\n";
	after = "def f():\n    x = 1\n    y = 3\n"
		"    z = 4\n    return x + y + z\n"
		"\n\ndef g():\n    return None\n";
	SP_EXPECT_STR(sp_unified_diff_text(before, after, "a/m", "b/m"),
		      "--- a/m\n+++ b/m\n@@ -1,8 +1,9 @@\n"
		      " def f():\n     x = 1\n-    y = 2\n"
		      "-    return x + y\n+    y = 3\n"
		      "+    z = 4\n+    return x + y + z\n"
		      " \n \n def g():\n-    pass\n+    return None\n");
}

/**
 * @brief Closest matches: order by score, ties by text, limits and cutoffs.
 */

static void test_close_matches(void)
{
	struct sp_strv *fruit = sp_strv_of("ape", "apple", "peach", "puppy", NULL);
	struct sp_strv *words = sp_split(
		"False None True and as assert async await break class continue def del"
		" elif else except finally for from global if import in is lambda nonlo"
		"cal not or pass raise return try while with yield", " ");
	struct sp_strv *tools = sp_split(
		"delegate_task edit_file memory patch read_file search_files session_se"
		"arch skill_view skills_list terminal todo web_extract web_search write"
		"_file", " ");
	struct sp_strv *among;

	SP_EXPECT_STR(closest("appel", fruit, 3, 0.6),
		      "apple,ape");
	SP_EXPECT_STR(closest("wheel", words, 3, 0.6),
		      "while");
	SP_EXPECT_STR(closest("Apple", words, 3, 0.6),
		      "");
	SP_EXPECT_STR(closest("accept", words, 3, 0.6),
		      "except");
	SP_EXPECT_STR(closest("read_fil", tools, 3, 0.6),
		      "read_file,edit_file,write_file");
	SP_EXPECT_STR(closest("websearch", tools, 3, 0.6),
		      "web_search,session_search,web_extract");
	SP_EXPECT_STR(closest("file", tools, 3, 0.3),
		      "read_file,edit_file,write_file");
	SP_EXPECT_STR(closest("file", tools, 5, 0.0),
		      "read_file,edit_file,write_file,search_files,skill_view");
	SP_EXPECT_STR(closest("skill", tools, 1, 0.6),
		      "skill_view");
	SP_EXPECT_STR(closest("search", tools, 2, 0.5),
		      "web_search,search_files");
	among = sp_split("ba ab abc ab b", " ");
	SP_EXPECT_STR(closest("ab", among, 5, 0.0),
		      "ab,ab,abc,b,ba");
	among = sp_split("abd abe abf xbc", " ");
	SP_EXPECT_STR(closest("abc", among, 3, 0.6),
		      "xbc,abf,abe");
	among = sp_split("cafe caf\303\251s \303\251cole face", " ");
	SP_EXPECT_STR(closest("caf\303\251", among, 3, 0.5),
		      "caf\303\251s,cafe");
	SP_EXPECT_STR(closest("zzz", tools, 3, 0.6),
		      "");
	SP_EXPECT_STR(closest("anything", NULL, 3, 0.6),
		      "");
	SP_EXPECT_STR(closest("terminal", tools, 3, 1.0),
		      "terminal");

	SP_EXPECT(sp_get_close_matches("x", fruit, 0, 0.6) == NULL && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "n must be > 0: 0");
	sp_err_clear();
	SP_EXPECT(sp_get_close_matches("x", fruit, 3, 1.5) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "cutoff must be in [0.0, 1.0]: 1.5");
	sp_err_clear();
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_ratios);
	SP_RUN(test_autojunk);
	SP_RUN(test_opcodes);
	SP_RUN(test_grouped);
	SP_RUN(test_unified_text);
	SP_RUN(test_close_matches);

	return sp_test_report();
}
