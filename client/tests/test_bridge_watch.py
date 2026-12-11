"""spear-connect watch: a session ChatGPT drives, followed from a terminal."""

from __future__ import annotations

import io
import os
import re
import subprocess
import sys
import tempfile
import textwrap
import threading
import unittest
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import bridge_watch  # noqa: E402
from bridge import chatgpt_bridge as bridge_module  # noqa: E402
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

        self.assertIn('exec "$PY" "$SRC/client/bridge/bridge_watch.py"', script)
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


def screen(stream):
    """What a terminal shows for `stream`: \r returns, ESC[K erases, colours ignored."""
    stream = re.sub(r"\x1b\[[0-9;]*m", "", stream)
    lines, line, col = [], [], 0
    index = 0

    while index < len(stream):
        if stream.startswith("\x1b[K", index):
            del line[col:]
            index += 3
            continue

        char = stream[index]
        index += 1

        if char == "\r":
            col = 0
        elif char == "\n":
            lines.append("".join(line))
            line, col = [], 0
        else:
            if col < len(line):
                line[col] = char
            else:
                line.append(char)
            col += 1

    return lines, "".join(line)


SPIN = "\r\x1b[K\x1b[38;5;77m{glyph}\x1b[0m Thinking… \x1b[2m({elapsed}{tokens} · ctrl+c to interrupt)\x1b[0m"


def frame(glyph, elapsed, tokens=0):
    return SPIN.format(glyph=glyph, elapsed=elapsed,
                       tokens=f" · {tokens} tokens" if tokens else "")


class ScriptedBridge:
    """read_output over a raw console the test grows between polls, cleaned and
    paged by the bridge's own functions; each sleep plays the next chunk."""

    def __init__(self, chunks, failures=()):
        self.raw = ""
        self.chunks = list(chunks)
        self.failures = set(failures)
        self.calls = 0
        self.cursors = []
        self.state = "running"

    def step(self, seconds=0):
        if self.chunks:
            chunk = self.chunks.pop(0)

            if chunk is EXIT:
                self.state = "exited (0)"
            else:
                self.raw += chunk

    def call(self, name, arguments):
        self.calls += 1

        if self.calls in self.failures:
            raise bridge_watch.BridgeUnreachable("no bridge at loopback (refused)")

        text = bridge_module.clean(self.raw)

        if name == "list_sessions":
            return {"bridge_sessions": [{"session": "s1", "state": self.state, "cwd": "/w",
                                         "started": "t", "messages_sent": 1,
                                         "console_chars": len(text)}]}

        if name == "read_output":
            self.cursors.append(arguments["cursor"])
            body, end, more = bridge_module.page(text, arguments["cursor"],
                                                 arguments["max_chars"])
            return {"output": body, "cursor": end, "more": more, "state": self.state}

        if name == "transcript":
            return {"json": "[]", "cursor": 2, "more": False}

        raise bridge_watch.WatchError(name)


EXIT = object()


class StreamingConsole(unittest.TestCase):
    """One watcher, never restarted, across many consecutive updates."""

    def follow(self, chunks, live=True, failures=()):
        bridge = ScriptedBridge(chunks, failures)
        out = io.StringIO()

        with tempfile.TemporaryDirectory() as state:
            code = bridge_watch.watch(bridge, state, "s1", tail=-1, out=out,
                                      sleep=bridge.step, live=live, interval=0.01)

        return code, out.getvalue(), bridge

    def test_append_only_output_is_shown_once_in_order(self):
        code, out, _ = self.follow([f"line {index}\n" for index in range(6)] + [EXIT])
        lines, _ = screen(out)

        self.assertEqual(0, code)
        self.assertEqual([f"line {index}" for index in range(6)],
                         [line for line in lines if line.startswith("line")])

    def test_same_length_redraws_are_shown_live(self):
        glyphs = "·✢✳✶✻✽"
        chunks = ["> \n"] + [frame(glyph, "3s", 120) for glyph in glyphs] + [EXIT]
        _, out, _ = self.follow(chunks)

        for glyph in glyphs:
            self.assertIn(f"{glyph} Thinking… (3s · 120 tokens", out)

    def test_elapsed_time_and_tokens_advance_without_restarting(self):
        chunks = [frame("·", f"{seconds}s", seconds * 40) for seconds in range(8, 13)]
        _, out, _ = self.follow(chunks + [EXIT])

        for seconds in range(8, 13):
            self.assertIn(f"({seconds}s · {seconds * 40} tokens", out)

    def test_a_shorter_redraw_leaves_nothing_of_the_longer_one(self):
        chunks = [frame("·", "1m 59s", 12000), frame("·", "2m 0s", 9), EXIT]
        _, out, bridge = self.follow(chunks)
        lines, current = screen(out)

        self.assertNotIn("12000", current)
        self.assertNotIn("tokens", "".join(lines))
        self.assertEqual(sorted(bridge.cursors), bridge.cursors, "the cursor never goes back")

    def test_a_progress_line_that_completes_is_kept_once(self):
        chunks = ["> \n", frame("·", "1s", 5), frame("✢", "2s", 9),
                  "\r\x1b[K\x1b[2m  Thinking… 2s · 9 tokens\x1b[0m",
                  "\r\x1b[K⏺ Done. All tests pass.\n", "  ⎿  3 files\n", EXIT]
        _, out, _ = self.follow(chunks)
        lines, current = screen(out)

        self.assertEqual(1, lines.count("⏺ Done. All tests pass."))
        self.assertIn("  ⎿  3 files", lines)
        self.assertNotIn("Thinking", "".join(lines))
        self.assertEqual("", current.strip())

    def test_a_partial_line_is_completed_not_repeated(self):
        chunks = ["Ran 3 te", "sts in 0.1s", "\nOK\n", EXIT]
        _, out, _ = self.follow(chunks)
        lines, _ = screen(out)

        self.assertEqual(1, lines.count("Ran 3 tests in 0.1s"))
        self.assertIn("OK", lines)

    def test_off_a_terminal_progress_is_printed_as_lines_never_as_fragments(self):
        chunks = [frame("·", "1s", 5), frame("✢", "2s", 9), "\r\x1b[K⏺ Done.\n", EXIT]
        _, out, _ = self.follow(chunks, live=False)

        self.assertNotIn("\r", out)
        self.assertIn("… · Thinking… (1s · 5 tokens · ctrl+c to interrupt)", out)
        self.assertEqual(1, out.count("⏺ Done."))

    def test_a_bridge_that_stops_answering_is_waited_for(self):
        chunks = ["before\n", "during\n", "after\n", EXIT]
        code, out, _ = self.follow(chunks, failures={3, 4, 5})
        lines, _ = screen(out)

        self.assertEqual(0, code)
        self.assertEqual(1, out.count("retrying"))
        self.assertIn("the bridge answers again", out)
        self.assertEqual(["before", "during", "after"],
                         [line for line in lines if line in ("before", "during", "after")])

    def test_states_are_announced_as_they_change(self):
        _, out, _ = self.follow(["x\n", EXIT])

        self.assertIn("s1: running", out)
        self.assertIn("s1: exited (0)", out)

    def test_a_quiet_session_gets_a_heartbeat_off_a_terminal(self):
        times = iter(range(0, 1000, 20))
        bridge = ScriptedBridge(["> \n"] + [""] * 4 + [EXIT])
        out = io.StringIO()

        with tempfile.TemporaryDirectory() as state:
            follower = bridge_watch.Follower(bridge, "s1", state, out, -1, live=False,
                                             clock=lambda: next(times))

            for _ in range(5):
                follower.poll()
                bridge.step()

        self.assertIn("s1: running, no new output for", out.getvalue())


class LiveBridge(unittest.TestCase):
    """The real bridge and a console that redraws its line, watched continuously."""

    def test_a_running_spinner_is_followed_to_the_answer(self):
        spinner = textwrap.dedent(r"""
            import sys, time
            PROMPT = "\001\033[1m\002> \001\033[0m\002"
            sys.stdout.write(PROMPT); sys.stdout.flush()
            sys.stdin.readline()
            for i in range(25):
                sys.stdout.write("\r\x1b[K%s Thinking… (%ds · %d tokens)" % ("·✢✳✶"[i % 4], i // 10, i * 7))
                sys.stdout.flush(); time.sleep(0.05)
            sys.stdout.write("\r\x1b[K⏺ The answer.\n"); sys.stdout.flush()
            sys.stdout.write(PROMPT); sys.stdout.flush()
            sys.stdin.readline()
        """)
        with tempfile.TemporaryDirectory() as base:
            base = Path(base)
            launcher = base / "spin"
            launcher.write_text(f"#!{sys.executable}\n{spinner}")
            launcher.chmod(0o755)
            (base / "work").mkdir()
            live_bridge = bridge_module.Bridge(launcher=launcher, roots=[base / "work"],
                                               state_dir=base, log_root=base / "sessions")
            session = live_bridge.call("start_session", {})["session"]
            out = io.StringIO()
            watcher = threading.Thread(target=bridge_watch.watch, kwargs=dict(
                client=live_bridge, state_dir=base, session=session, tail=-1, out=out,
                live=True, interval=0.02), daemon=True)
            watcher.start()
            live_bridge.call("send", {"session": session, "message": "go"})
            live_bridge.call("stop_session", {"session": session})
            watcher.join(20)
            live_bridge.close()

        lines, _ = screen(out.getvalue())
        self.assertFalse(watcher.is_alive())
        self.assertEqual(1, lines.count("⏺ The answer."))
        self.assertGreater(len(set(re.findall(r"\((\d+s · \d+ tokens)\)", out.getvalue()))), 3)


if __name__ == "__main__":
    unittest.main()
