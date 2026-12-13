/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the regular expressions. The patterns are mostly taken from the
 * harness sources and every expected value is the reference output on the
 * same pattern and subject.
 */

#include <stdlib.h>

#include <common/sp_re.h>
#include <common/sp_test.h>

/**
 * @brief Encodes a list of optional strings so that lists compare as text.
 *
 * Each item is "<bytes>:<text>", or "~" when it is NULL; items are separated
 * by commas.
 *
 * @param v  List; NULL gives "(null)".
 * @return The encoding.
 */

static const char *enc(const struct sp_strv *v)
{
	struct sp_buf *out;
	size_t k;

	if (!v)
		return "(null)";

	out = sp_buf_new();

	for (k = 0; k < v->len; k++) {
		if (k)
			sp_buf_add(out, ",");

		if (v->items[k])
			sp_buf_add(out, sp_fmt("%zu:%s", strlen(v->items[k]), v->items[k]));
		else
			sp_buf_add(out, "~");
	}

	return sp_buf_str(out);
}

/**
 * @brief Describes a match: span, every group from 0, and lastindex.
 *
 * @param m  Match; NULL gives "-".
 * @return "<start>-<end> <groups> last=<n>", the groups encoded by enc().
 */

static const char *mrepr(const struct sp_match *m)
{
	struct sp_strv *all;
	size_t g;

	if (!m)
		return "-";

	all = sp_strv_new();

	for (g = 0; g <= sp_match_ngroups(m); g++)
		sp_strv_push(all, sp_match_group(m, g));

	return sp_fmt("%zd-%zd %s last=%zu", sp_match_start(m, 0), sp_match_end(m, 0), enc(all),
		      sp_match_lastindex(m));
}

/**
 * @brief search() on real and edge-case patterns: groups, spans, lastindex.
 */

static void test_search(void)
{
	static const struct {
		const char *pattern;
		int flags;
		const char *s, *want;
	} search[] = {
		{ "\\b(?:sk|rk|pk)-[A-Za-z0-9_-]{16,}\\b",
		  0,
		  "token=sk-abcdefghijklmnop_123 end",
		  "6-29 23:sk-abcdefghijklmnop_123 last=0" },
		{ "\\b(\\d+(?:\\.\\d+)+)(?:-\\d+)?\\b",
		  0,
		  "see clause 4.2.1-3 and 5.1",
		  "11-18 7:4.2.1-3,5:4.2.1 last=1" },
		{ "[\\w.\\-/]*\\w\\.[A-Za-z0-9_+]{1,8}\\b|\\b\\w+\\(\\)",
		  0,
		  "edit src/main.c then call run()",
		  "5-15 10:src/main.c last=0" },
		{ "^(?P<subject>.+?)\\b(?:shall|must)\\s+(?:be\\s+set\\s+to|be\\s+equal\\s+to)",
		  SP_RE_I,
		  "The ctrl field SHALL be set to 0",
		  "0-30 30:The ctrl field SHALL be set to,15:The ctrl field  last=1" },
		{ "^(?P<key>\\d{1,3})\\s+(?P<name>[A-Za-z][\\w./-]{0,24})\\b",
		  0,
		  "12  frame.len rest",
		  "0-13 13:12  frame.len,2:12,9:frame.len last=2" },
		{ "^\\s*table\\s+(?P<label>[0-9]+(?:[.\\-][0-9]+)*)",
		  SP_RE_I,
		  "  Table 7-3.2: fields",
		  "0-13 13:  Table 7-3.2,5:7-3.2 last=1" },
		{ "(?<![\\w.-])[^\\W\\d_]+$|[,(\\[{]$",
		  0,
		  "the answer was cut off mid wor",
		  "27-30 3:wor last=0" },
		{ "(?<![\\w.-])[^\\W\\d_]+$|[,(\\[{]$", 0, "trailing comma,", "14-15 1:, last=0" },
		{ "^#{1,4}\\s+([A-Z])[.)]\\s+(.+?)\\s*$",
		  SP_RE_M,
		  "intro\n## B) Build the thing  \nmore",
		  "6-29 23:## B) Build the thing  ,1:B,15:Build the thing last=2" },
		{ "^\\s*(?P<path>[^\\s:]+):(?P<line>\\d+):(?P<body>.*)$",
		  0,
		  "  src/a.c:42:  int x;",
		  "0-21 21:  src/a.c:42:  int x;,7:src/a.c,2:42,8:  int x; last=3" },
		{ "(?<![\\w])[A-Za-z]:[\\\\/](?:[^\\s)>\\]\\\"'`,;]*)",
		  0,
		  "open C:\\Users\\me\\file.txt, then",
		  "5-25 20:C:\\Users\\me\\file.txt last=0" },
		{ "(?:^|\\s)[\\w./-]+\\.[A-Za-z0-9]{1,8}(?=\\s|$|[:,])",
		  0,
		  "look at docs/readme.md: now",
		  "7-22 15: docs/readme.md last=0" },
		{ "^\\.DEFAULT_GOAL\\s*:?=\\s*(\\S+)",
		  SP_RE_M,
		  "all: x\n.DEFAULT_GOAL := build\n",
		  "7-29 22:.DEFAULT_GOAL := build,5:build last=1" },
		{ "^([A-Za-z0-9_-][A-Za-z0-9_.-]*)\\s*:(?!=)",
		  SP_RE_M,
		  "CC := gcc\nall: main.o\n",
		  "10-14 4:all:,3:all last=1" },
		{ "\\b(?:tests?|verification|bench)\\b.{0,32}\\bpassed\\b",
		  0,
		  "all the tests have passed today",
		  "8-25 17:tests have passed last=0" },
		{ "^@@ -\\d+(?:,\\d+)? \\+\\d+(?:,\\d+)? @@",
		  SP_RE_M,
		  "--- a\n+++ b\n@@ -1,3 +1 @@ ctx",
		  "12-25 13:@@ -1,3 +1 @@ last=0" },
		{ "file://|localhost[:/]|(?<![\\w-])/(?:home|Users|mnt|var|opt)/",
		  0,
		  "see x/opt/a and /opt/b",
		  "16-21 5:/opt/ last=0" },
		{ "\\b(reserved|padding|pad\\b|best.guess|assumed|placeholder)",
		  SP_RE_I,
		  "bits 3-7 are Reserved",
		  "13-21 8:Reserved,8:Reserved last=1" },
		{ "^\\s*\\.\\.\\s+\\w|^[=#~^*+-]{4,}\\s*$",
		  SP_RE_M,
		  "Title\n=====\ntext",
		  "6-11 5:===== last=0" },
		{ "\\bstd-[0-9a-f]{32}\\b",
		  0,
		  "ref std-0123456789abcdef0123456789abcdef.",
		  "4-40 36:std-0123456789abcdef0123456789abcdef last=0" },
		{ "(?P<word>\\w+)\\s+(?P=word)",
		  0,
		  "this is is a test",
		  "2-7 5:is is,2:is last=1" },
		{ "(a)|(b)", 0, "b", "0-1 1:b,~,1:b last=2" },
		{ "((a)(b))", 0, "xab", "1-3 2:ab,2:ab,1:a,1:b last=1" },
		{ "(?i)stra\\u00dfe", 0, "STRASSE Stra\303\237e", "8-15 7:Stra\303\237e last=0" },
		{ "\\w+", 0, "\303\251t\303\251 caf\303\251", "0-5 5:\303\251t\303\251 last=0" },
		{ "\\w+", SP_RE_A, "\303\251t\303\251 cafe", "2-3 1:t last=0" },
		{ "\\d+", 0, "x\331\243\331\244y", "1-5 4:\331\243\331\244 last=0" },
		{ "\\s+", 0, "a\302\240\342\200\203b", "1-6 5:\302\240\342\200\203 last=0" },
		{ "\\s+", SP_RE_A, "a\302\240 b", "3-4 1:  last=0" },
		{ "a{,2}b", 0, "aaab", "1-4 3:aab last=0" },
		{ "x{", 0, "ax{b", "1-3 2:x{ last=0" },
		{ "a{1,2", 0, "a{1,2", "0-5 5:a{1,2 last=0" },
		{ "end\\Z", 0, "the end\n", "-" },
		{ "end$", 0, "the end\n", "4-7 3:end last=0" },
		{ "^b", SP_RE_M, "a\nb", "2-3 1:b last=0" },
		{ "(?x) a \\  b  # comment\n [ ]c", 0, "xa b c", "1-6 5:a b c last=0" },
		{ "(?s)a.b", 0, "a\nb", "0-3 3:a\nb last=0" },
		{ "a.b", 0, "a\nb", "-" },
		{ "(?i:A)b", 0, "ab Ab aB", "0-2 2:ab last=0" },
		{ "\\bi\\b", SP_RE_I, "\304\260 x", "0-2 2:\304\260 last=0" },
		{ "i", SP_RE_I | SP_RE_A, "\304\260\304\261I", "4-5 1:I last=0" },
		{ "[a-z]+", SP_RE_I, "\342\204\252\305\277!", "0-5 5:\342\204\252\305\277 last=0" },
		{ "[\\s\\d]+", 0, "a 1\302\2402b", "1-6 5: 1\302\2402 last=0" },
		{ "(?<=\\$)\\d+(?:\\.\\d\\d)?", 0, "cost $12.50 now", "6-11 5:12.50 last=0" },
		{ "a*+a", 0, "aaa", "-" },
		{ "(?>a+)b", 0, "aaab", "0-4 4:aaab last=0" },
		{ "(a)?b", 0, "b", "0-1 1:b,~ last=0" },
		{ "[[:alpha:]]+", 0, "x:a][", "2-4 2:a] last=0" },
		{ "\\x41\\u00e9\\101", 0, "zA\303\251A", "1-5 4:A\303\251A last=0" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(search); i++) {
		SP_EXPECT_STR(mrepr(sp_re_search_p(search[i].pattern, search[i].flags,
						   search[i].s)), search[i].want);
		SP_EXPECT(!sp_err());
		sp_err_clear();
	}
}

/**
 * @brief match() and fullmatch() anchoring.
 */

static void test_match(void)
{
	static const struct {
		const char *op, *pattern;
		int flags;
		const char *s, *want;
	} match[] = {
		{ "match", "\\d+", 0, "123abc", "0-3 3:123 last=0" },
		{ "match", "\\d+", 0, "abc123", "-" },
		{ "fullmatch", "[a-z]+", 0, "abc", "0-3 3:abc last=0" },
		{ "fullmatch", "[a-z]+", 0, "abc1", "-" },
		{ "fullmatch", "a|ab", 0, "ab", "0-2 2:ab last=0" },
		{ "fullmatch", "[A-Za-z_][A-Za-z0-9_]*", 0, "foo_bar9", "0-8 8:foo_bar9 last=0" },
		{ "fullmatch", "\\d+(?:\\.\\d+)*", 0, "1.2.3\n", "-" },
	};
	struct sp_match *m;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(match); i++) {
		if (!strcmp(match[i].op, "match"))
			m = sp_re_match_p(match[i].pattern, match[i].flags, match[i].s);
		else
			m = sp_re_fullmatch_p(match[i].pattern, match[i].flags, match[i].s);

		SP_EXPECT_STR(mrepr(m), match[i].want);
	}
}

/**
 * @brief findall() with zero or one group, empty matches included.
 */

static void test_findall(void)
{
	static const struct {
		const char *pattern;
		int flags;
		const char *s, *want;
	} findall[] = {
		{ "\\b[A-Z][A-Za-z0-9]*_[A-Z0-9_]{2,}\\b",
		  0,
		  "set Foo_BAR and X_Y1 or REG_CTRL_EN",
		  "7:Foo_BAR,4:X_Y1,11:REG_CTRL_EN" },
		{ "\\b([A-Za-z_]\\w*)=[\\\"']?(?:\\$\\(mktemp\\b|/tmp/)",
		  0,
		  "D=$(mktemp -d) E='/tmp/x' F=/var",
		  "1:D,1:E" },
		{ "^([A-Za-z0-9_.-]+)\\s*:(?!=)",
		  SP_RE_M,
		  "all: a\nCC := gcc\nclean :\n",
		  "3:all,5:clean" },
		{ "\\b\\d+(?:\\.\\d+)+(?:-\\d+)?\\b", 0, "1.2 and 3.4.5-6, v7", "3:1.2,7:3.4.5-6" },
		{ "", 0, "abc", "0:,0:,0:,0:" },
		{ "a*", 0, "baaac", "0:,3:aaa,0:,0:" },
		{ "\\b", 0, "ab cd", "0:,0:,0:,0:" },
		{ "(a)|b", 0, "abab", "1:a,0:,1:a,0:" },
		{ "x*", 0, "", "0:" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(findall); i++)
		SP_EXPECT_STR(enc(sp_re_findall_p(findall[i].pattern, findall[i].flags,
						  findall[i].s)), findall[i].want);
}

/**
 * @brief sub() and subn(): templates, counts, empty matches.
 */

static void test_sub(void)
{
	static const struct {
		const char *pattern;
		int flags;
		const char *repl, *s;
		int64_t count;
		const char *want;
	} sub[] = {
		{ "\\b[0-9a-f]{8,}\\b",
		  0,
		  "<id>",
		  "run deadbeef00 and cafe",
		  0,
		  "run <id> and cafe" },
		{ "[ \\t]+$", SP_RE_M, "", "a  \nb\t\nc", 0, "a\nb\nc" },
		{ "(\\w+)@(\\w+)",
		  0,
		  "\\2 at \\1",
		  "me@host you@there",
		  0,
		  "host at me there at you" },
		{ "(?P<k>\\w+)=(?P<v>\\w+)",
		  0,
		  "\\g<v>=\\g<k>;\\g<0>",
		  "a=1 b=2",
		  0,
		  "1=a;a=1 2=b;b=2" },
		{ "x*", 0, "-", "abxd", 0, "-a-b--d-" },
		{ "", 0, "-", "abc", 0, "-a-b-c-" },
		{ "a", 0, "\\n\\t\\\\[\\g<0>]", "xa", 0, "x\n\t\\[a]" },
		{ "(a)|(b)", 0, "[\\1\\2]", "ab", 0, "[a][b]" },
		{ "o", 0, "0", "foo boo", 2, "f00 boo" },
		{ "\\s+", 0, " ", " a \302\240 b ", 0, " a b " },
		{ "(?i)HELLO", 0, "bye", "hello Hello", 1, "bye Hello" },
		{ "\\d", 0, "\\0\\101", "1", 0, "\000A" },
		{ "(.)", 0, "\\1\\.", "ab", 0, "a\\.b\\." },
	};
	static const struct {
		const char *pattern;
		int flags;
		const char *repl, *s, *want;
		size_t n;
	} subn[] = {
		{ "a|(?=b)", 0, "-", "abab", "--b--b", 4 },
		{ "\\d+", 0, "#", "a1b22c333", "a#b#c#", 3 },
	};
	size_t i, n;

	for (i = 0; i < SP_ARRAY_LEN(sub); i++)
		SP_EXPECT_STR(sp_re_sub_p(sub[i].pattern, sub[i].flags, sub[i].repl, sub[i].s,
					  sub[i].count), sub[i].want);

	for (i = 0; i < SP_ARRAY_LEN(subn); i++) {
		SP_EXPECT_STR(sp_re_subn_p(subn[i].pattern, subn[i].flags, subn[i].repl,
					   subn[i].s, 0, &n), subn[i].want);
		SP_EXPECT_INT(n, subn[i].n);
	}
}

/**
 * @brief split(): captured separators, empty matches, maxsplit.
 */

static void test_split(void)
{
	static const struct {
		const char *pattern;
		int flags;
		const char *s;
		int64_t maxsplit;
		const char *want;
	} split[] = {
		{ "(?<=\\.)\\s+(?=[A-Z])",
		  0,
		  "One. Two.  three. Four",
		  0,
		  "4:One.,12:Two.  three.,4:Four" },
		{ "((?<=[.!?])\\s+|\\n+)", 0, "Hi! Yes.\n\nNo", 0, "3:Hi!,1: ,4:Yes.,2:\n\n,2:No" },
		{ "(?<=[.!?])\\s+|\\n+", 0, "a. b\n\nc", 0, "2:a.,1:b,1:c" },
		{ "(&&|\\|\\||(?<![&>|])&(?![&>])|[;|\\n])",
		  0,
		  "make && ./a | tee x; b &",
		  0,
		  "5:make ,2:&&,5: ./a ,1:|,6: tee x,1:;,3: b ,1:&,0:" },
		{ "x*", 0, "axbc", 0, "0:,1:a,0:,1:b,1:c,0:" },
		{ "", 0, "abc", 0, "0:,1:a,1:b,1:c,0:" },
		{ "\\b", 0, "a b", 0, "0:,1:a,1: ,1:b,0:" },
		{ "(a)|(b)", 0, "xaybz", 0, "1:x,1:a,~,1:y,~,1:b,1:z" },
		{ ",", 0, "a,b,c,d", 2, "1:a,1:b,3:c,d" },
		{ "\\W+", 0, "Words, words, words.", 0, "5:Words,5:words,5:words,0:" },
		{ "^", SP_RE_M, "a\nb\n", 0, "0:,2:a\n,2:b\n,0:" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(split); i++)
		SP_EXPECT_STR(enc(sp_re_split_p(split[i].pattern, split[i].flags, split[i].s,
						split[i].maxsplit)), split[i].want);
}

/**
 * @brief escape() is byte-exact.
 */

static void test_escape(void)
{
	static const struct {
		const char *s, *want;
	} escape[] = {
		{ "a.b*c", "a\\.b\\*c" },
		{ "1+1=2 (ok)?", "1\\+1=2\\ \\(ok\\)\\?" },
		{ "tab\there\n", "tab\\\there\\\n" },
		{ "~/path-to/file#1 & {x}", "\\~/path\\-to/file\\#1\\ \\&\\ \\{x\\}" },
		{ "caf\303\251_\"quote\"%@!,:<>=", "caf\303\251_\"quote\"%@!,:<>=" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(escape); i++) {
		SP_EXPECT_STR(sp_re_escape(escape[i].s), escape[i].want);
		SP_EXPECT(sp_re_fullmatch_p(sp_re_escape(escape[i].s), 0, escape[i].s) != NULL);
	}
}

/**
 * @brief Invalid patterns raise ReError with the reference message.
 */

static void test_errors(void)
{
	static const struct {
		const char *pattern, *want;
	} errors[] = {
		{ "(abc", "missing ), unterminated subpattern at position 0" },
		{ "abc)", "unbalanced parenthesis at position 3" },
		{ "a**", "multiple repeat at position 2" },
		{ "*a", "nothing to repeat at position 0" },
		{ "[b-a]", "bad character range b-a at position 1" },
		{ "(?P<1x>a)", "bad character in group name '1x' at position 4" },
		{ "\\q", "bad escape \\q at position 0" },
		{ "(?P=nope)", "unknown group name 'nope' at position 4" },
		{ "a(?i)b", "global flags not at the start of the expression at position 1" },
		{ "(?<=a+)b", "look-behind requires fixed-width pattern" },
		{ "[abc", "unterminated character set at position 0" },
		{ "(?P<a>x)(?P<a>y)",
		  "redefinition of group name 'a' as group 2; was group 1 at position 12" },
		{ "\\2(a)", "invalid group reference 2 at position 1" },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(errors); i++) {
		SP_EXPECT(!sp_re_compile(errors[i].pattern, 0));
		SP_EXPECT(sp_err_is(&ReError));
		SP_EXPECT_STR(sp_err_msg(), errors[i].want);
		sp_err_clear();
	}
}

/**
 * @brief Doubles the number a match holds, for the callback form of sub.
 *
 * @param m    Match of \d+.
 * @param ctx  Counts the calls.
 * @return The doubled number as text.
 */

static char *twice(const struct sp_match *m, void *ctx)
{
	(*(int *)ctx)++;

	return sp_fmt("%lld", 2 * atoll(sp_match_group(m, 0)));
}

/**
 * @brief Match accessors, start offsets, callbacks, the cache and NULL inputs.
 */

static void test_objects(void)
{
	struct sp_re *re = sp_re_compile("(?P<y>\\d{4})-(?P<m>\\d\\d)(-(?P<d>\\d\\d))?", 0);
	struct sp_match *m = sp_re_search(re, "on 2024-06 ok");
	ssize_t start, end;
	sp_val *dict;
	int calls = 0;

	SP_EXPECT(re == sp_re_compile("(?P<y>\\d{4})-(?P<m>\\d\\d)(-(?P<d>\\d\\d))?", 0));
	SP_EXPECT_INT(sp_re_groups(re), 4);
	SP_EXPECT_INT(sp_re_group_index(re, "d"), 4);
	SP_EXPECT_STR(sp_match_named(m, "y"), "2024");
	SP_EXPECT_INT(sp_match_start_named(m, "m"), 8);
	SP_EXPECT_INT(sp_match_end_named(m, "m"), 10);
	SP_EXPECT_INT(sp_match_lastindex(m), 2);
	SP_EXPECT_STR(sp_match_lastgroup(m), "m");
	SP_EXPECT_STR(enc(sp_match_groups(m)), "4:2024,2:06,~,~");
	SP_EXPECT(!sp_match_span(m, 3, &start, &end) && start == -1 && end == -1);
	SP_EXPECT_STR(sp_match_expand(m, "\\g<y>/\\g<m>"), "2024/06");

	dict = sp_match_groupdict(m);
	SP_EXPECT_STR(spv_get_str(dict, "m"), "06");
	SP_EXPECT(spv_is_none(spv_get(dict, "d")) && spv_len(dict) == 3);

	SP_EXPECT_STR(mrepr(sp_re_search_at(sp_re_compile("(?<=a)b", 0), "ab", 1)),
		      "1-2 1:b last=0");
	SP_EXPECT(!sp_re_search_at(sp_re_compile("^b", 0), "ab", 1));
	SP_EXPECT_STR(mrepr(sp_re_match_at(sp_re_compile("b", 0), "ab", 1)), "1-2 1:b last=0");
	SP_EXPECT_STR(mrepr(sp_re_fullmatch_at(sp_re_compile("a$", 0), "ba", 1)), "1-2 1:a last=0");
	SP_EXPECT_INT(sp_match_lastindex(sp_re_search_p("((a)|b)+", 0, "ab")), 1);

	SP_EXPECT_STR(sp_re_sub_fn_p("\\d+", 0, twice, &calls, "a1b22c", 1), "a2b22c");
	SP_EXPECT_STR(sp_re_sub_fn_p("\\d+", 0, twice, &calls, "a1b22c", 0), "a2b44c");
	SP_EXPECT_INT(calls, 3);

	SP_EXPECT(!sp_re_sub_p("(a)", 0, "\\g<zz>", "a", 0) && sp_err_is(&IndexError));
	SP_EXPECT_STR(sp_err_msg(), "unknown group name 'zz'");
	sp_err_clear();
	SP_EXPECT(!sp_re_sub_p("(a)", 0, "\\3", "a", 0) && sp_err_is(&ReError));
	SP_EXPECT_STR(sp_err_msg(), "invalid group reference 3 at position 1");
	sp_err_clear();
	SP_EXPECT(!sp_re_findall_p("(a)(b)", 0, "ab") && sp_err_is(&ValueError));
	sp_err_clear();

	SP_EXPECT_INT(sp_re_flags(sp_re_compile("(?i)a", 0)), 34);
	SP_EXPECT_INT(sp_re_flags(sp_re_compile("x", SP_RE_A | SP_RE_M)), 264);
	SP_EXPECT(!sp_re_compile("\xC3\xA9\xC3\xA9(", 0));
	SP_EXPECT_STR(sp_err_msg(), "missing ), unterminated subpattern at position 2");
	sp_err_clear();

	SP_EXPECT_STR(mrepr(sp_re_search_p("^$", 0, NULL)), "0-0 0: last=0");
	SP_EXPECT_STR(sp_re_sub_p("x", 0, "y", NULL, 0), "");
	SP_EXPECT_STR(enc(sp_re_split_p(",", 0, NULL, 0)), "0:");
	SP_EXPECT(!sp_match_group(NULL, 0) && sp_match_start(NULL, 0) == -1);
	SP_EXPECT_INT(sp_re_finditer_p("a|", 0, "baa")->len, 4);
	SP_EXPECT_STR(mrepr(sp_re_search_p("b+", 0, "a\xFF" "bb")), "2-4 2:bb last=0");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_search);
	SP_RUN(test_match);
	SP_RUN(test_findall);
	SP_RUN(test_sub);
	SP_RUN(test_split);
	SP_RUN(test_escape);
	SP_RUN(test_errors);
	SP_RUN(test_objects);

	return sp_test_report();
}
