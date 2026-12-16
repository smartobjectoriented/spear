# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Offline tests for the host-only browser POC."""

import collections
import collections
import contextlib
import io
import threading
import unittest

import playwright_mcp_poc as poc

URL = "http://127.0.0.1:12345/poc/testnonce"
NONCE = "testnonce"
READY = URL + '\nSPEAR READY ' + NONCE + '\n- button "SPEAR action ' + NONCE + '" [ref=e2]'
DONE = URL + '\nSPEAR CLICK OK ' + NONCE


class FakeMcp:
    def __init__(self, clicked, snapshot=READY, argument="target", acknowledge=True):
        self.clicked = clicked
        self.snapshot = snapshot
        self.argument = argument
        self.acknowledge = acknowledge
        self.calls = []

    def initialize(self):
        return {"browser_snapshot": {}, "browser_click": {"inputSchema": {
            "properties": {self.argument: {}, "element": {}}}}}

    def call(self, name, args):
        self.calls.append((name, args))
        if name == "browser_click":
            if self.acknowledge:
                self.clicked.set()
            return ""
        return DONE if self.clicked.is_set() else self.snapshot


class Tests(unittest.TestCase):
    def run_exercise(self, mcp, event):
        with contextlib.redirect_stdout(io.StringIO()):
            poc.exercise(mcp, URL, NONCE, event)

    def test_target_and_ref(self):
        for arg, value in (("target", "#spear-poc-button"), ("ref", "e2")):
            with self.subTest(arg=arg):
                clicked = threading.Event()
                mcp = FakeMcp(clicked, argument=arg)
                self.run_exercise(mcp, clicked)
                self.assertEqual([name for name, _ in mcp.calls],
                                 ["browser_snapshot", "browser_click", "browser_snapshot"])
                self.assertEqual(mcp.calls[1][1][arg], value)

    def test_wrong_tab(self):
        clicked = threading.Event()
        mcp = FakeMcp(clicked, snapshot="Other tab: private contents")
        with self.assertRaisesRegex(poc.PocError, "no click performed"):
            self.run_exercise(mcp, clicked)
        self.assertEqual(mcp.calls, [("browser_snapshot", {})])
        self.assertFalse(clicked.is_set())

    def test_wrong_protocol(self):
        mcp = poc.Mcp.__new__(poc.Mcp)
        mcp.request = lambda *a: {"protocolVersion": "2024-11-05"}
        with self.assertRaisesRegex(poc.PocError, "Incompatible"):
            mcp.initialize()

    def test_initialize_and_pagination(self):
        mcp = poc.Mcp.__new__(poc.Mcp)
        calls = []
        replies = iter([{"protocolVersion": poc.PROTOCOL},
                        {"tools": [{"name": "browser_snapshot"}], "nextCursor": "next"},
                        {"tools": [{"name": "browser_click"}]}])
        def request(method, params):
            calls.append((method, params))
            return next(replies)
        mcp.request = request
        mcp.send = lambda message: calls.append((message["method"], None))
        self.assertEqual(set(mcp.initialize()), {"browser_snapshot", "browser_click"})
        self.assertEqual([x[0] for x in calls], ["initialize", "notifications/initialized",
                                                 "tools/list", "tools/list"])
        self.assertEqual(calls[0][1]["protocolVersion"], poc.PROTOCOL)
        self.assertEqual(calls[-1][1], {"cursor": "next"})

    def test_tool_allowlist(self):
        mcp = poc.Mcp.__new__(poc.Mcp)
        with self.assertRaisesRegex(poc.PocError, "outside POC allowlist"):
            mcp.call("browser_run_code_unsafe", {})

    def test_stderr_tail_redaction(self):
        tail = collections.deque(maxlen=20)
        data = (b"private page text and token SECRET_SENTINEL\n" * 25
                + b"npm error code EACCES: SECRET_SENTINEL\n")
        poc.read_stderr(io.BytesIO(data), tail)
        self.assertEqual(len(tail), 20)
        self.assertEqual(tail[-1], "EACCES")
        self.assertTrue(all(line == "[stderr detail withheld]" for line in list(tail)[:-1]))
        self.assertNotIn("SECRET_SENTINEL", " ".join(tail))

    def test_stderr_oversized_line(self):
        tail = collections.deque(maxlen=20)
        data = b"x" * 8193 + b"SECRET_SENTINEL EACCES\nconnection refused\n"
        poc.read_stderr(io.BytesIO(data), tail)
        self.assertEqual(list(tail), ["[oversized stderr detail withheld]", "Connection refused"])


if __name__ == "__main__":
    unittest.main()