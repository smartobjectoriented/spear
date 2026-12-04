"""spear-connect watch: a session ChatGPT drives, followed from a terminal."""

from __future__ import annotations

import io
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from cli import bridge_watch  # noqa: E402
from cli import chatgpt_bridge as bridge_module  # noqa: E402
from tests.test_chatgpt_bridge import FAKE_CHAT  # noqa: E402

TOKEN = "s3cret-watch-token"


def plain(text):
    return bridge_module._ANSI.sub("", text)


class WatchTest(unittest.TestCase):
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

    def watch(self, session=None, **options):
        out = io.StringIO()
        code = bridge_watch.watch(self.client, self.state, session, out=out,
                                  sleep=lambda seconds: None, **options)
        return code, plain(out.getvalue())

    def test_no_session_is_waited_for(self):
        code, out = self.watch(once=True)

        self.assertEqual(0, code)
        self.assertIn("no bridge session is running: waiting for one", out)

    def test_the_newest_running_session_is_followed(self):
        first = self.bridge.call("start_session", {})["session"]
        second = self.bridge.call("start_session", {})["session"]
        self.bridge.call("stop_session", {"session": second})

        _, out = self.watch(once=True)

        self.assertIn(f"following {first}", out)
        self.assertNotIn(second, out)

    def test_prompts_come_before_the_output_they_caused(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "hello"})
        self.bridge.call("send", {"session": session, "message": "two\nlines"})

        _, out = self.watch(session, once=True, tail=-1)

        self.assertLess(out.index("▶ prompt: hello"), out.index("got 1 line(s): hello"))
        self.assertLess(out.index("got 1 line(s): hello"), out.index("▶ prompt: two\nlines"))
        self.assertLess(out.index("▶ prompt: two"), out.index("got 2 line(s): two|lines"))
        self.assertIn(f"── {session}: idle ──", out)

    def test_an_answer_mid_turn_is_labelled_as_one(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "ask", "wait_seconds": 1})
        self.bridge.call("send", {"session": session, "message": "y"})

        _, out = self.watch(session, once=True, tail=-1)

        self.assertIn("▶ answer: y", out)
        self.assertLess(out.index("approve?"), out.index("▶ answer: y"))

    def test_an_explicit_session_is_followed_to_its_end(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "bye"})
        self.bridge.call("stop_session", {"session": session})

        code, out = self.watch(session)

        self.assertEqual(0, code)
        self.assertIn("got 1 line(s): bye", out)
        self.assertIn(f"{session}: exited", out)

    def test_watching_changes_nothing(self):
        session = self.bridge.call("start_session", {})["session"]
        self.bridge.call("send", {"session": session, "message": "hello"})
        directory = self.state / "bridge" / "sessions" / session
        before = {path.name: path.read_bytes() for path in directory.iterdir()}
        sent = self.bridge.sessions[session].sent

        self.watch(session, once=True, tail=-1)
        self.watch(once=True)

        self.assertEqual(before, {path.name: path.read_bytes() for path in directory.iterdir()})
        self.assertEqual(sent, self.bridge.sessions[session].sent)

    def test_the_token_never_reaches_the_output(self):
        self.bridge.call("start_session", {})
        _, out = self.watch(once=True, tail=-1)
        wrong = bridge_watch.Client(self.url, "not-the-token")

        with self.assertRaises(bridge_watch.WatchError) as raised:
            wrong.call("list_sessions", {})

        self.assertNotIn(TOKEN, out)
        self.assertNotIn("not-the-token", str(raised.exception))
        self.assertIn("401", str(raised.exception))

    def test_an_unknown_session_is_an_error_not_a_wait(self):
        with self.assertRaises(bridge_watch.WatchError):
            self.watch("0123456789ab", once=True)


class CommandLine(unittest.TestCase):
    def test_no_bridge_is_said_plainly(self):
        with tempfile.TemporaryDirectory() as state:
            (Path(state) / "bridge").mkdir()
            (Path(state) / "bridge" / "token").write_text(TOKEN)
            done = subprocess.run(
                [sys.executable, str(ROOT / "cli" / "bridge_watch.py"), "--once",
                 "--state-dir", state, "--url", "http://127.0.0.1:9/mcp"],
                capture_output=True, text=True, timeout=30,
                env={**os.environ, "SPEAR_BRIDGE_TOKEN": ""})

        self.assertEqual(1, done.returncode)
        self.assertIn("no bridge at", done.stderr)
        self.assertNotIn(TOKEN, done.stderr + done.stdout)

    def test_spear_connect_hands_watch_to_the_checkout_s_watcher(self):
        script = (ROOT.parent / "docker" / "spear-connect").read_text()

        self.assertIn('exec "$PY" "$SRC/client/cli/bridge_watch.py"', script)
        self.assertIn("spear-connect watch [SESSION_ID]", script)

    def test_ctrl_c_ends_only_the_watcher(self):
        with tempfile.TemporaryDirectory() as state:
            (Path(state) / "bridge").mkdir()
            (Path(state) / "bridge" / "token").write_text(TOKEN)

            def interrupted(*args, **kwargs):
                raise KeyboardInterrupt

            original = bridge_watch.watch
            bridge_watch.watch = interrupted

            try:
                code = bridge_watch.main(["--state-dir", state])
            finally:
                bridge_watch.watch = original

        self.assertEqual(130, code)


if __name__ == "__main__":
    unittest.main()
