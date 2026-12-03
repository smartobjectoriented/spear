"""The ChatGPT bridge: the session it drives, and what it reads back."""

from __future__ import annotations

import json
import os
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

from cli import chatgpt_bridge as bridge_module  # noqa: E402
from runtime.result_store import ResultStore  # noqa: E402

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


class TokenTest(unittest.TestCase):
    def test_the_token_is_private_and_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bridge" / "token"
            first = bridge_module.load_token(path)

            self.assertEqual(first, bridge_module.load_token(path))
            self.assertEqual(0o600, os.stat(path).st_mode & 0o777)


if __name__ == "__main__":
    unittest.main()
