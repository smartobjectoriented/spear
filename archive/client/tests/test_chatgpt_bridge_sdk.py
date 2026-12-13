"""The bridge against the official MCP Python SDK (2.x), in every era it speaks.

SPEAR does not depend on the SDK: this runs only where it is installed, with
the bridge started as its own process under SPEAR's interpreter, as the
operator starts it.

    python -m unittest tests.test_chatgpt_bridge_sdk   # with mcp>=2 importable
"""

from __future__ import annotations

import asyncio
import json
import os
import socket
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

try:
    from mcp import Client
except ImportError:
    Client = None

CLIENT_DIR = Path(__file__).resolve().parent.parent
SPEAR_PYTHON = os.environ.get("SPEAR_PYTHON") or str(CLIENT_DIR / "bin" / "python3")
TOKEN = "sdk-test-token"

FAKE_CHAT = textwrap.dedent(r'''
    import sys
    PROMPT = "\001\033[1m\002> \001\033[0m\002"
    while True:
        sys.stdout.write(PROMPT); sys.stdout.flush()
        line = sys.stdin.readline()
        if not line or line.strip() == "exit":
            break
        print("got: " + line.strip(), flush=True)
''')


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))

        return probe.getsockname()[1]


@unittest.skipIf(Client is None, "the MCP Python SDK (mcp>=2) is not installed")
class SdkInteropTest(unittest.TestCase):
    EXTRA_ARGS = ()

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        base = Path(cls.tmp.name)
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        (base / "work").mkdir()
        port = free_port()
        cls.url = f"http://127.0.0.1:{port}/mcp/{TOKEN}"
        cls.log = open(base / "bridge.log", "w+")
        cls.process = subprocess.Popen(
            [SPEAR_PYTHON, str(CLIENT_DIR / "cli" / "chatgpt_bridge.py"),
             "--port", str(port), "--root", str(base / "work"),
             "--state-dir", str(base / "state"), "--launcher", str(launcher),
             *cls.EXTRA_ARGS],
            env={**os.environ, "SPEAR_BRIDGE_TOKEN": TOKEN},
            stdout=cls.log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 15

        while time.monotonic() < deadline:
            try:
                urllib.request.urlopen(cls.url, timeout=1)
            except urllib.error.HTTPError:
                break
            except OSError:
                time.sleep(0.1)

    @classmethod
    def tearDownClass(cls):
        cls.process.terminate()
        cls.process.wait(15)
        cls.log.close()
        cls.tmp.cleanup()

    def bridge_log(self):
        self.log.seek(0)

        return self.log.read()

    async def exercise(self, mode):
        async with Client(self.url, mode=mode, raise_exceptions=True) as client:
            listed = await client.list_tools()
            started = await client.call_tool("start_session", {})
            session = json.loads(started.content[0].text)["session"]
            answer = await client.call_tool("send", {"session": session,
                                                     "message": "hello"})
            stopped = await client.call_tool("stop_session", {"session": session})

            return (client.protocol_version, listed.tools,
                    json.loads(answer.content[0].text),
                    json.loads(stopped.content[0].text))

    def check(self, mode, expected_version):
        version, tools, answer, stopped = asyncio.run(self.exercise(mode))

        self.assertEqual(expected_version, version)
        self.assertEqual(14, len(tools))

        for tool in tools:
            hints = tool.annotations

            self.assertIsNotNone(hints, tool.name)
            self.assertIsNotNone(hints.read_only_hint, tool.name)
            self.assertIsNotNone(hints.destructive_hint, tool.name)
            self.assertIsNotNone(hints.open_world_hint, tool.name)

        self.assertIn("got: hello", answer["output"])
        self.assertTrue(stopped["state"].startswith("exited"))

    def test_auto_mode_discovers_and_stays_modern(self):
        self.check("auto", "2026-07-28")
        self.assertIn("method=server/discover version=2026-07-28", self.bridge_log())

    def test_a_pinned_modern_version_works_without_a_probe(self):
        self.check("2026-07-28", "2026-07-28")

    def test_a_legacy_client_initializes(self):
        self.check("legacy", "2025-11-25")
        self.assertIn("era=legacy method=initialize", self.bridge_log())


class SdkInteropWithEventsTest(SdkInteropTest):
    """The same client, the bridge announcing events: the extension's
    capability is one an SDK client that does not use it accepts."""

    EXTRA_ARGS = ("--event-group", "supervision")

    def test_the_bridge_says_events_are_on(self):
        self.check("auto", "2026-07-28")
        self.assertIn("events     : supervision", self.bridge_log())


if __name__ == "__main__":
    unittest.main()
