"""spear-connect stats: one-shot, read-only, what the record actually keeps."""

from __future__ import annotations

import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import bridge_stats  # noqa: E402
from bridge import bridge_watch  # noqa: E402
from bridge import chatgpt_bridge as bridge_module  # noqa: E402
from tests.test_chatgpt_bridge import FAKE_CHAT  # noqa: E402

TOKEN = "s3cret-stats-token"


class StatsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        (base / "work").mkdir()
        self.state = base / "state"
        (self.state / "bridge").mkdir(parents=True)
        (self.state / "bridge" / "token").write_text(TOKEN + "\n")
        self.bridge = bridge_module.Bridge(
            launcher=launcher, roots=[base / "work"], state_dir=self.state,
            log_root=self.state / "bridge" / "sessions")
        self.server = ThreadingHTTPServer(
            ("127.0.0.1", 0), bridge_module.make_handler(self.bridge, TOKEN))
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}/mcp"
        self.stderr, sys.stderr = sys.stderr, io.StringIO()
        self.client = bridge_watch.Client(self.url, bridge_watch.load_token(self.state))

    def tearDown(self):
        sys.stderr = self.stderr
        self.server.shutdown()
        self.server.server_close()
        self.bridge.close()
        self.tmp.cleanup()

    def run_stats(self, session=None):
        out = io.StringIO()
        code = bridge_stats.stats(self.client, session, out=out)
        return code, out.getvalue()

    def record_audit(self, name="sess1", trajectory=None):
        directory = self.state / "audit" / "sessions" / name
        directory.mkdir(parents=True)
        (directory / "snapshot.json").write_text(json.dumps({
            "session_id": name, "task_id": name, "conversation": [],
            "trajectory": trajectory or []}))

    def test_the_newest_running_session_is_selected(self):
        first = self.bridge.call("start_session", {})["session"]
        second = self.bridge.call("start_session", {})["session"]
        self.bridge.call("stop_session", {"session": second})

        _, out = self.run_stats()

        self.assertIn(f"session   {first}", out)
        self.assertNotIn(f"session   {second}", out)

    def test_the_newest_available_when_none_is_running(self):
        first = self.bridge.call("start_session", {})["session"]
        second = self.bridge.call("start_session", {})["session"]
        # Set the recorded starts apart: the state says the newer one.
        self.bridge.sessions[first].started = time.time() - 3600
        self.bridge.sessions[second].started = time.time() - 60
        self.bridge.call("stop_session", {"session": first})
        self.bridge.call("stop_session", {"session": second})

        _, out = self.run_stats()

        self.assertIn(f"session   {second}", out)
        self.assertIn(f"elapsed   {bridge_stats.UNAVAILABLE}", out)

    def test_a_named_session_is_shown(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "hello"})

        code, out = self.run_stats(session)

        self.assertEqual(0, code)
        self.assertIn(f"session   {session}", out)
        self.assertIn("messages  1 sent", out)
        self.assertIn("since the start", out)

    def test_an_unknown_session_is_an_error_not_a_selection(self):
        with self.assertRaises(bridge_stats.StatsError):
            self.run_stats("0123456789ab")

    def test_no_session_is_an_error(self):
        with self.assertRaises(bridge_stats.StatsError):
            self.run_stats()

    def test_tool_calls_are_counted_by_recorded_status(self):
        session = self.bridge.call("start_session", {})["session"]
        self.record_audit(trajectory=[
            {"tool": "bash", "arguments": {"command": "make"}, "result": "ok",
             "status": "ok", "action_id": "a1", "result_reference": None},
            {"tool": "bash", "arguments": {"command": "make test"}, "result": "ok",
             "status": "ok", "action_id": "a2", "result_reference": None},
            {"tool": "bash", "arguments": {"command": "bad"}, "result": "no",
             "status": "error", "action_id": "a3", "result_reference": None},
            {"tool": "read", "arguments": {"path": "x"}, "result": "small"},
        ])

        _, out = self.run_stats(session)

        self.assertIn("tool calls  4 recorded: 2 ok, 1 error, 1 no status recorded", out)

    def test_without_a_recorded_audit_the_count_is_unavailable(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "hello"})

        _, out = self.run_stats(session)

        self.assertIn(f"messages  1 sent", out)
        self.assertIn(f"tool calls  {bridge_stats.UNAVAILABLE}", out)

    def test_a_recorded_audit_without_calls_says_zero(self):
        session = self.bridge.call("start_session", {})["session"]
        self.record_audit(trajectory=[])

        _, out = self.run_stats(session)

        self.assertIn("tool calls  0 recorded", out)

    def test_stats_changes_nothing(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "hello"})
        self.record_audit()
        directory = self.state / "bridge" / "sessions" / session
        before = {path.name: path.read_bytes() for path in directory.iterdir()}
        sent = self.bridge.sessions[session].sent

        self.run_stats(session)
        self.run_stats()

        self.assertEqual(before, {path.name: path.read_bytes() for path in directory.iterdir()})
        self.assertEqual(sent, self.bridge.sessions[session].sent)


class CommandLine(unittest.TestCase):
    def test_no_bridge_is_said_plainly(self):
        with tempfile.TemporaryDirectory() as state:
            (Path(state) / "bridge").mkdir()
            (Path(state) / "bridge" / "token").write_text(TOKEN)
            done = subprocess.run(
                [sys.executable, str(ROOT / "cli" / "bridge_stats.py"),
                 "--state-dir", state, "--url", "http://127.0.0.1:9/mcp"],
                capture_output=True, text=True, timeout=30,
                env={**os.environ, "SPEAR_BRIDGE_TOKEN": ""})

        self.assertEqual(1, done.returncode)
        self.assertIn("no bridge at", done.stderr)
        self.assertNotIn(TOKEN, done.stderr + done.stdout)

    def test_an_invalid_session_id_is_a_usage_error(self):
        with tempfile.TemporaryDirectory() as state:
            (Path(state) / "bridge").mkdir()
            (Path(state) / "bridge" / "token").write_text(TOKEN)

            with self.assertRaises(SystemExit):
                bridge_stats.main(["not an id", "--state-dir", state])


if __name__ == "__main__":
    unittest.main()
