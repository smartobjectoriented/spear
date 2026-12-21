/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Checks of the MCP provider against the fixture server, found next to this
 * program or in SPEARKA_BIN_DIR as spearka-mcp-fixture-server.
 */

#include <common/sp_test.h>

#include <common/sp_fs.h>

#include <client/harness/capabilities.h>
#include <client/harness/mcp/mcp_provider.h>

/**
 * @brief A registration of the fixture server with some arguments.
 *
 * @param first  First argument, or NULL; the list ends with NULL.
 * @return The registration.
 */

static ProviderConfig *config(const char *first, const char *second)
{
	ProviderConfig *self = ProviderConfig::create("fx", "stdio");

	self->command = Strv::of(sp_app_program("spearka-mcp-fixture-server"), NULL);

	if (first)
		self->command->push(first);

	if (second)
		self->command->push(second);

	self->timeout = 5;

	return self;
}

/**
 * @brief Listing, calling, refusals and an unsupported transport.
 */

static void test_provider(void)
{
	McpProvider *provider = McpProvider::create(config(NULL, NULL), NULL);
	ProviderConfig *registration;
	Vec *tools;
	Invocation *result;

	tools = provider->list();
	SP_EXPECT(tools && tools->len == 3);
	SP_EXPECT_STR(((CapabilitiesCapability *)tools->items[0])->id,
		      "fx/get_project_status");
	result = provider->invoke("get_project_status",
				     spv_dict_of("branch", spv_str("dev"), NULL));
	SP_EXPECT(result && !result->is_error);
	SP_EXPECT_STR(result ? result->text : NULL, "branch dev: last pipeline passed");
	provider->close();

	provider = McpProvider::create(config("--version", "1999-01-01"), NULL);
	SP_EXPECT(!provider->list());
	SP_EXPECT(sp_err_is(&CapabilityProtocolError));
	SP_EXPECT_STR(sp_err_msg(), "fx: the server speaks MCP '1999-01-01'; SPEARKA speaks 2025-06-18");
	sp_err_clear();

	provider = McpProvider::create(config("--list-error", NULL), NULL);
	SP_EXPECT(!provider->list());
	SP_EXPECT(sp_err_is(&CapabilityError));
	SP_EXPECT(sp_startswith(sp_err_msg(), "fx: tools/list failed: "));
	sp_err_clear();
	provider->close();

	provider = McpProvider::create(config("--malformed", NULL), NULL);
	tools = provider->list();
	SP_EXPECT(tools && tools->len == 3 && provider->skipped->len == 1);
	provider->close();

	registration = config(NULL, NULL);
	registration->transport = "http";
	SP_EXPECT(!McpProvider::provider_for(registration, NULL));
	SP_EXPECT_STR(sp_err_msg(), "fx: mcp over http is not supported");
	sp_err_clear();

	registration = config(NULL, NULL);
	registration->command = Strv::of("/nonexistent/server", NULL);
	SP_EXPECT(!(McpProvider::create(registration, NULL))->list());
	SP_EXPECT_STR(sp_err_msg(), "fx: the server could not start (FileNotFoundError)");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_provider);

	return sp_test_report();
}
