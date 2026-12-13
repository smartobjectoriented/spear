"""The ChatGPT bridge: the session it drives, and what it reads back."""

from __future__ import annotations

import base64
import io
import json
import os
import socket
import sys
import tempfile
import textwrap
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import chatgpt_bridge as bridge_module  # noqa: E402
from state.result_store import ResultStore  # noqa: E402

# A stand-in for spear-chat at a pipe: rag_chat's prompt, a line per message
# unless bracketed, a question that is answered mid-turn, and its argv echoed.

FAKE_CHAT = textwrap.dedent(r'''
    import sys
    PROMPT = "\001\033[1m\002> \001\033[0m\002"
    PSTART, PEND = "\x1b[200~", "\x1b[201~"
    print("args:", " ".join(sys.argv[1:]), flush=True)
    while True:
        sys.stdout.write(PROMPT); sys.stdout.flush()
        line = sys.stdin.readline()
        if not line:
            break
        line = line.rstrip("\n")
        if PSTART in line:
            buf = line.split(PSTART, 1)[1]; parts = []
            while PEND not in buf:
                parts.append(buf); buf = sys.stdin.readline().rstrip("\n")
            parts.append(buf.split(PEND, 1)[0]); line = "\n".join(parts)
        if line == "exit":
            break
        if line == "ask":
            sys.stdout.write("approve? [y/N] "); sys.stdout.flush()
            print("approved: " + sys.stdin.readline().strip(), flush=True)
            continue
        n = line.count("\n") + 1
        print("\033[32mgot %d line(s): %s\033[0m" % (n, line.replace("\n", "|")), flush=True)
''')


class BridgeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        self.work = base / "work"
        self.work.mkdir()
        self.state = base / "state"
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        self.bridge = bridge_module.Bridge(
            launcher=launcher, roots=[self.work], state_dir=self.state,
            log_root=self.state / "bridge" / "sessions",
            spear_args=["--operator-flag"])

    def tearDown(self):
        self.bridge.close()
        self.tmp.cleanup()

    def start(self, **arguments):
        return self.bridge.call("start_session", arguments)

    def test_a_session_runs_the_launcher_with_the_operator_arguments(self):
        started = self.start(args=["--fresh"])

        self.assertEqual("idle", started["state"])
        self.assertIn("args: --operator-flag --fresh", started["output"])

    def test_a_flag_the_operator_did_not_allow_is_refused(self):
        with self.assertRaises(bridge_module.ToolError):
            self.start(args=["--bypass-permissions"])

    def test_a_directory_outside_the_roots_is_refused(self):
        with self.assertRaises(bridge_module.ToolError):
            self.start(cwd="/")

    def test_a_message_is_answered_and_the_console_is_clean(self):
        session = self.start()["session"]
        answer = self.bridge.call("send", {"session": session, "message": "hello"})

        self.assertEqual("idle", answer["state"])
        self.assertIn("got 1 line(s): hello", answer["output"])
        self.assertNotIn("\x1b", answer["output"])

    def test_a_multi_line_message_arrives_whole(self):
        session = self.start()["session"]
        answer = self.bridge.call("send", {"session": session,
                                           "message": "one\ntwo\nthree"})

        self.assertIn("got 3 line(s): one|two|three", answer["output"])

    def test_a_question_asked_mid_turn_is_answered_with_send(self):
        session = self.start()["session"]
        asking = self.bridge.call("send", {"session": session, "message": "ask",
                                           "wait_seconds": 1})

        self.assertEqual("running", asking["state"])
        self.assertIn("approve?", asking["output"])

        answered = self.bridge.call("send", {"session": session, "message": "y"})

        self.assertIn("note", answered)
        self.assertIn("approved: y", answered["output"])
        self.assertEqual("idle", answered["state"])

    def test_stop_ends_the_process(self):
        session = self.start()["session"]
        stopped = self.bridge.call("stop_session", {"session": session})

        self.assertTrue(stopped["state"].startswith("exited"))

    def record_session(self):
        store = ResultStore(self.state / "audit" / "tool-results")
        full = "line\n" * 5000
        reference = store.put(full, task_id="task1").reference
        directory = self.state / "audit" / "sessions" / "sess1"
        directory.mkdir(parents=True)
        (directory / "snapshot.json").write_text(json.dumps({
            "session_id": "sess1", "task_id": "task1",
            "conversation": [
                {"role": "user", "content": [{"type": "text", "text": "fix it"}]},
                {"role": "assistant", "content": [
                    {"type": "tool_use", "id": "c1", "name": "bash",
                     "arguments": {"command": "make"}}]},
                {"role": "user", "content": [
                    {"type": "tool_result", "tool_call_id": "c1",
                     "content": "line\n[cut]", "is_error": False}]}],
            "trajectory": [
                {"tool": "bash", "arguments": {"command": "make"},
                 "result": "line\n[cut]", "status": "ok", "action_id": "a1",
                 "result_reference": reference},
                {"tool": "read", "arguments": {"path": "x"}, "result": "small",
                 "status": "ok", "action_id": "a2", "result_reference": None}]}))

        return full

    def test_tool_results_carry_the_full_output_behind_a_cut(self):
        full = self.record_session()
        pages, cursor = [], 0

        while True:
            got = self.bridge.call("tool_results", {"audit_session": "sess1",
                                                    "cursor": cursor,
                                                    "max_chars": 4000})
            pages.append(got["json"])
            cursor = got["cursor"]

            if not got["more"]:
                break

        calls = json.loads("".join(pages))[0]["calls"]

        self.assertEqual(full, calls[0]["result"])
        self.assertEqual("result_store", calls[0]["result_source"])
        self.assertEqual("small", calls[1]["result"])

    def test_a_bridge_session_finds_the_sessions_it_recorded(self):
        session = self.start()["session"]
        self.record_session()
        got = self.bridge.call("transcript", {"session": session})
        recorded = json.loads(got["json"])

        self.assertEqual(["sess1"], [entry["audit_session"] for entry in recorded])
        self.assertEqual("tool_result", recorded[0]["conversation"][2]["content"][0]["type"])

    def test_an_audit_id_cannot_name_a_path(self):
        with self.assertRaises(bridge_module.ToolError):
            self.bridge.call("tool_results", {"audit_session": "../../etc"})

        with self.assertRaises(bridge_module.ToolError):
            self.bridge.call("result", {"reference": "../token"})


class HttpTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        bridge = bridge_module.Bridge(launcher="/bin/false", roots=[base],
                                      state_dir=base, log_root=base / "logs")
        self.server = ThreadingHTTPServer(
            ("127.0.0.1", 0), bridge_module.make_handler(bridge, "s3cret"))
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.tmp.cleanup()

    def post(self, path, body, headers=None):
        request = urllib.request.Request(
            self.base + path, data=json.dumps(body).encode(), method="POST",
            headers={"Content-Type": "application/json", **(headers or {})})

        try:
            with urllib.request.urlopen(request, timeout=5) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as exc:
            return exc.code, b""

    def test_the_token_is_required(self):
        call = {"jsonrpc": "2.0", "id": 1, "method": "tools/list"}

        self.assertEqual(401, self.post("/mcp/wrong", call)[0])
        self.assertEqual(401, self.post("/mcp", call)[0])
        self.assertEqual(404, self.post("/other", call)[0])

    def test_a_refusal_closes_the_connection_rather_than_read_the_body_as_a_request(self):
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"})
        request = (f"POST /mcp HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
                   f"Content-Length: {len(body)}\r\n\r\n{body}").encode()

        with socket.create_connection(self.server.server_address, timeout=5) as sock:
            sock.sendall(request)
            answer = b""

            while chunk := sock.recv(4096):
                answer += chunk

        self.assertTrue(answer.startswith(b"HTTP/1.1 401") or answer.startswith(b"HTTP/1.0 401"))
        self.assertEqual(answer.count(b"HTTP/1."), 1)

    def test_starting_a_session_waits_no_longer_than_any_other_call(self):
        start = next(t for t in bridge_module.TOOLS if t["name"] == "start_session")
        wait = start["inputSchema"]["properties"]["wait_seconds"]

        self.assertEqual(wait["maximum"], bridge_module.MAX_WAIT)

    def test_tools_are_listed_by_path_token_and_by_bearer(self):
        call = {"jsonrpc": "2.0", "id": 1, "method": "tools/list"}

        for path, headers in (("/mcp/s3cret", None),
                              ("/mcp", {"Authorization": "Bearer s3cret"})):
            status, body = self.post(path, call, headers)
            names = {tool["name"] for tool in json.loads(body)["result"]["tools"]}

            self.assertEqual(200, status)
            self.assertIn("tool_results", names)

    def test_a_notification_gets_no_body(self):
        status, body = self.post("/mcp/s3cret", {"jsonrpc": "2.0",
                                                 "method": "notifications/initialized"})

        self.assertEqual((202, b""), (status, body))


MODERN = "2026-07-28"


def modern_meta(version=MODERN):
    return {"_meta": {
        "io.modelcontextprotocol/protocolVersion": version,
        "io.modelcontextprotocol/clientInfo": {"name": "test", "version": "1"},
        "io.modelcontextprotocol/clientCapabilities": {}}}


class ProtocolTest(unittest.TestCase):
    """Modern (server/discover, per-request version) and legacy (initialize)
    clients on the same endpoint, and the HTTP answers each era expects."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        (base / "work").mkdir()
        self.bridge = bridge_module.Bridge(
            launcher=launcher, roots=[base / "work"], state_dir=base / "state",
            log_root=base / "state" / "bridge" / "sessions")
        self.server = ThreadingHTTPServer(
            ("127.0.0.1", 0), bridge_module.make_handler(self.bridge, "s3cret"))
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}/mcp/s3cret"
        self.log = io.StringIO()
        self.stderr, sys.stderr = sys.stderr, self.log

    def tearDown(self):
        sys.stderr = self.stderr
        self.server.shutdown()
        self.server.server_close()
        self.bridge.close()
        self.tmp.cleanup()

    def http(self, body, headers=None, method="POST", raw=None):
        data = raw if raw is not None else (
            None if body is None else json.dumps(body).encode())
        request = urllib.request.Request(
            self.url, data=data, method=method,
            headers={"Content-Type": "application/json",
                     "Accept": "application/json, text/event-stream",
                     **(headers or {})})

        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                status, payload = response.status, response.read()
                got = response.headers
        except urllib.error.HTTPError as exc:
            status, payload, got = exc.code, exc.read(), exc.headers

        return status, (json.loads(payload) if payload else None), got

    def modern(self, method, params=None, version=MODERN, headers=None):
        body = {"jsonrpc": "2.0", "id": 7, "method": method,
                "params": {**modern_meta(version), **(params or {})}}
        sent = {"MCP-Protocol-Version": version, "Mcp-Method": method}

        if method == "tools/call":
            sent["Mcp-Name"] = params["name"]

        return self.http(body, {**sent, **(headers or {})})

    def legacy(self, method, params=None, version="2025-06-18"):
        body = {"jsonrpc": "2.0", "id": 3, "method": method, "params": params or {}}

        return self.http(body, {"MCP-Protocol-Version": version} if version else None)

    def test_server_discover_answers_a_modern_client(self):
        status, body, _ = self.modern("server/discover")
        result = body["result"]

        self.assertEqual(200, status)
        self.assertEqual("complete", result["resultType"])
        self.assertEqual(MODERN, result["supportedVersions"][0])
        self.assertIn("2025-11-25", result["supportedVersions"])
        self.assertEqual({"tools": {}}, result["capabilities"])
        self.assertIn("ttlMs", result)
        self.assertIn(result["cacheScope"], ("public", "private"))
        self.assertEqual("spear-bridge",
                         result["_meta"]["io.modelcontextprotocol/serverInfo"]["name"])

    def test_server_discover_by_header_alone_is_served(self):
        # What the tunnel recorded: the probe named its version only in the
        # header.

        status, body, _ = self.http(
            {"jsonrpc": "2.0", "id": 1, "method": "server/discover"},
            {"MCP-Protocol-Version": MODERN})

        self.assertEqual(200, status)
        self.assertIn(MODERN, body["result"]["supportedVersions"])

    def test_initialize_negotiates_a_legacy_version(self):
        for asked, agreed in (("2025-06-18", "2025-06-18"),
                              ("2024-11-05", "2024-11-05"),
                              (MODERN, "2025-11-25"), ("1999-01-01", "2025-11-25")):
            status, body, _ = self.legacy("initialize", {
                "protocolVersion": asked, "capabilities": {},
                "clientInfo": {"name": "legacy", "version": "1"}}, version=None)

            self.assertEqual(200, status)
            self.assertEqual(agreed, body["result"]["protocolVersion"])
            self.assertEqual({"tools": {}}, body["result"]["capabilities"])
            self.assertNotIn("resultType", body["result"])

    def test_tools_are_listed_to_both_eras_with_their_annotations(self):
        modern = self.modern("tools/list")[1]["result"]
        legacy = self.legacy("tools/list")[1]["result"]

        self.assertEqual("complete", modern["resultType"])
        self.assertIn("ttlMs", modern)
        self.assertNotIn("resultType", legacy)
        self.assertEqual(modern["tools"], legacy["tools"])
        self.assertEqual(14, len(modern["tools"]))

        for tool in modern["tools"]:
            hints = tool["annotations"]

            for hint in ("readOnlyHint", "destructiveHint", "openWorldHint",
                         "idempotentHint"):
                self.assertIsInstance(hints[hint], bool, (tool["name"], hint))

            self.assertTrue(tool["title"])
            self.assertEqual("object", tool["inputSchema"]["type"])

    def test_annotations_say_what_each_tool_does(self):
        hints = {tool["name"]: tool["annotations"] for tool in bridge_module.TOOLS}
        readers = {"wait", "read_output", "list_sessions", "tool_results",
                   "transcript", "result", "trace", "model_turns",
                   "supervisor_status"}

        for name in readers:
            self.assertTrue(hints[name]["readOnlyHint"], name)
            self.assertFalse(hints[name]["destructiveHint"], name)
            self.assertFalse(hints[name]["openWorldHint"], name)

        # A turn edits and deletes files, runs commands and reaches the web,
        # and the message may be the approval that lets it.

        self.assertEqual({"readOnlyHint": False, "destructiveHint": True,
                          "idempotentHint": False, "openWorldHint": True},
                         hints["send"])

        for name in ("interrupt", "stop_session"):
            self.assertFalse(hints[name]["readOnlyHint"], name)
            self.assertTrue(hints[name]["destructiveHint"], name)

        self.assertFalse(hints["start_session"]["readOnlyHint"])
        self.assertFalse(hints["start_session"]["idempotentHint"])

        # Starting the local supervisor is a process launch, like
        # start_session: neither read-only nor idempotent.

        self.assertFalse(hints["supervisor_start"]["readOnlyHint"])
        self.assertFalse(hints["supervisor_start"]["idempotentHint"])
        self.assertFalse(hints["supervisor_start"]["openWorldHint"])

    def test_a_tool_call_runs_in_both_eras(self):
        status, body, _ = self.modern("tools/call", {"name": "list_sessions",
                                                     "arguments": {}})

        self.assertEqual(200, status)
        self.assertEqual("complete", body["result"]["resultType"])
        self.assertFalse(body["result"]["isError"])

        status, body, _ = self.legacy("tools/call", {"name": "start_session",
                                                     "arguments": {}})
        started = json.loads(body["result"]["content"][0]["text"])

        self.assertEqual("idle", started["state"])
        self.assertNotIn("resultType", body["result"])

    def test_an_unsupported_version_is_named_with_the_supported_ones(self):
        status, body, _ = self.modern("tools/list", version="1900-01-01")

        self.assertEqual(400, status)
        self.assertEqual(-32022, body["error"]["code"])
        self.assertEqual("1900-01-01", body["error"]["data"]["requested"])
        self.assertIn(MODERN, body["error"]["data"]["supported"])

        status, body, _ = self.legacy("tools/list", version="1900-01-01")

        self.assertEqual((400, -32022), (status, body["error"]["code"]))

    def test_headers_that_contradict_the_body_are_refused(self):
        for headers in ({"MCP-Protocol-Version": "2025-11-25"},
                        {"Mcp-Method": "tools/call"}):
            status, body, _ = self.modern("tools/list", headers=headers)

            self.assertEqual((400, -32020), (status, body["error"]["code"]), headers)

        status, body, _ = self.modern("tools/call", {"name": "list_sessions"},
                                      headers={"Mcp-Name": "send"})

        self.assertEqual((400, -32020), (status, body["error"]["code"]))

    def test_a_base64_mcp_name_is_decoded_before_comparison(self):
        encoded = "=?base64?" + base64.b64encode(b"list_sessions").decode() + "?="
        status, _, _ = self.modern("tools/call", {"name": "list_sessions"},
                                   headers={"Mcp-Name": encoded})

        self.assertEqual(200, status)

    def test_an_unknown_method_is_404_to_a_modern_client_only(self):
        status, body, _ = self.modern("resources/list")

        self.assertEqual((404, -32601), (status, body["error"]["code"]))

        status, body, _ = self.legacy("resources/list")

        self.assertEqual((200, -32601), (status, body["error"]["code"]))

    def test_an_unknown_tool_is_invalid_params(self):
        status, body, _ = self.modern("tools/call", {"name": "rm_rf", "arguments": {}})

        self.assertEqual((200, -32602), (status, body["error"]["code"]))

    def test_malformed_requests_get_http_errors(self):
        status, body, _ = self.http(None, raw=b"{not json")

        self.assertEqual((400, -32700), (status, body["error"]["code"]))
        self.assertEqual(415, self.http(None, {"Content-Type": "text/plain"},
                                        raw=b"{}")[0])
        self.assertEqual(406, self.http({"jsonrpc": "2.0", "id": 1, "method": "ping"},
                                        {"Accept": "text/html"})[0])

        status, body, _ = self.http([{"jsonrpc": "2.0", "id": 1, "method": "ping"}],
                                    {"MCP-Protocol-Version": MODERN})

        self.assertEqual(400, status)

    def test_a_2025_03_26_batch_is_still_answered(self):
        status, body, _ = self.http(
            [{"jsonrpc": "2.0", "id": 1, "method": "ping"},
             {"jsonrpc": "2.0", "method": "notifications/initialized"}])

        self.assertEqual(200, status)
        self.assertEqual([{"jsonrpc": "2.0", "id": 1, "result": {}}], body)

    def test_get_and_delete_are_not_allowed(self):
        for method in ("GET", "DELETE"):
            status, _, headers = self.http(None, method=method)

            self.assertEqual(405, status)
            self.assertEqual("POST", headers["Allow"])

    def test_a_foreign_origin_is_refused(self):
        call = {"jsonrpc": "2.0", "id": 1, "method": "tools/list"}

        self.assertEqual(403, self.http(call, {"Origin": "https://evil.example"})[0])
        self.assertEqual(200, self.http(call, {"Origin": "https://chatgpt.com"})[0])

    def test_the_log_names_the_exchange_and_nothing_secret(self):
        self.modern("tools/list")
        self.modern("tools/call", {"name": "start_session",
                                   "arguments": {"cwd": "/hidden-argument"}},
                    headers={"Authorization": "Bearer header-secret"})
        log = self.log.getvalue()

        self.assertIn("method=tools/list", log)
        self.assertIn(f"version={MODERN}", log)
        self.assertIn("tools=14", log)
        self.assertIn("tool=start_session", log)
        self.assertIn("client=test/1", log)

        for secret in ("s3cret", "header-secret", "/hidden-argument", "Bearer"):
            self.assertNotIn(secret, log)


class TokenTest(unittest.TestCase):
    def test_the_token_is_private_and_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bridge" / "token"
            first = bridge_module.load_token(path)

            self.assertEqual(first, bridge_module.load_token(path))
            self.assertEqual(0o600, os.stat(path).st_mode & 0o777)


if __name__ == "__main__":
    unittest.main()
