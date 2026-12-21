/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the MCP server's protocol handling and of the Claude Code hook's
 * pieces that need no index. The expected answers are the reference output
 * for the same messages.
 */

#include <client/cli/claude_context.h>
#include <client/cli/corpus_mcp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>

/**
 * @brief Answers one message, written as JSON, without an index.
 *
 * @param message  The message.
 * @return The response as JSON, "null" when there is none.
 */

static const char *answer(const char *message)
{
	sp_val *response = corpus_mcp_handle(NULL, sp_json_loads(message));

	return response ? sp_json_dumps_ex(response, SP_JSON_UNICODE, -1) : "null";
}

/**
 * @brief Requests, notifications, protocol errors and tool refusals.
 */

static void test_handle(void)
{
	SP_EXPECT_STR(answer("[1]"), "{\"jsonrpc\": \"2.0\", \"id\": null, \"error\": {\"code\": "
				     "-32600, \"message\": \"not a JSON-RPC 2.0 message\"}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\": \"1.0\", \"id\": 1}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": null, \"error\": {\"code\": -32600, "
		      "\"message\": \"not a JSON-RPC 2.0 message\"}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
			     "\"params\":{\"protocolVersion\":\"2024-11-05\"}}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocolVersion\": "
		      "\"2024-11-05\", \"capabilities\": {\"tools\": {}}, \"serverInfo\": "
		      "{\"name\": \"spearka-corpus\", \"version\": \"0\"}}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":\"a\",\"method\":\"initialize\"}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": \"a\", \"result\": {\"protocolVersion\": "
		      "\"2025-06-18\", \"capabilities\": {\"tools\": {}}, \"serverInfo\": "
		      "{\"name\": \"spearka-corpus\", \"version\": \"0\"}}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"method\":\"ping\"}"), "null");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 2, \"result\": {}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"nope\"}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 3, \"error\": {\"code\": -32601, "
		      "\"message\": \"method not found: nope\"}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"x\",\"params\":[1]}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 4, \"error\": {\"code\": -32602, "
		      "\"message\": \"params must be an object\"}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":"
			     "{\"name\":\"search_corpus\",\"arguments\":{\"query\":\" \"}}}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 5, \"result\": {\"content\": [{\"type\": "
		      "\"text\", \"text\": \"query must be a non-empty string\"}], \"isError\": "
		      "true}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":"
			     "{\"name\":\"zap\"}}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 6, \"result\": {\"content\": [{\"type\": "
		      "\"text\", \"text\": \"unknown tool 'zap'\"}], \"isError\": true}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":"
			     "{\"name\":\"search_corpus\",\"arguments\":{\"query\":\"q\","
			     "\"top_k\":true}}}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 7, \"result\": {\"content\": [{\"type\": "
		      "\"text\", \"text\": \"top_k must be an integer\"}], \"isError\": true}}");
	SP_EXPECT_STR(answer("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\",\"params\":"
			     "{\"name\":\"search_corpus\",\"arguments\":[1]}}"),
		      "{\"jsonrpc\": \"2.0\", \"id\": 8, \"result\": {\"content\": [{\"type\": "
		      "\"text\", \"text\": \"arguments must be an object\"}], \"isError\": true}}");
}

/**
 * @brief The tool list is byte for byte the reference one.
 */

static void test_tools(void)
{
	SP_EXPECT_STR(sp_md5_hex(sp_json_dumps(corpus_mcp_tools())),
		      "da5e92bcb6056ead8212ab931cc80417");
}

/**
 * @brief Workspace naming, retrieval without an index, and a hook that adds nothing.
 */

static void test_claude_context(void)
{
	char *id, *root;
	FILE *in, *out;
	char *buf = NULL;
	size_t len = 0;

	SP_EXPECT(claude_context_workspace("a", "/x", sp_json_loads("{\"a\": {\"path\": "
								    "\"/tmp\"}}"),
					   &id, &root) == 0);
	SP_EXPECT_STR(id, "a");
	SP_EXPECT_STR(root, "/tmp");
	SP_EXPECT(claude_context_workspace(NULL, "/tmp/..", spv_dict(), &id, &root) == 0);
	SP_EXPECT_STR(id, "adhoc:/");
	SP_EXPECT_STR(root, "/");
	SP_EXPECT_STR(claude_context_retrieved(NULL, "p", "a", 100), "");

	/* An event that is not an object adds nothing, and fails nothing. */

	in = fmemopen((void*)("[1, 2]"), 6, "r");
	out = open_memstream(&buf, &len);
	SP_EXPECT_INT(claude_context_hook(Strv::create(), in, out), 0);
	fclose(out);
	SP_EXPECT_INT(len, 0);
	fclose(in);

	in = fmemopen((void*)("{\"prompt\": \"  \"}"), 16, "r");
	out = open_memstream(&buf, &len);
	SP_EXPECT_INT(claude_context_hook(Strv::create(), in, out), 0);
	fclose(out);
	SP_EXPECT_INT(len, 0);
	fclose(in);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_handle);
	SP_RUN(test_tools);
	SP_RUN(test_claude_context);

	return sp_test_report();
}
