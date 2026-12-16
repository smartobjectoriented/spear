/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The expected values are what the reference interpreter prints for the same input. */

#include <common/sp_test.h>

#include <common/sp_text.h>

#define F "Look, goof-ball -- use the -b option! The quick brown fox jumps over the lazy dog."

/**
 * @brief Predicate that selects every line.
 *
 * @param ctx   Unused.
 * @param line  Line.
 * @return Always true.
 */

static bool every_line(void *ctx, const char *line)
{
	return true;
}

/**
 * @brief Wrapping and filling under each option.
 */

static void test_fill(void)
{
	const struct sp_text_wrap_opts d = SP_TEXT_WRAP_DEFAULTS;
	struct sp_text_wrap_opts o = d;
	Strv *lines;

	o.width = 12;
	SP_EXPECT_STR(sp_text_fill(F, &o),
		      "Look, goof-\nball -- use\nthe -b\noption! The\nquick brown\nfox jumps\nover "
		      "the\nlazy dog.");
	o.break_on_hyphens = false;
	SP_EXPECT_STR(sp_text_fill(F, &o),
		      "Look,\ngoof-ball --\nuse the -b\noption! The\nquick brown\nfox jumps\nover t"
		      "he\nlazy dog.");
	o = d;
	o.width = 6;
	o.break_long_words = false;
	SP_EXPECT_STR(sp_text_fill("supercalifragilistic is long-winded", &o),
		      "supercalifragilistic\nis\nlong-\nwinded");
	o = d;
	o.width = 7;
	SP_EXPECT_STR(sp_text_fill("supercalifragilistic is long-winded", &o),
		      "superca\nlifragi\nlistic\nis\nlong-\nwinded");
	SP_EXPECT_STR(sp_text_fill("a-very-long-hyphenated-word here", &o),
		      "a-very-\nlong-hy\nphenate\nd-word\nhere");
	o = d;
	o.width = 20;
	o.initial_indent = "* ";
	o.subsequent_indent = "    ";
	SP_EXPECT_STR(sp_text_fill(F, &o),
		      "* Look, goof-ball --\n    use the -b\n    option! The\n    quick brown fox\n"
		      "    jumps over the\n    lazy dog.");
	o.max_lines = 2;
	SP_EXPECT_STR(sp_text_fill(F, &o), "* Look, goof-ball --\n    use the -b [...]");
	o.placeholder = "...";
	SP_EXPECT_STR(sp_text_fill(F, &o), "* Look, goof-ball --\n    use the -b...");
	o = d;
	o.width = 30;
	o.fix_sentence_endings = true;
	SP_EXPECT_STR(sp_text_fill("It ends here. Then\nmore? Yes!\tok \"done.\" Mr. Smith", &o),
		      "It ends here.  Then more?\nYes!      ok \"done.\"  Mr.\nSmith");
	o = d;
	o.width = 15;
	o.drop_whitespace = false;
	o.replace_whitespace = false;
	o.expand_tabs = false;
	SP_EXPECT_STR(sp_text_fill("  two  spaces\there  and\nthere  ", &o),
		      "  two  spaces\t\nhere  and\nthere\n  ");
	o = d;
	o.width = 10;
	o.tabsize = 4;
	SP_EXPECT_STR(sp_text_fill("a\tb\tc\td\te", &o), "a   b   c\nd   e");
	o = d;
	o.width = 10;
	SP_EXPECT_STR(sp_text_fill("naïve café 中文字中文字中文字 x--y em--dash", &o),
		      "na\303\257ve caf\303\251\n\344\270\255\346\226\207\345\255\227\344\270\255"
		      "\346\226\207\345\255\227\344\270\255\346\226\207\345\255\227\nx--y em--\ndas"
		      "h");
	SP_EXPECT_STR(sp_text_fill("", &o), "");
	SP_EXPECT_STR(sp_text_fill("   ", &o), "");
	lines = sp_text_wrap_width("one two three four five six", 9);
	SP_EXPECT_INT(lines->len, 4);
	SP_EXPECT_STR(lines->items[0], "one two");
	SP_EXPECT_STR(lines->items[1], "three");
	SP_EXPECT_STR(lines->items[2], "four five");
	SP_EXPECT_STR(lines->items[3], "six");
}

/**
 * @brief The errors the wrapper raises.
 */

static void test_errors(void)
{
	struct sp_text_wrap_opts o = SP_TEXT_WRAP_DEFAULTS;

	o.width = 0;
	SP_EXPECT(sp_text_wrap("x", &o) == NULL && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "invalid width 0 (must be > 0)");
	sp_err_clear();
	o.width = 5;
	o.max_lines = 1;
	o.placeholder = " [......]";
	SP_EXPECT(sp_text_wrap("x", &o) == NULL && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "placeholder too large for max width");
	sp_err_clear();
	SP_EXPECT(sp_text_shorten("abc", 3, NULL) == NULL && sp_err_is(&ValueError));
	sp_err_clear();
}

/**
 * @brief Shortening, dedenting, indenting and tab expansion.
 */

static void test_misc(void)
{
	struct sp_text_wrap_opts o = SP_TEXT_WRAP_DEFAULTS;

	SP_EXPECT_STR(sp_text_shorten("Hello  world!", 12, NULL), "Hello world!");
	SP_EXPECT_STR(sp_text_shorten("Hello  world!", 11, NULL), "Hello [...]");
	SP_EXPECT_STR(sp_text_shorten("  The quick\tbrown\n fox jumps  ", 15, NULL),
		      "The quick [...]");
	SP_EXPECT_STR(sp_text_shorten("abcdefghijklmnop", 10, NULL), "[...]");
	SP_EXPECT_STR(sp_text_shorten("a b", 6, NULL), "a b");
	SP_EXPECT_STR(sp_text_shorten("\344\270\255\346\226\207 \345\255\227\347\254"
			"\246 \345\276\210\351\225\277 \347\232\204\345"
			"\217\245\345\255\220", 9, NULL),
		      "\344\270\255\346\226\207 [...]");
	o.placeholder = " (more)";
	SP_EXPECT_STR(sp_text_shorten("Look, goof-ball -- use the -b option! The quick "
			"brown fox jumps over the lazy dog.", 20, &o),
		      "Look, goof- (more)");
	SP_EXPECT_STR(sp_text_dedent("    a\n      b\n    c\n"), "a\n  b\nc\n");
	SP_EXPECT_STR(sp_text_dedent("\tx\n\t\ty\n"), "x\n\ty\n");
	SP_EXPECT_STR(sp_text_dedent("  a\n\tb\n"), "  a\n\tb\n");
	SP_EXPECT_STR(sp_text_dedent("  \n    x\n  \t\n    y"), "\nx\n\ny");
	SP_EXPECT_STR(sp_text_dedent("no indent\n  here"), "no indent\n  here");
	SP_EXPECT_STR(sp_text_dedent("  a\r\n  b\r\n"), "a\r\nb\r\n");
	SP_EXPECT_STR(sp_text_dedent(""), "");
	SP_EXPECT_STR(sp_text_indent("a\n\nb\n  \nc", "> ", NULL, NULL), "> a\n\n> b\n  \n> c");
	SP_EXPECT_STR(sp_text_indent("x\r\ny\rz\n", "> ", NULL, NULL), "> x\r\n> y\r> z\n");
	SP_EXPECT_STR(sp_text_indent("", "> ", NULL, NULL), "");
	SP_EXPECT_STR(sp_text_indent("line\342\200\250next", "> ", NULL, NULL),
		      "> line\342\200\250> next");
	SP_EXPECT_STR(sp_text_indent("a\n\nb\n", "+", every_line, NULL), "+a\n+\n+b\n");
	SP_EXPECT_STR(sp_text_expandtabs("a\tbc\td\n\tx\r\ty", 8),
		      "a       bc      d\n        x\r        y");
	SP_EXPECT_STR(sp_text_expandtabs("ab\tc", 4), "ab  c");
	SP_EXPECT_STR(sp_text_expandtabs("a\tb", 0), "ab");
	SP_EXPECT_STR(sp_text_expandtabs("\303\251\tx", 3), "\303\251  x");
}

/**
 * @brief HTML escaping and character references.
 */

static void test_html(void)
{
	SP_EXPECT_STR(sp_html_escape("<a href=\"x\">Tom & Jerry's</a>", true),
		      "&lt;a href=&quot;x&quot;&gt;Tom &amp; Jerry&#x27;s&lt;/a&gt;");
	SP_EXPECT_STR(sp_html_escape("<a href=\"x\">Tom & Jerry's</a>", false),
		      "&lt;a href=\"x\"&gt;Tom &amp; Jerry's&lt;/a&gt;");
	SP_EXPECT_STR(sp_html_unescape("&lt;p&gt; &amp;amp; &quot;q&quot; &#39;s&#x27;"),
		      "<p> &amp; \"q\" 's'");
	SP_EXPECT_STR(sp_html_unescape("&copy &copy; &notit; &notin; &ampxyz &AMP"),
		      "\302\251 \302\251 \302\254it; \342\210\211 &xyz &");
	SP_EXPECT_STR(sp_html_unescape("&#0; &#13; &#128; &#x9F; &#150 &#xD800; &#111411"
			"2; &#99999999999999999999;"),
		      "\357\277\275 \r \342\202\254 \305\270 \342\200\223 \357\277\275 \357\277\275"
		      " \357\277\275");
	SP_EXPECT_STR(sp_html_unescape("&#11; &#xFFFE; &#x1F600; &#65abc &#x41x"),
		      "  \360\237\230\200 Aabc Ax");
	SP_EXPECT_STR(sp_html_unescape("&; & &# &#x; &unknown; &zwnj;&zwj; &NotNestedGre"
			"aterGreater;"),
		      "&; & &# &#x; &unknown; \342\200\214\342\200\215 \342\252\242\314\270");
	SP_EXPECT_STR(sp_html_unescape("&aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa;"),
		      "&aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa;");
	SP_EXPECT_STR(sp_html_unescape("&acE; &fjlig; &ThickSpace;"),
		      "\342\210\276\314\263 fj \342\201\237\342\200\212");
	SP_EXPECT_STR(sp_html_unescape("no refs at all"), "no refs at all");
	SP_EXPECT_STR(sp_html_unescape("&amp"), "&");
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_fill);
	SP_RUN(test_errors);
	SP_RUN(test_misc);
	SP_RUN(test_html);

	return sp_test_report();
}
