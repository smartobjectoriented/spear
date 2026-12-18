/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of cli/tool_handlers: how a handler's text is classified, the effect
 * metadata of a mutation, and the programs that read content. Expected
 * values are the reference output for the same inputs.
 */

#include <common/sp_test.h>

#include <client/cli/tool_handlers.h>
#include <client/harness/safeguards/mutation_boundary.h>

/**
 * @brief Checks one text classified without a stated status.
 *
 * @param text       The handler's text.
 * @param status     The expected status value.
 * @param exit_code  The expected exit code, -1 for none.
 * @param mutation   Whether the mutation and the path survive.
 * @param summary    The expected error summary, NULL for none.
 */

static void check_classified(const char *text, const char *status, int64_t exit_code,
			     bool mutation, const char *summary)
{
	struct tool_handlers_classified_opts opts = { 0 };
	ToolHandlerResult *result;

	opts.mutation = true;
	opts.affected_paths = Strv::of("a", NULL);
	result = tool_handlers_classified_handler_result(text, &opts);
	SP_EXPECT_STR(tool_result_status_str(result->status), status);

	if (exit_code < 0)
		SP_EXPECT(result->exit_code == NULL);
	else
		SP_EXPECT_INT(spv_as_int(result->exit_code, -99), exit_code);

	SP_EXPECT(result->mutation == mutation);
	SP_EXPECT_INT(result->affected_paths->len, mutation ? 1 : 0);

	if (summary) {
		SP_EXPECT_STR(result->error_category, status);
		SP_EXPECT_STR(result->error_summary, summary);
	} else {
		SP_EXPECT(result->error_category == NULL && result->error_summary == NULL);
	}
}

/**
 * @brief The status and exit code are read from the text's own markers.
 */

static void test_classified_from_text(void)
{
	check_classified("ok", "ok", -1, true, NULL);
	check_classified("ERROR: boom\nmore", "failed", -1, false, "ERROR: boom");
	check_classified("ERROR: timed out", "timeout", -1, false, "ERROR: timed out");
	check_classified("x (exit 2)", "failed", 2, false, "x (exit 2)");
	check_classified("(ALREADY EXECUTED x", "cached", -1, true, NULL);
	check_classified("CANCELLED", "cancelled", -1, false, "CANCELLED");
	check_classified("fine (exit 0)", "ok", 0, true, NULL);
	check_classified("ERROR (exit 3)", "failed", 3, false, "ERROR (exit 3)");
}

/**
 * @brief A stated status stands, with its exit code.
 */

static void test_classified_stated(void)
{
	struct tool_handlers_classified_opts opts = { 0 };
	ToolHandlerResult *result;

	opts.has_status = true;
	opts.status = TOOL_RESULT_STATUS_DENIED;
	opts.exit_code = spv_int(5);
	result = tool_handlers_classified_handler_result("{}", &opts);
	SP_EXPECT_STR(tool_result_status_str(result->status), "denied");
	SP_EXPECT_INT(spv_as_int(result->exit_code, 0), 5);
	SP_EXPECT_STR(result->error_category, "denied");
	SP_EXPECT_STR(result->error_summary, "{}");
}

/**
 * @brief The effect metadata keeps its key order and cuts the detail.
 */

static void test_effect_metadata(void)
{
	MutationOutcome outcome = { MUTATION_EFFECT_CHANGED, "/w/f", true,
					    sp_repeat("d", 300), false };
	sp_val *meta = tool_handlers_effect_metadata(&outcome);

	SP_EXPECT_STR(spv_get_str(meta, "mutation_effect"), "changed");
	SP_EXPECT_INT(sp_cplen(spv_get_str(meta, "mutation_detail")), 240);
	SP_EXPECT_STR(sp_join(",", spv_keys(meta)),
		      "mutation_effect,mutation_path,mutation_observed,mutation_recovery_failed,"
		      "mutation_detail");
}

/**
 * @brief The programs that put content in front of the model.
 */

static void test_content_reading_bins(void)
{
	SP_EXPECT_STR(sp_join(",", (Set::items(tool_handlers_content_reading_bins()))->sorted()),
		      "awk,cat,diff,egrep,fgrep,grep,head,less,more,nl,rg,sed,strings,tail");
}

/**
 * @brief An HTTP error page is noted from the header, never from page content.
 */

static void test_browser_error_note(void)
{
	const char *note = tool_handlers_browser_error_note(
		"### Page\n- Page Title: Not Found\n- HTTP status: 404\n### Snapshot\nstale");

	SP_EXPECT(sp_contains(note, "HTTP 404"));
	SP_EXPECT(sp_contains(note, "browser_navigate_back"));
	SP_EXPECT(sp_contains(tool_handlers_browser_error_note(
				      "### Page\n- HTTP status: 503 Service Unavailable"),
			      "HTTP 503"));
	SP_EXPECT_STR(tool_handlers_browser_error_note("### Page\n- HTTP status: 204"), "");
	SP_EXPECT_STR(tool_handlers_browser_error_note("### Page\n- Page Title: Home"), "");
	SP_EXPECT_STR(tool_handlers_browser_error_note(
			      "### Page\n### Snapshot\n- HTTP status: 404"), "");
	SP_EXPECT_STR(tool_handlers_browser_error_note(NULL), "");
}

/**
 * @brief A turn that must change nothing may open pages, not act on them.
 */

static void test_browser_allowed_read_only(void)
{
	sp_val *none = spv_dict();
	sp_val *open = spv_dict_of("action", spv_str("open"), NULL);

	SP_EXPECT(tool_handlers_browser_allowed_read_only("browser_navigate", none));
	SP_EXPECT(tool_handlers_browser_allowed_read_only("browser_navigate_back", none));
	SP_EXPECT(tool_handlers_browser_allowed_read_only("browser_snapshot", none));
	SP_EXPECT(tool_handlers_browser_allowed_read_only("browser_chrome_tabs", none));
	SP_EXPECT(!tool_handlers_browser_allowed_read_only("browser_chrome_tabs", open));
	SP_EXPECT(!tool_handlers_browser_allowed_read_only("browser_click", none));
	SP_EXPECT(!tool_handlers_browser_allowed_read_only("browser_type", none));
	SP_EXPECT(!tool_handlers_browser_allowed_read_only("browser_clear_data", none));
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_classified_from_text);
	SP_RUN(test_classified_stated);
	SP_RUN(test_effect_metadata);
	SP_RUN(test_content_reading_bins);
	SP_RUN(test_browser_error_note);
	SP_RUN(test_browser_allowed_read_only);

	return sp_test_report();
}
