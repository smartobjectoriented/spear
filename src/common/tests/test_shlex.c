/* SPDX-License-Identifier: Apache-2.0 */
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
		struct sp_strv *words_got = (got);                                  \
		SP_EXPECT(!sp_err());                                               \
		SP_EXPECT(words_got && sp_strv_eq(words_got, (want)));              \
		if (words_got && !sp_strv_eq(words_got, (want)))                    \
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

	EXPECT_WORDS(sp_shlex_split("a b c"), sp_strv_of("a", "b", "c", NULL));
	EXPECT_WORDS(sp_shlex_split("  leading and trailing  "),
	             sp_strv_of("leading", "and", "trailing", NULL));
	EXPECT_WORDS(sp_shlex_split(""), sp_strv_new());
	EXPECT_WORDS(sp_shlex_split("   "), sp_strv_new());
	EXPECT_WORDS(sp_shlex_split("a\tb\nc\rd"), sp_strv_of("a", "b", "c", "d", NULL));
	EXPECT_WORDS(sp_shlex_split("'single quoted' \"double quoted\""),
	             sp_strv_of("single quoted", "double quoted", NULL));
	EXPECT_WORDS(sp_shlex_split("\"it's\" a test"), sp_strv_of("it's", "a", "test", NULL));
	EXPECT_WORDS(sp_shlex_split("a\"b\"c"), sp_strv_of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("a'b'c"), sp_strv_of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("\"nested 'single' inside\""),
	             sp_strv_of("nested 'single' inside", NULL));
	EXPECT_WORDS(sp_shlex_split("'nested \"double\" inside'"),
	             sp_strv_of("nested \"double\" inside", NULL));
	EXPECT_WORDS(sp_shlex_split("esc\\ aped"), sp_strv_of("esc aped", NULL));
	EXPECT_WORDS(sp_shlex_split("back\\\\slash"), sp_strv_of("back\\slash", NULL));
	EXPECT_WORDS(sp_shlex_split("\"esc \\\" in dq\""), sp_strv_of("esc \" in dq", NULL));
	EXPECT_WORDS(sp_shlex_split("'no \\ esc'"), sp_strv_of("no \\ esc", NULL));
	EXPECT_WORDS(sp_shlex_split("\"\\$HOME \\` \\n\""), sp_strv_of("\\$HOME \\` \\n", NULL));
	EXPECT_WORDS(sp_shlex_split("''"), sp_strv_of("", NULL));
	EXPECT_WORDS(sp_shlex_split("\"\" x \"\""), sp_strv_of("", "x", "", NULL));
	EXPECT_WORDS(sp_shlex_split("a '' b"), sp_strv_of("a", "", "b", NULL));
	EXPECT_WORDS(sp_shlex_split("caf\xC3\xA9 \"na\xC3\xAFve r\xC3\xA9sum\xC3\xA9\" "
				    "\xE6\x97\xA5\xE6\x9C\xAC"),
	             sp_strv_of("caf\xC3\xA9", "na\xC3\xAFve r\xC3\xA9sum\xC3\xA9",
				"\xE6\x97\xA5\xE6\x9C\xAC", NULL));
	EXPECT_WORDS(sp_shlex_split("a#b c # d"), sp_strv_of("a#b", "c", "#", "d", NULL));
	EXPECT_WORDS(sp_shlex_split("\\x"), sp_strv_of("x", NULL));
	EXPECT_WORDS(sp_shlex_split("a\\\nb"), sp_strv_of("a\nb", NULL));
	EXPECT_WORDS(sp_shlex_split("x=\"a b\" y=c"), sp_strv_of("x=a b", "y=c", NULL));
	EXPECT_WORDS(sp_shlex_split("--opt='v w'"), sp_strv_of("--opt=v w", NULL));
	EXPECT_WORDS(sp_shlex_split("\"a\"'b'c"), sp_strv_of("abc", NULL));
	EXPECT_WORDS(sp_shlex_split("tab\\\tsep"), sp_strv_of("tab\tsep", NULL));
	EXPECT_WORDS(sp_shlex_split("semi;colon&amp|pipe"),
	             sp_strv_of("semi;colon&amp|pipe", NULL));

	/* Comments dropped. */

	EXPECT_WORDS(sp_shlex_split_comments("a b # comment"), sp_strv_of("a", "b", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("a#b c"), sp_strv_of("a", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("# all comment\nx y"), sp_strv_of("x", "y", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("\"#not\" '#no' # yes"),
	             sp_strv_of("#not", "#no", NULL));
	EXPECT_WORDS(sp_shlex_split_comments("a \\# b"), sp_strv_of("a", "#", "b", NULL));

	/* Operator tokens. */

	EXPECT_WORDS(sp_shlex_tokens("a&&b", ";&|"), sp_strv_of("a", "&&", "b", NULL));
	EXPECT_WORDS(sp_shlex_tokens("ls | grep x; echo \"a;b\"", ";&|"),
	             sp_strv_of("ls", "|", "grep", "x", ";", "echo", "a;b", NULL));
	EXPECT_WORDS(sp_shlex_tokens("cmd > out 2>&1", ";&|()<>"),
	             sp_strv_of("cmd", ">", "out", "2", ">&", "1", NULL));
	EXPECT_WORDS(sp_shlex_tokens("echo $(date)", ";&|()<>"),
	             sp_strv_of("echo", "$", "(", "date", ")", NULL));
	EXPECT_WORDS(sp_shlex_tokens("x # c ; y", ";&|"), sp_strv_of("x", NULL));
	EXPECT_WORDS(sp_shlex_tokens("a'&'b|c", ";&|"), sp_strv_of("a&b", "|", "c", NULL));
	EXPECT_WORDS(sp_shlex_tokens("", ";&|"), sp_strv_new());
	EXPECT_WORDS(sp_shlex_tokens("true||echo hi", ";&|"),
	             sp_strv_of("true", "||", "echo", "hi", NULL));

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
	SP_EXPECT_STR(sp_shlex_join(sp_strv_of("echo", "a b", "it's", "", "x", NULL)),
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
