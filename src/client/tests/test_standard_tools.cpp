/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the model-facing standard tools: the expected values are those of
 * the reference implementation on the same inputs.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/standard/standard_tools.h>

/**
 * @brief Writes a value as sorted JSON, the form the expected values are kept in.
 *
 * @param v  Value.
 * @return The JSON text.
 */

static char *js(const sp_val *v)
{
	return sp_json_dumps_ex(v, SP_JSON_SORT_KEYS | SP_JSON_UNICODE, -1);
}

/**
 * @brief Renders a fetch whole, cut by the budget, and from an offset.
 */

static void test_render_fetch(void)
{
	sp_val *fetched = sp_json_loads(
		"{\"unit\": {\"text\": \"The quick brown fox jumps over the lazy dog. The quick "
		"brown fox jumps over the lazy dog. The quick brown fox jumps over the lazy dog. "
		"\", \"section\": \"4.2\", \"page\": 7, \"source_id\": \"u-1\"}, \"citation\": "
		"{\"standard_id\": \"STD\", \"revision\": \"A\", \"rendered\": \"STD A 4.2 p.7\"}, "
		"\"parent\": {\"source_id\": \"p-1\", \"text\": \"Parent   heading\\ntext\"}, "
		"\"neighbors\": [{\"source_id\": \"n-1\", \"text\": \"next unit\"}, "
		"{\"source_id\": \"n-2\", \"text\": \"x\"}]}");
	const char *fox = "The quick brown fox jumps over the lazy dog. ";
	const char *text;
	char *rendered;
	sp_val *shown, *long_fetch;

	rendered = standard_tools_render_fetch_for_model(fetched, 4000, 0);
	SP_EXPECT_STR(rendered, sp_fmt("STD A §4.2, p.7, source u-1\n\n%s%s%s\n\nCITATION: "
				       "STD A 4.2 p.7\n\nPARENT:\n- source p-1\n  Parent heading "
				       "text\n\nNEIGHBOURS in the same section:\n- source n-1\n  "
				       "next unit\n- source n-2\n  x", fox, fox, fox));
	shown = standard_tools_shown_fetch(fetched, rendered);
	SP_EXPECT_STR(js(spv_get(shown, "parent")),
		      "{\"source_id\": \"p-1\", \"text\": \"Parent heading text\"}");
	SP_EXPECT_INT(spv_len(spv_get(shown, "neighbors")), 2);
	SP_EXPECT_STR(js(spv_get(shown, "table_rows")), "[]");

	rendered = standard_tools_render_fetch_for_model(fetched, 120, 0);
	SP_EXPECT_STR(rendered, sp_fmt("STD A §4.2, p.7, source u-1\n\n%s%s%s\n\nCITATION: "
				       "STD A 4.2 p.7", fox, fox, fox));
	shown = standard_tools_shown_fetch(fetched, rendered);
	SP_EXPECT(spv_get(shown, "parent") == NULL);
	SP_EXPECT_STR(js(spv_get(shown, "neighbors")), "[]");

	rendered = standard_tools_render_fetch_for_model(fetched, 4000, 50);
	SP_EXPECT(sp_startswith(rendered, "STD A §4.2, p.7, source u-1 — continued "
				"from character 50 of 135\n\nuick brown fox"));
	shown = standard_tools_shown_fetch(fetched, rendered);
	SP_EXPECT_STR(spv_as_str(spv_get(spv_get(shown, "unit"), "text")),
		      sp_fmt("uick brown fox jumps over the lazy dog. %s", fox));

	long_fetch = sp_json_loads("{\"unit\": {\"section\": \"4.2\", \"page\": 7, \"source_id\": "
				   "\"u-1\"}, \"citation\": {\"standard_id\": \"STD\", "
				   "\"revision\": \"A\", \"rendered\": \"STD A 4.2 p.7\"}}");
	spv_set(spv_get(long_fetch, "unit"), "text", spv_str(sp_repeat("abcd ", 800)));
	rendered = standard_tools_render_fetch_for_model(long_fetch, 2000, 0);
	SP_EXPECT_INT(sp_cplen(rendered), 1998);
	SP_EXPECT(sp_endswith(rendered, "abc\n\n[INCOMPLETE: characters 0-1743 of 4000 of this "
			      "unit's text. The rest has NOT been shown and must not be guessed "
			      "at. To read it, call standard.fetch again with the same source_id "
			      "and text_offset=1743]\n\nCITATION: STD A 4.2 p.7"));
	text = spv_as_str(spv_get(spv_get(standard_tools_shown_fetch(long_fetch, rendered), "unit"),
				  "text"));
	SP_EXPECT_INT(sp_cplen(text), 1743);
}

/**
 * @brief The variable wins, empty means unset, and a misspelling is an error.
 */

static void test_configured_mode(void)
{
	sp_env_unset("SPEARKA_STANDARD_RETRIEVAL_MODE");
	SP_EXPECT_STR(standard_tools_configured_mode(NULL), "hybrid");
	SP_EXPECT_STR(standard_tools_configured_mode("vector"), "vector");
	sp_env_set("SPEARKA_STANDARD_RETRIEVAL_MODE", "Lexical ");
	SP_EXPECT_STR(standard_tools_configured_mode("vector"), "lexical");
	sp_env_set("SPEARKA_STANDARD_RETRIEVAL_MODE", "lexial");
	SP_EXPECT(standard_tools_configured_mode(NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "SPEARKA_STANDARD_RETRIEVAL_MODE='lexial' is not a retrieval "
		      "mode; expected one of lexical, vector, hybrid");
	sp_err_clear();
	sp_env_unset("SPEARKA_STANDARD_RETRIEVAL_MODE");
}

/**
 * @brief A refusal carries its reason, detail and recovery.
 */

static void test_refusal(void)
{
	standard_tool_refusal_raise("STALE", "gone", spv_dict_of("how", spv_str("x"), NULL));
	SP_EXPECT(sp_err_is(&StandardToolRefusal));
	SP_EXPECT_STR(sp_err_msg(), "gone");
	SP_EXPECT_STR(js(standard_tool_refusal_to_dict(sp_err_payload())),
		      "{\"detail\": \"gone\", \"error\": \"STALE\", "
		      "\"recovery\": {\"how\": \"x\"}}");
	sp_err_clear();
	SP_EXPECT(Set::has(standard_tools_standard_tool_names(), "standard.fetch"));
	SP_EXPECT_INT(standard_tools_standard_tool_specs()->len, 4);
}

/**
 * @brief Runs the checks.
 *
 * @param argc  Argument count.
 * @param argv  Arguments.
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_render_fetch);
	SP_RUN(test_configured_mode);
	SP_RUN(test_refusal);

	return sp_test_report();
}
