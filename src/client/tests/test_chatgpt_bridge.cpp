/* SPDX-License-Identifier: Apache-2.0 */
/* Tests of the bridge: console cleaning, paging, the turn recording, the exchange. */

#include <client/bridge/chatgpt_bridge.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_test.h>

/**
 * @brief Console escapes and redrawn lines are removed; pages count characters.
 */

static void test_clean_and_page(void)
{
	int64_t end = 0;
	bool more = false;

	SP_EXPECT_STR(chatgpt_bridge_clean("\x1b[1mhi\x1b[0m there\r\nline1\rline2\n"
					   "\x1b]0;title\x07ok\x01\x02"),
		      "hi there\nline2\nok");
	SP_EXPECT_STR(chatgpt_bridge_page("héllo wörld", spv_str("3"), 4, &end, &more), "lo w");
	SP_EXPECT(end == 7 && more);
	SP_EXPECT_STR(chatgpt_bridge_page("abc", NULL, 10, &end, &more), "abc");
	SP_EXPECT(end == 3 && !more);
	SP_EXPECT_STR(chatgpt_bridge_page("abc", spv_int(-5), 2, &end, &more), "ab");
	SP_EXPECT_STR(chatgpt_bridge_page("abc", spv_float(2.7), 10, &end, &more), "c");
	SP_EXPECT(!chatgpt_bridge_page("abc", spv_str("x"), 10, &end, &more));
	SP_EXPECT_STR(sp_err_msg(), "invalid literal for int() with base 10: 'x'");
	sp_err_clear();
}

/**
 * @brief Appends a line to a file.
 *
 * @param path  The file.
 * @param text  The text.
 */

static void append(const char *path, const char *text)
{
	sp_fs_append_text(path, text);
}

/**
 * @brief Only one known turn_end after the cursor, in the same file, is a reason.
 */

static void test_turn_recording(void)
{
	char *dir = sp_fs_mkdtemp("bridge-turns-", "", NULL);
	char *path = sp_path_join(dir, "turns.jsonl", NULL);
	struct turn_recording *turns = turn_recording_new(path);
	struct turn_recording_cursor *cursor = turn_recording_end(turns);

	SP_EXPECT(cursor && cursor->missing);
	append(path, "{\"kind\":\"turn_end\",\"terminal_reason\":\"completed\"}\n");
	SP_EXPECT_STR(turn_recording_reason(turns, cursor), "completed");

	cursor = turn_recording_end(turns);
	append(path, "{\"kind\":\"x\"}\n{\"kind\":\"turn_end\",\"terminal_reason\":\"stalled\"}\n");
	SP_EXPECT_STR(turn_recording_reason(turns, cursor), "stalled");

	cursor = turn_recording_end(turns);
	append(path, "{\"kind\":\"turn_end\",\"terminal_reason\":\"completed\"}\n"
		     "{\"kind\":\"turn_end\",\"terminal_reason\":\"completed\"}\n");
	SP_EXPECT(!turn_recording_reason(turns, cursor));

	cursor = turn_recording_end(turns);
	append(path, "{\"kind\":\"turn_end\",\"terminal_reason\":\"nope\"}\n");
	SP_EXPECT(!turn_recording_reason(turns, cursor));

	cursor = turn_recording_end(turns);
	sp_fs_unlink(path, false);
	append(path, "{\"kind\":\"turn_end\",\"terminal_reason\":\"completed\"}\n");
	SP_EXPECT(!turn_recording_reason(turns, cursor));

	/* The original crashed on a line that is JSON but not an object. */

	cursor = turn_recording_end(turns);
	append(path, "[1]\n");
	SP_EXPECT(!turn_recording_reason(turns, cursor));
	SP_EXPECT(!sp_err());

	SP_EXPECT(!turn_recording_end(turn_recording_new(dir)));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Answers one message and gives the reply's log as compact JSON.
 *
 * @param bridge   The bridge.
 * @param message  The message, as JSON text.
 * @param headers  The headers, as JSON text.
 * @param status   Set to the HTTP status.
 * @param body     Set to the body as compact JSON; NULL for none.
 * @return The log.
 */

static char *exchange(struct bridge *bridge, const char *message, const char *headers,
		      int64_t *status, char **body)
{
	struct reply *reply = chatgpt_bridge_respond(bridge, sp_json_loads(message),
						     sp_json_loads(headers), NULL);

	if (!reply)
		return NULL;

	*status = reply->status;
	*body = reply->body ? sp_json_dumps_ex(reply->body, SP_JSON_UNICODE | SP_JSON_COMPACT,
					       -1) :
			      NULL;

	return sp_json_dumps_ex(reply->log, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);
}

/**
 * @brief The eras, the modern refusals, tool errors and their logs.
 */

static void test_respond(void)
{
	struct bridge *bridge = bridge_new("/bin/true", sp_strv_of("/tmp", NULL), "/nonexistent",
					   "/tmp/x", NULL);
	char *body = NULL, *named;
	int64_t status = 0;

	SP_EXPECT_STR(exchange(bridge, "[]", "{}", &status, &body), "{\"rpc\":\"invalid\"}");
	SP_EXPECT_INT(status, 400);
	SP_EXPECT_STR(exchange(bridge, "{\"jsonrpc\":\"2.0\",\"method\":\"a b\\tcé\\u00a0d\"}", "{}",
			       &status, &body),
		      "{\"method\":\"abcéd\",\"rpc\":\"notification\"}");
	SP_EXPECT(status == 202 && !body);

	SP_EXPECT_STR(exchange(bridge,
			       "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":"
			       "{\"protocolVersion\":\"1999\",\"clientInfo\":{\"name\":\"cli ent\","
			       "\"version\":3}}}",
			       "{}", &status, &body),
		      "{\"era\":\"legacy\",\"method\":\"initialize\",\"version\":\"2025-11-25\","
		      "\"client\":\"client/3\"}");

	SP_EXPECT_STR(exchange(bridge,
			       "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"nope\",\"params\":"
			       "{\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":"
			       "\"2026-07-28\"}}}",
			       "{\"mcp-method\":\"nope\"}", &status, &body),
		      "{\"era\":\"modern\",\"method\":\"nope\",\"version\":\"2026-07-28\","
		      "\"client\":null,\"lenient\":null,\"rpc\":-32601}");
	SP_EXPECT_INT(status, 404);
	SP_EXPECT_STR(body, "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":{\"code\":-32601,"
			    "\"message\":\"Method not found: nope\"}}");

	SP_EXPECT_STR(exchange(bridge, "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}",
			       "{\"mcp-protocol-version\":\"2026-07-28\"}", &status, &body),
		      "{\"era\":\"modern\",\"method\":\"ping\",\"version\":\"2026-07-28\","
		      "\"client\":null,\"lenient\":\"_meta,Mcp-Method\"}");
	SP_EXPECT_STR(body, "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"resultType\":"
			    "\"complete\",\"_meta\":{\"io.modelcontextprotocol/serverInfo\":"
			    "{\"name\":\"spear-bridge\",\"version\":\"2\"}}}}");

	SP_EXPECT_STR(exchange(bridge,
			       "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"ping\",\"params\":"
			       "{\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":"
			       "\"2026-07-28\"}}}",
			       "{\"mcp-protocol-version\":\"2025-06-18\"}", &status, &body),
		      "{\"rpc\":-32020,\"era\":\"modern\",\"method\":\"ping\",\"version\":"
		      "\"2026-07-28\",\"client\":null}");
	SP_EXPECT_STR(body, "{\"jsonrpc\":\"2.0\",\"id\":4,\"error\":{\"code\":-32020,"
			    "\"message\":\"Header mismatch: MCP-Protocol-Version header "
			    "'2025-06-18' does not match body '2026-07-28'\"}}");

	exchange(bridge, "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\"}",
		 "{\"mcp-protocol-version\":\"2030-01-01\"}", &status, &body);
	SP_EXPECT_STR(body, "{\"jsonrpc\":\"2.0\",\"id\":5,\"error\":{\"code\":-32022,"
			    "\"message\":\"Unsupported protocol version\",\"data\":{\"supported\":"
			    "[\"2026-07-28\",\"2025-11-25\",\"2025-06-18\",\"2025-03-26\","
			    "\"2024-11-05\"],\"requested\":\"2030-01-01\"}}}");

	named = sp_cat("{\"mcp-method\":\"tools/call\",\"mcp-name\":\"=?base64?",
		       sp_b64encode("list_sessions", 13), "?=\"}", NULL);
	SP_EXPECT_STR(exchange(bridge,
			       "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":"
			       "{\"name\":\"list_sessions\",\"_meta\":"
			       "{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\"}}}",
			       named, &status, &body),
		      "{\"era\":\"modern\",\"method\":\"tools/call\",\"version\":\"2026-07-28\","
		      "\"client\":null,\"lenient\":null,\"tool\":\"list_sessions\"}");
	SP_EXPECT(sp_contains(body, "\"text\":\"{\\n \\\"bridge_sessions\\\": [],\\n "
				    "\\\"audit_sessions\\\": []\\n}\"}],\"isError\":false"));

	SP_EXPECT_STR(exchange(bridge,
			       "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":"
			       "{\"name\":\"wait\",\"arguments\":{\"session\":\"zz\"}}}",
			       "{}", &status, &body),
		      "{\"era\":\"legacy\",\"method\":\"tools/call\",\"version\":\"2025-03-26\","
		      "\"client\":null,\"tool\":\"wait\",\"tool_error\":true}");
	SP_EXPECT_STR(body, "{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"content\":[{\"type\":"
			    "\"text\",\"text\":\"no bridge session 'zz'; see list_sessions\"}],"
			    "\"isError\":true}}");

	SP_EXPECT_STR(exchange(bridge, "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/list\"}",
			       "{}", &status, &body),
		      "{\"era\":\"legacy\",\"method\":\"tools/list\",\"version\":\"2025-03-26\","
		      "\"client\":null,\"tools\":14}");
	SP_EXPECT_STR(exchange(bridge, "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"events/list\"}",
			       "{}", &status, &body),
		      "{\"era\":\"legacy\",\"method\":\"events/list\",\"version\":\"2025-03-26\","
		      "\"client\":null,\"rpc\":-32601}");
}

/**
 * @brief Tool names and arguments refused before anything runs; event groups.
 */

static void test_calls_and_groups(void)
{
	struct bridge *bridge = bridge_new("/bin/true", sp_strv_of("/tmp", NULL), "/nonexistent",
					   "/tmp/x", NULL);
	char *dir = sp_fs_mkdtemp("bridge-groups-", "", NULL);
	char *path = sp_path_join(dir, "g", NULL);
	sp_val *args = sp_json_loads("{\"args\": [\"--model\", \"x\"]}");
	struct sp_set *groups;

	SP_EXPECT(!bridge_call(bridge, "nope", spv_dict()));
	SP_EXPECT_STR(sp_err_msg(), "unknown tool: nope");
	sp_err_clear();
	SP_EXPECT(!bridge_call(bridge, "wait", spv_list()));
	SP_EXPECT_STR(sp_err_msg(), "arguments must be an object");
	sp_err_clear();
	SP_EXPECT(!bridge_start_session(bridge, args));
	SP_EXPECT_STR(sp_err_msg(), "flag '--model' is not allowed by this bridge (allowed: "
				    "--checkout, --corpus, --fresh, --here, --project, "
				    "--single-root, --with, --without)");
	sp_err_clear();
	SP_EXPECT(!bridge_start_session(bridge, sp_json_loads("{\"args\": [\"--corpus\"]}")));
	SP_EXPECT_STR(sp_err_msg(), "--corpus needs a value");
	sp_err_clear();

	groups = chatgpt_bridge_event_groups(sp_strv_of("a", NULL), path);
	SP_EXPECT(groups && sp_set_len(groups) == 1);
	sp_fs_write_text(path, "# c\n  b \n\n#x\nc\n");
	groups = chatgpt_bridge_event_groups(sp_strv_of("a", NULL), path);
	SP_EXPECT_STR(groups ? sp_join(",", sp_set_sorted(groups)) : NULL, "a,b,c");
	SP_EXPECT(!chatgpt_bridge_event_groups(sp_strv_of("bad group!", "z/", NULL),
					       sp_path_join(dir, "none", NULL)));
	SP_EXPECT_STR(sp_err_msg(), "not a group name: bad group!, z/");
	sp_err_clear();
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_clean_and_page);
	SP_RUN(test_turn_recording);
	SP_RUN(test_respond);
	SP_RUN(test_calls_and_groups);

	return sp_test_report();
}
