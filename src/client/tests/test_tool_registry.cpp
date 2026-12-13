/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of tool declarations, the native tool set and the family selection. */

#include <client/harness/tool_registry.h>
#include <client/harness/tool_selection.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>

/**
 * @brief Runs nothing; registration only needs a handler to exist.
 *
 * @param ctx        Unused.
 * @param context    Unused.
 * @param arguments  Unused.
 * @return NULL.
 */

static struct tool_handler_result *no_handler(void *ctx, struct tool_execution_context *context,
					      const sp_val *arguments)
{
	return NULL;
}

/**
 * @brief A spec is refused where the router could not rely on it.
 */

static void test_spec_checks(void)
{
	sp_val *object = spv_dict_of("type", spv_str("object"), NULL);

	SP_EXPECT(!tool_spec_new("x", "d", object, TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_READ_ONLY,
				 NULL, sp_strv_of("asks", NULL), NULL));
	SP_EXPECT_STR(sp_err_msg(), "unknown execution mode(s) ('asks',) for tool 'x': choose from "
				    "('ask', 'auto', 'safe')");
	sp_err_clear();
	SP_EXPECT(!tool_spec_new("x", "d",
				 spv_dict_of("type", spv_str("object"), "properties",
					     spv_dict_of("a", spv_dict_of("type", spv_str("null"),
									  NULL),
							 NULL),
					     NULL),
				 TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_READ_ONLY, NULL, NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "unsupported schema type for a");
	sp_err_clear();
	SP_EXPECT(!tool_spec_new("x", "d", object, TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_MUTATING,
				 NULL, NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "mutating tool 'x' must declare execution_modes: an empty "
				    "declaration is unrestricted, which would let it run in safe mode");
	sp_err_clear();
}

/**
 * @brief The native tool set, as the model is offered it, is byte for byte the reference.
 */

static void test_native_definitions(void)
{
	struct tool_registry *registry = tool_registry_new();
	struct sp_vec *specs = tool_registry_native_tool_specs();
	size_t i;

	SP_EXPECT(specs != NULL);

	for (i = 0; specs && i < specs->len; i++)
		tool_registry_register(registry, static_cast<struct tool_spec*>(specs->items[i]), no_handler, NULL);

	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(sp_sha256_hex(sp_json_dumps_ex(
			      tool_registry_openai_definitions_for_model(registry, "main", NULL, NULL),
			      SP_JSON_UNICODE, -1)),
		      "a77e7f5db87041c3163073ad91b03aa7dc26a8d0114310507f4ccb59ce78eb34");
	SP_EXPECT_INT(spv_len(tool_registry_openai_definitions_for_model(registry, "explorer", NULL,
									 NULL)),
		      2);
	SP_EXPECT(tool_registry_get(registry, "nope", NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "'unknown tool: nope'");
	sp_err_clear();
}

/**
 * @brief The family follows the phase; a stray tool breaks the coding contract.
 */

static void test_selection(void)
{
	struct deterministic_tool_selector *selector = deterministic_tool_selector_new();
	struct tool_selection *selection;

	selection = deterministic_tool_selector_select(selector, "GENERAL",
						       sp_strv_of("read_file", NULL), true,
						       sp_strv_of("jira", NULL));
	SP_EXPECT_STR(sp_json_dumps(tool_selection_to_val(selection)),
		      "{\"phase\": \"GENERAL\", \"family\": \"GENERAL\", \"tools\": [\"read_file\"], "
		      "\"reason\": \"a request that names no subject, served by the coding core's "
		      "surface\", \"families\": [\"GENERAL\", \"EXTERNAL\"], "
		      "\"external_providers\": [\"jira\"]}");
	SP_EXPECT(!deterministic_tool_selector_select(selector, "IMPLEMENTATION",
						      sp_strv_of("bash", "zz", "read_file", NULL),
						      true, NULL));
	SP_EXPECT_STR(sp_err_msg(), "IMPLEMENTATION: tools outside the coding family: bash, zz");
	sp_err_clear();
	SP_EXPECT_STR(tool_selection_phase_of("MIXED", NULL), "MIXED_QUESTION");
	SP_EXPECT_STR(tool_selection_phase_of("X", ""), "GENERAL");
	SP_EXPECT_STR(tool_selection_phase_of("MIXED", "MIXED_POSTCHECK"), "MIXED_POSTCHECK");
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_spec_checks);
	SP_RUN(test_native_definitions);
	SP_RUN(test_selection);

	return sp_test_report();
}
