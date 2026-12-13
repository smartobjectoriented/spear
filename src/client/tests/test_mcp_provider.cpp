/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Checks of the MCP provider against the fixture server, found next to this
 * program or in SPEAR_BIN_DIR as spear-mcp-fixture-server.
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

static struct provider_config *config(const char *first, const char *second)
{
	struct provider_config *self = provider_config_new("fx", "stdio");

	self->command = sp_strv_of(sp_app_program("spear-mcp-fixture-server"), NULL);

	if (first)
		sp_strv_push(self->command, first);

	if (second)
		sp_strv_push(self->command, second);

	self->timeout = 5;

	return self;
}

/**
 * @brief Listing, calling, refusals and an unsupported transport.
 */

static void test_provider(void)
{
	struct mcp_provider *provider = mcp_provider_new(config(NULL, NULL), NULL);
	struct provider_config *registration;
	struct sp_vec *tools;
	struct invocation *result;

	tools = mcp_provider_list(provider);
	SP_EXPECT(tools && tools->len == 3);
	SP_EXPECT_STR(((struct capabilities_capability *)tools->items[0])->id,
		      "fx/get_project_status");
	result = mcp_provider_invoke(provider, "get_project_status",
				     spv_dict_of("branch", spv_str("dev"), NULL));
	SP_EXPECT(result && !result->is_error);
	SP_EXPECT_STR(result ? result->text : NULL, "branch dev: last pipeline passed");
	mcp_provider_close(provider);

	provider = mcp_provider_new(config("--version", "1999-01-01"), NULL);
	SP_EXPECT(!mcp_provider_list(provider));
	SP_EXPECT(sp_err_is(&CapabilityProtocolError));
	SP_EXPECT_STR(sp_err_msg(), "fx: the server speaks MCP '1999-01-01'; SPEAR speaks 2025-06-18");
	sp_err_clear();

	provider = mcp_provider_new(config("--list-error", NULL), NULL);
	SP_EXPECT(!mcp_provider_list(provider));
	SP_EXPECT(sp_err_is(&CapabilityError));
	SP_EXPECT(sp_startswith(sp_err_msg(), "fx: tools/list failed: "));
	sp_err_clear();
	mcp_provider_close(provider);

	provider = mcp_provider_new(config("--malformed", NULL), NULL);
	tools = mcp_provider_list(provider);
	SP_EXPECT(tools && tools->len == 3 && provider->skipped->len == 1);
	mcp_provider_close(provider);

	registration = config(NULL, NULL);
	registration->transport = "http";
	SP_EXPECT(!mcp_provider_provider_for(registration, NULL));
	SP_EXPECT_STR(sp_err_msg(), "fx: mcp over http is not supported");
	sp_err_clear();

	registration = config(NULL, NULL);
	registration->command = sp_strv_of("/nonexistent/server", NULL);
	SP_EXPECT(!mcp_provider_list(mcp_provider_new(registration, NULL)));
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
