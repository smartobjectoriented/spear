/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Tests of tool declarations, the native tool set and the family selection. */

#include <client/harness/tool_registry.h>
#include <client/harness/tool_selection.h>
#include <client/harness/tool_exposure.h>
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

static ToolHandlerResult *no_handler(void *ctx, ToolExecutionContext *context,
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

	SP_EXPECT(!ToolSpec::create("x", "d", object, TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_READ_ONLY,
				 NULL, Strv::of("asks", NULL), NULL));
	SP_EXPECT_STR(sp_err_msg(), "unknown execution mode(s) ('asks',) for tool 'x': choose from "
				    "('ask', 'auto', 'safe')");
	sp_err_clear();
	SP_EXPECT(!ToolSpec::create("x", "d",
				 spv_dict_of("type", spv_str("object"), "properties",
					     spv_dict_of("a", spv_dict_of("type", spv_str("null"),
									  NULL),
							 NULL),
					     NULL),
				 TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_READ_ONLY, NULL, NULL, NULL));
	SP_EXPECT_STR(sp_err_msg(), "unsupported schema type for a");
	sp_err_clear();
	SP_EXPECT(!ToolSpec::create("x", "d", object, TOOL_CATEGORY_OTHER, TOOL_MUTABILITY_MUTATING,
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
	ToolRegistry *registry = ToolRegistry::create();
	Vec *specs = ToolRegistry::native_tool_specs();
	size_t i;

	SP_EXPECT(specs != NULL);

	for (i = 0; specs && i < specs->len; i++)
		registry->register_(static_cast<ToolSpec*>(specs->items[i]), no_handler, NULL);

	SP_EXPECT(!sp_err());
	SP_EXPECT_STR(sp_sha256_hex(sp_json_dumps_ex(
			      registry->openai_definitions_for_model("main", NULL, NULL),
			      SP_JSON_UNICODE, -1)),
		      "a037caaabc73a22d1015d8131f1bbe8456f1033520e0e2283a49948d02d10ae1");
	SP_EXPECT_INT(spv_len(registry->openai_definitions_for_model("explorer", NULL,
									 NULL)),
		      2);
	SP_EXPECT(registry->get("nope", NULL) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "'unknown tool: nope'");
	sp_err_clear();
}

/**
 * @brief The family follows the phase; a stray tool breaks the coding contract.
 */

static void test_selection(void)
{
	DeterministicToolSelector *selector = DeterministicToolSelector::create();
	ToolSelection *selection;

	selection = selector->select("GENERAL", Strv::of("read_file", NULL), true, Strv::of("jira", NULL));
	SP_EXPECT_STR(sp_json_dumps(selection->to_val()),
		      "{\"phase\": \"GENERAL\", \"family\": \"GENERAL\", \"tools\": [\"read_file\"], "
		      "\"reason\": \"a request that names no subject, served by the coding core's "
		      "surface\", \"families\": [\"GENERAL\", \"EXTERNAL\"], "
		      "\"external_providers\": [\"jira\"]}");
	SP_EXPECT(!selector->select("IMPLEMENTATION", Strv::of("bash", "zz", "read_file", NULL), true, NULL));
	SP_EXPECT_STR(sp_err_msg(), "IMPLEMENTATION: tools outside the coding family: bash, zz");
	sp_err_clear();
	SP_EXPECT_STR(ToolSelection::phase_of("MIXED", NULL), "MIXED_QUESTION");
	SP_EXPECT_STR(ToolSelection::phase_of("X", ""), "GENERAL");
	SP_EXPECT_STR(ToolSelection::phase_of("MIXED", "MIXED_POSTCHECK"), "MIXED_POSTCHECK");
}

/** The actual coding exposure must be executable by the agent core. */
static void test_browser_coding_contract(void)
{
	ToolRegistry *registry = ToolRegistry::create();
	Vec *specs = ToolRegistry::native_tool_specs();
	SP_EXPECT(specs != NULL);
	if (!specs)
		return;
	for (size_t i = 0; i < specs->len; i++)
		SP_EXPECT_INT(registry->register_(SP_VEC_AT(ToolSpec, specs, i), no_handler, NULL), 0);

	specs = ToolRegistry::coding_tool_specs();
	SP_EXPECT(specs != NULL);
	if (!specs)
		return;
	for (size_t i = 0; i < specs->len; i++)
		SP_EXPECT_INT(registry->register_(SP_VEC_AT(ToolSpec, specs, i), no_handler, NULL), 0);

	struct tool_exposure_policy_select_opts opts = { 0 };
	opts.objective = "Use the browser to interact with the selected tab";
	opts.toolset = "coding";
	opts.web_enabled = true;
	opts.browser_enabled = true;
	ToolExposurePolicy *policy = ToolExposurePolicy::create();
	ToolView *view = policy->select(registry, AGENT_ROLE_MAIN, NULL, &opts);
	SP_EXPECT(view != NULL);
	if (!view)
		return;
	SP_EXPECT(view->names->contains("browser_list"));
	SP_EXPECT(view->names->contains("browser_call"));
	/* This invokes dispatch_check_contract on every actually exposed schema. */
	SP_EXPECT_INT(ToolSelection::check_contract(view->definitions, registry, true), 0);

	opts.browser_enabled = false;
	view = policy->select(registry, AGENT_ROLE_MAIN, NULL, &opts);
	SP_EXPECT(view != NULL);
	if (!view)
		return;
	SP_EXPECT(!view->names->contains("browser_list"));
	SP_EXPECT(!view->names->contains("browser_call"));
	SP_EXPECT_INT(ToolSelection::check_contract(view->definitions, registry, true), 0);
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
	SP_RUN(test_browser_coding_contract);

	return sp_test_report();
}
