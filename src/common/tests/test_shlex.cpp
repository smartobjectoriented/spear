/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the shell-like lexer. The expected words are the reference
 * output, which the lexer must reproduce byte for byte.
 */

#include <common/sp_shlex.h>
#include <common/sp_test.h>

/**
 * @brief Checks that a split succeeded and gave exactly the expected words.
 */

#define EXPECT_WORDS(got, want)                                                     \
	do {                                                                        \
		Strv *words_got = (got);                                  \
		SP_EXPECT(!sp_err());                                               \
		SP_EXPECT(words_got && Strv::eq(words_got, (want)));              \
		if (words_got && !Strv::eq(words_got, (want)))                    \
			fprintf(stderr, "  got: %s\n", sp_join("|", words_got));    \
		sp_err_clear();                                                     \
	} while (0)

/**
 * @brief Checks that a split failed with ValueError and the expected message.
 */

#define EXPECT_ERROR(got, msg)                                                      \
	do {                                                                        \
		SP_EXPECT((got) == NULL);                                           \
		SP_EXPECT(sp_err_is(&ValueError));                                  \
		SP_EXPECT_STR(sp_err_msg(), (msg));                                 \
		sp_err_clear();                                                     \
	} while (0)

/**
 * @brief Every lexer entry point and the quoting functions on tricky inputs.
 */

static void test_shlex(void)
{
	/* Plain splitting. */

	EXPECT_WORDS(sp_shlex_split("a b c"), Strv::of("a", "b", "c", NULL));
	EXPECT_WORDS(sp_shlex_split("  leading and trailing  "),
	             Strv::of("leading", "and", "trailing", NULL));
	EXPECT_WORDS(sp_shlex_split(""), Strv::create());
	EXPECT_WORDS(sp_shlex_split("   "), Strv::create());
	EXPECT_WORDS(sp_shlex_split("a\tb\nc\rd"), Strv::of("a", "b", "c", "d", NULL));
	EXPECT_WORDS(sp_shlex_split("'single quoted' \"double quoted\""),
	             Strv::of("single quoted", "double quoted", NULL));
	EXPECT_WORDS(sp_shlex_split("\"it's\" a test"), Strv::of("it's", "a", "test", NULL));
	EXPECT_WORDS(sp_shlex_split("a\"b\"c"), Strv::of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("a'b'c"), Strv::of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("\"nested 'single' inside\""),
	             Strv::of("nested 'single' inside", NULL));
	EXPECT_WORDS(sp_shlex_split("'nested \"double\" inside'"),
	             Strv::of("nested \"double\" inside", NULL));
	EXPECT_WORDS(sp_shlex_split("esc\\ aped"), Strv::of("esc aped", NULL));
	EXPECT_WORDS(sp_shlex_split("back\\\\slash"), Strv::of("back\\slash", NULL));
	EXPECT_WORDS(sp_shlex_split("\"esc \\\" in dq\""), Strv::of("esc \" in dq", NULL));
	EXPECT_WORDS(sp_shlex_split("'no \\ esc'"), Strv::of("no \\ esc", NULL));
	EXPECT_WORDS(sp_shlex_split("\"\\$HOME \\` \\n\""), Strv::of("\\$HOME \\` \\n", NULL));
	EXPECT_WORDS(sp_shlex_split("''"), Strv::of("", NULL));
	EXPECT_WORDS(sp_shlex_split("\"\" x \"\""), Strv::of("", "x", "", NULL));
	EXPECT_WORDS(sp_shlex_split("a '' b"), Strv::of("a", "", "b", NULL));
	EXPECT_WORDS(sp_shlex_split("caf\xC3\xA9 \"na\xC3\xAFve r\xC3\xA9sum\xC3\xA9\" "
				    "\xE6\x97\xA5\xE6\x9C\xAC"),
	             Strv::of("caf\xC3\xA9", "na\xC3\xAFve r\xC3\xA9sum\xC3\xA9",
				"\xE6\x97\xA5\xE6\x9C\xAC", NULL));
	EXPECT_WORDS(sp_shlex_split("a#b c # d"), Strv::of("a#b", "c", "#", "d", NULL));
	EXPECT_WORDS(sp_shlex_split("\\x"), Strv::of("x", NULL));
	EXPECT_WORDS(sp_shlex_split("a\\\nb"), Strv::of("a\nb", NULL));
	EXPECT_WORDS(sp_shlex_split("x=\"a b\" y=c"), Strv::of("x=a b", "y=c", NULL));
	EXPECT_WORDS(sp_shlex_split("--opt='v w'"), Strv::of("--opt=v w", NULL));
	EXPECT_WORDS(sp_shlex_split("\"a\"'b'c"), Strv::of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("tab\\\tsep"), Strv::of("tab\tsep", NULL));
	EXPECT_WORDS(sp_shlex_split("semi;colon&amp|pipe"),
	             Strv::of("semi;colon&amp|pipe", NULL));

	/* Comments dropped. */

	EXPECT_WORDS(sp_shlex_split_comments("a b # comment"), Strv::of("a", "b", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("a#b c"), Strv::of("a", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("# all comment\nx y"), Strv::of("x", "y", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("\"#not\" '#no' # yes"),
	             Strv::of("#not", "#no", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("a \\# b"), Strv::of("a", "#", "b", NULL));

	/* Operator tokens. */

	EXPECT_WORDS(sp_shlex_tokens("a&&b", ";&|"), Strv::of("a", "&&", "b", NULL));
	EXPECT_WORDS(sp_shlex_tokens("ls | grep x; echo \"a;b\"", ";&|"),
	             Strv::of("ls", "|", "grep", "x", ";", "echo", "a;b", NULL));
	EXPECT_WORDS(sp_shlex_tokens("cmd > out 2>&1", ";&|()<>"),
	             Strv::of("cmd", ">", "out", "2", ">&", "1", NULL));
	EXPECT_WORDS(sp_shlex_tokens("echo $(date)", ";&|()<>"),
	             Strv::of("echo", "$", "(", "date", ")", NULL));
	EXPECT_WORDS(sp_shlex_tokens("x # c ; y", ";&|"), Strv::of("x", NULL));
	EXPECT_WORDS(sp_shlex_tokens("a'&'b|c", ";&|"), Strv::of("a&b", "|", "c", NULL));
	EXPECT_WORDS(sp_shlex_tokens("", ";&|"), Strv::create());
	EXPECT_WORDS(sp_shlex_tokens("true||echo hi", ";&|"),
	             Strv::of("true", "||", "echo", "hi", NULL));

	/* Unbalanced input. */

	EXPECT_ERROR(sp_shlex_split("\"unterminated"), "No closing quotation");
	EXPECT_ERROR(sp_shlex_split("it's"), "No closing quotation");
	EXPECT_ERROR(sp_shlex_split("trailing\\"), "No escaped character");
	EXPECT_ERROR(sp_shlex_split("'a' \"b"), "No closing quotation");
	EXPECT_ERROR(sp_shlex_split(NULL), "s argument must not be None");

	/* Quoting. */

	SP_EXPECT_STR(sp_shlex_quote(""), "''");
	SP_EXPECT_STR(sp_shlex_quote("simple"), "simple");
	SP_EXPECT_STR(sp_shlex_quote("with space"), "'with space'");
	SP_EXPECT_STR(sp_shlex_quote("it's"), "'it'\"'\"'s'");
	SP_EXPECT_STR(sp_shlex_quote("a\"b"), "'a\"b'");
	SP_EXPECT_STR(sp_shlex_quote("$HOME"), "'$HOME'");
	SP_EXPECT_STR(sp_shlex_quote("safe_@%+=:,./-chars"), "safe_@%+=:,./-chars");
	SP_EXPECT_STR(sp_shlex_quote("caf\xC3""\xA9"), "'caf\xC3""\xA9""'");
	SP_EXPECT_STR(sp_shlex_quote("*"), "'*'");
	SP_EXPECT_STR(sp_shlex_quote("new\nline"), "'new\nline'");
	SP_EXPECT_STR(sp_shlex_quote("''"), "''\"'\"''\"'\"''");
	SP_EXPECT_STR(sp_shlex_quote("tab\there"), "'tab\there'");
	SP_EXPECT_STR(sp_shlex_join(Strv::of("echo", "a b", "it's", "", "x", NULL)),
	              "echo 'a b' 'it'\"'\"'s' '' x");
	SP_EXPECT_STR(sp_shlex_join(sp_shlex_split("ls -l 'my file' \"a\\\"b\"")),
	              "ls -l 'my file' 'a\"b'");
}

/**
 * @brief Runs the checks.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_shlex);

	return sp_test_report();
}
