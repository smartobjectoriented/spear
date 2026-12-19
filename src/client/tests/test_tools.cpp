/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of the coding tools' pure shaping: error caps, terminal answers, session parsing. */

#include <client/agent/host.h>
#include <client/agent/tools.h>
#include <common/sp_test.h>

/**
 * @brief An error body is cut at 2048 code points, and only an oversized
 *        "error" field of a JSON result is rewritten.
 */

static void test_error_caps(void)
{
	char *big = sp_repeat("é", 2050);
	const char *cut = tools_bound_error_text(big);
	char *json = sp_fmt("{\"error\": \"%s\", \"x\": 1}", sp_repeat("é", 2100));
	const char *bounded = tools_bound_json_error_result(json);

	SP_EXPECT_INT(sp_cplen(cut), 2048 + sp_cplen(TOOLS_TOOL_ERROR_TRUNCATION_MARKER));
	SP_EXPECT(sp_endswith(cut, "é… [truncated]"));
	SP_EXPECT_INT(sp_cplen(bounded), 2082);
	SP_EXPECT(sp_endswith(bounded, "é… [truncated]\", \"x\": 1}"));
	SP_EXPECT(tools_bound_json_error_result("{\"ok\": 1}") != NULL);
	SP_EXPECT_STR(tools_tool_error("bad ü", NULL), "{\"error\": \"bad ü\"}");
}

/**
 * @brief The timeout argument converts as int() does, capped at the maximum.
 */

static void test_terminal_timeout(void)
{
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(NULL), 0), 180);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_str("")), 0), 180);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_str("7")), 0), 7);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_str("x")), 0), 180);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_int(-3)), 0), 1);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_float(600.9)), 0), 600);
	SP_EXPECT_INT(spv_as_int(tools_terminal_timeout(spv_bool(true)), 0), 1);
	SP_EXPECT(tools_terminal_timeout(spv_int(700)) == NULL);
}

/**
 * @brief Workdir allowlist and the quoting of the cd target.
 */

static void test_workdir(void)
{
	SP_EXPECT(tools_workdir_refusal("a/b c") == NULL);
	SP_EXPECT_STR(tools_workdir_refusal("a;b"),
		      "Blocked: workdir contains disallowed character ';'. Use a simple filesystem "
		      "path without shell metacharacters.");
	SP_EXPECT(sp_startswith(tools_workdir_refusal("é\n"),
				"Blocked: workdir contains disallowed character '\\n'."));
	SP_EXPECT_STR(tools_quote_cwd_for_cd("~"), "~");
	SP_EXPECT_STR(tools_quote_cwd_for_cd("~/"), "$HOME");
	SP_EXPECT_STR(tools_quote_cwd_for_cd("~/a b"), "$HOME/'a b'");
	SP_EXPECT_STR(tools_quote_cwd_for_cd("x'y"), "'x'\"'\"'y'");
}

/**
 * @brief The state header is read back, bash's own variables dropped, and a
 *        cut output gets its notice.
 */

static void test_parse_session(void)
{
	const char *out = TOOLS_MARK "\nexit 0\nsize 70000\ncwd /tmp/x \n"
			  "declare -x FOO=\"1\"\ndeclare -x PWD=\"/\"\ndeclare -- BAR=2\n"
			  TOOLS_MARK "\nhéad" TOOLS_MARK "tail";
	struct tools_parse_session_result *r = tools_parse_session(out);

	SP_EXPECT(r != NULL);
	if (!r)
		return;
	SP_EXPECT_INT(r->code, 0);
	SP_EXPECT_INT(r->size, 70000);
	SP_EXPECT_STR(r->cwd, "/tmp/x");
	SP_EXPECT_STR(r->exports, "declare -x FOO=\"1\"");
	SP_EXPECT_STR(r->output, "héad\n\n... [OUTPUT TRUNCATED - 69,992 chars omitted out of "
				 "70,000 total] ...\n\ntail");
	SP_EXPECT(tools_parse_session("nope") == NULL);
}

/**
 * @brief Terminal answers for an interpreted exit code, a timeout, a moved
 *        session, a failed boundary and a refusal.
 */

static void test_terminal_answers(void)
{
	sp_val *session = spv_dict_of("cwd", NULL, "env", spv_str(""), "last", NULL, NULL);
	CommandOutcome *o;
	int64_t code;
	bool timed_out;

	SP_EXPECT_STR(tools_terminal_result("grep x f", "\x1b[31mred\x1b[0m\n", spv_int(1), NULL,
					    NULL),
		      "{\"output\": \"red\", \"exit_code\": 1, \"error\": null, "
		      "\"exit_code_meaning\": \"No matches found (not an error)\"}");
	SP_EXPECT_STR(tools_terminal_result("ls", "", spv_int(0), NULL, "/tmp"),
		      "{\"output\": \"\", \"exit_code\": 0, \"error\": null, \"cwd\": \"/tmp\"}");

	o = CommandOutcome::create("ok", TOOLS_MARK "\nexit 137\nsize 3\ncwd /tmp\n" TOOLS_MARK
				"\nabc", NULL, NULL);
	SP_EXPECT_STR(tools_terminal_from_outcome("sleep 9", o, session, "/root", 5, NULL, &code,
						  &timed_out),
		      "{\"output\": \"abc\\n[Command timed out after 5s]\", \"exit_code\": 124, "
		      "\"error\": null, \"hint\": \"Exit 124: the command hit its timeout. Raise "
		      "timeout= (foreground max 600s) or start it detached: setsid -f "
		      "<command> > <log> 2>&1, then read the log.\"}");
	SP_EXPECT_INT(code, 124);
	SP_EXPECT(timed_out);
	SP_EXPECT(spv_get(session, "last") == NULL);

	o = CommandOutcome::create("ok", TOOLS_MARK "\nexit 0\nsize 0\ncwd /tmp\ndeclare -x A=\"b\"\n"
				TOOLS_MARK "\n", NULL, NULL);
	SP_EXPECT_STR(tools_terminal_from_outcome("cd /tmp", o, session, "/", 5, NULL, &code,
						  &timed_out),
		      "{\"output\": \"\", \"exit_code\": 0, \"error\": null, \"cwd\": \"/tmp\"}");
	SP_EXPECT_STR(spv_get_str(session, "cwd"), "/tmp");
	SP_EXPECT_STR(spv_get_str(session, "env"), "declare -x A=\"b\"");

	o = CommandOutcome::create("error", "boom\n", NULL, "");
	SP_EXPECT_STR(tools_terminal_from_outcome("x", o, spv_dict(), "/", 5, NULL, &code,
						  &timed_out),
		      "{\"output\": \"boom\", \"exit_code\": -1, \"error\": \"Command execution "
		      "failed: no result\"}");
	o = CommandOutcome::create("denied", "", NULL, "");
	SP_EXPECT_STR(tools_terminal_from_outcome("x", o, spv_dict(), "/", 5, NULL, &code,
						  &timed_out),
		      "{\"output\": \"\", \"exit_code\": -1, \"error\": \"refused\", "
		      "\"status\": \"blocked\"}");
	SP_EXPECT_STR(tools_terminal_blocked("no"),
		      "{\"output\": \"\", \"exit_code\": -1, \"error\": \"no\", "
		      "\"status\": \"blocked\"}");
}

/**
 * @brief The diff labels prefix the path as given.
 */

static void test_unified_diff(void)
{
	SP_EXPECT_STR(tools_unified_diff("a\nb\n", "a\nc\n", "/f"),
		      "--- a//f\n+++ b//f\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n");
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_error_caps);
	SP_RUN(test_terminal_timeout);
	SP_RUN(test_workdir);
	SP_RUN(test_parse_session);
	SP_RUN(test_terminal_answers);
	SP_RUN(test_unified_diff);

	return sp_test_report();
}
