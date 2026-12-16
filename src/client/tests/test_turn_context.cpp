/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the scope header of a rules.d file. */

#include <client/cli/turn_context.h>
#include <common/sp_test.h>

/**
 * @brief Gives the scope of a rule file, joined by "|", or "None".
 *
 * @param content  The file's text.
 * @param body     Receives the body.
 * @return The scope.
 */

static char *scope_of(const char *content, char **body)
{
	Strv *scope = NULL;

	turn_context_rule_scope(content, &scope, body);

	return const_cast<char*>(scope ? sp_join("|", scope) : "None");
}

/**
 * @brief A file without a header is global, its whole text the body.
 */

static void test_no_header(void)
{
	char *body;

	SP_EXPECT_STR(scope_of("no front matter", &body), "global");
	SP_EXPECT_STR(body, "no front matter");
}

/**
 * @brief Corpus and path scopes keep their values; a global one is global.
 */

static void test_scopes(void)
{
	char *body;

	SP_EXPECT_STR(scope_of("---\nscope: corpus yocto, linux\n---\nbody here\n", &body),
		      "corpus|yocto|linux");
	SP_EXPECT_STR(body, "body here");
	SP_EXPECT_STR(scope_of("---\ntitle: \xC3\xA9\nscope: path /opt/x\n---\n\nb\xC3\xA9\n",
			       &body),
		      "path|/opt/x");
	SP_EXPECT_STR(body, "b\xC3\xA9");
	SP_EXPECT_STR(scope_of("---\nscope: global\n---\nG", &body), "global");
	SP_EXPECT_STR(body, "G");
	SP_EXPECT_STR(scope_of("---\r\nscope: global\r\n---\r\nW", &body), "global");
	SP_EXPECT_STR(body, "W");
}

/**
 * @brief A header that names nothing matchable gives no scope.
 */

static void test_unmatchable(void)
{
	char *body;

	SP_EXPECT_STR(scope_of("---\nscope: yocto, linux\n---\nbody here\n", &body), "None");
	SP_EXPECT_STR(body, "body here");
	SP_EXPECT_STR(scope_of("---\ntitle: x\n---\nbody", &body), "None");
	SP_EXPECT_STR(scope_of("---\nscope: corpus\n---\nX", &body), "None");
	SP_EXPECT_STR(body, "X");
	SP_EXPECT_STR(scope_of("---\nscope:  \n---\nB", &body), "None");
	SP_EXPECT_STR(body, "B");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_no_header);
	SP_RUN(test_scopes);
	SP_RUN(test_unmatchable);

	return sp_test_report();
}
