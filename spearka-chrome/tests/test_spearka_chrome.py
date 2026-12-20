#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Targeted offline tests for the spearka-chrome gateway.

Deliberately small: allowlist and required types/URL rules, the
filtered tool schema (no filename), incompatible protocol and pre-init
refusal. One in-memory MCP handshake with a FakeBackend of direct
methods -- no subprocesses, no sleeping backends, no network.
"""

import ast
import json
import os
import sys
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, ROOT)

from host import gateway as gw  # noqa: E402


def upstream_fixtures():
    """A minimal upstream tools/list with mirror-schema tools plus one
    tool carrying a forbidden file parameter."""
    return [
        {"name": "browser_snapshot",
         "inputSchema": {"type": "object", "properties": {
             "target": {"type": "string"},
             "depth": {"type": "integer"},
             "boxes": {"type": "boolean"}}}},
        {"name": "browser_navigate",
         "inputSchema": {"type": "object",
                         "properties": {"url": {"type": "string"}},
                         "required": ["url"]}},
        {"name": "browser_wait_for",
         "inputSchema": {"type": "object",
                         "properties": {"time": {"type": "number"}}}},
        {"name": "browser_snapshot_extra",
         "inputSchema": {"type": "object", "properties": {
             "target": {"type": "string"}, "filename": {"type": "string"}}}},
        {"name": "browser_tabs",
         "inputSchema": {"type": "object",
                         "properties": {"action": {"type": "string"}}}},
    ]


class FakeBackend:
    """Direct-method stand-in for BackendSession; records calls."""

    def __init__(self, tools=upstream_fixtures(), protocol=gw.PROTOCOL):
        self.tools = tools
        self.protocol = protocol
        self.calls = []

    def request(self, method, params, timeout):
        self.calls.append((method, params))
        if method == "initialize":
            return {"jsonrpc": "2.0", "id": params.get("_id", 1),
                    "result": {"protocolVersion": self.protocol}}
        if method == "tools/list":
            return {"result": {"tools": self.tools}}
        if method == "tools/call":
            return {"result": {"content": [{"type": "text",
                                            "text": "ok"}],
                               "isError": False}}
        return {"result": {}}

    def notify(self, method, params=None):
        self.calls.append((method, params))


class Sink:
    """Collects _send payloads from a Gateway under test."""

    def __init__(self):
        self.messages = []

    def __call__(self, conn, message):
        self.messages.append(message)


def make_gateway(backend=None):
    gateway = gw.Gateway()
    sink = Sink()
    gateway._send = sink
    gateway.backend = backend
    gateway._initialized = backend is not None
    if backend is not None:
        gateway._admitted = set()
    return gateway, sink


def make_fresh_gateway(backend=None):
    """A gateway that has NOT completed initialize: pre-init refusal."""
    gateway, sink = make_gateway(None)
    gateway.backend = backend
    gateway._initialized = False
    gateway._admitted = set()
    return gateway, sink


class TestAllowlist(unittest.TestCase):
    def test_required_argument_shapes(self):
        # press_key: key only. select_option: target+values.
        self.assertEqual(gw.ALLOWED_TOOLS["browser_press_key"]["props"],
                         {"key": gw.S})
        self.assertEqual(
            gw.ALLOWED_TOOLS["browser_select_option"]["required"],
            ("target", "values"))
        self.assertEqual(
            gw.ALLOWED_TOOLS["browser_mouse_wheel"]["required"],
            ("deltaX", "deltaY"))
        # wait_for time is bounded 0..30.
        self.assertEqual(gw.MAX_WAIT, 30.0)

    def test_wait_for_time_bounds(self):
        self.assertIsNone(gw.validate_arguments("browser_wait_for",
                                                {"time": 0}))
        self.assertIsNone(gw.validate_arguments("browser_wait_for",
                                                {"time": 30}))
        self.assertIsNotNone(gw.validate_arguments("browser_wait_for",
                                                   {"time": 31}))
        self.assertIsNotNone(gw.validate_arguments("browser_wait_for",
                                                   {"time": -1}))
        self.assertIsNotNone(gw.validate_arguments("browser_wait_for",
                                                   {"text": "x"}))

    def test_press_key_rejects_target(self):
        self.assertIsNotNone(gw.validate_arguments(
            "browser_press_key", {"key": "Enter", "target": "t"}))

    def test_wheel_requires_both_deltas(self):
        self.assertIsNotNone(gw.validate_arguments(
            "browser_mouse_wheel", {"deltaY": 10}))
        self.assertIsNone(gw.validate_arguments(
            "browser_mouse_wheel", {"deltaX": 10, "deltaY": 10}))

    def test_snapshot_depth_number_or_int(self):
        for depth in (3, 3.5):
            self.assertIsNone(gw.validate_arguments(
                "browser_snapshot", {"depth": depth}))
        for depth in (0, -2, "3", True, 1e12):
            self.assertIsNotNone(gw.validate_arguments(
                "browser_snapshot", {"depth": depth}), depth)
        # JSON cannot carry NaN/Infinity; a huge value exceeds the cap.
        self.assertIsNotNone(gw.validate_arguments(
            "browser_snapshot", {"depth": 51}))

    def test_url_policy(self):
        self.assertIsNone(gw.validate_arguments(
            "browser_navigate", {"url": "https://example.org/x"}))
        for url in ("file:///etc/passwd", "data:text/html,x",
                    "chrome://settings", "javascript:alert(1)",
                    "https://user:pass@example.org/", "https://",
                    "https:///path"):
            self.assertIsNotNone(gw.validate_arguments(
                "browser_navigate", {"url": url}), url)

    def test_file_params_never_allowed(self):
        for arguments in ({"path": "/tmp/x"}, {"filename": "f"},
                          {"file": "f"}, {"output": "o"}):
            self.assertIsNotNone(gw.validate_arguments(
                "browser_snapshot", arguments))
        self.assertIsNotNone(gw.validate_arguments(
            "browser_navigate", {"url": "https://example.org/",
                                 "saveAs": "f"}))

    def test_denied_tools(self):
        for name in ("browser_tabs", "browser_run_code_unsafe",
                     "browser_file_upload", "browser_download",
                     "browser_evaluate", "browser_cookie",
                     "unknown_tool"):
            self.assertNotIn(name, gw.ALLOWED_TOOLS)
            self.assertIsNotNone(gw.validate_arguments(name, {}))

    def test_read_classification_conservative(self):
        self.assertEqual(set(gw.READ_ONLY_TOOLS),
                         {"browser_snapshot", "browser_scroll_to", "browser_history",
                          "browser_downloads"})


class TestFilteredSchema(unittest.TestCase):
    def test_schema_built_from_whitelist_only(self):
        schema = gw.filtered_input_schema("browser_navigate")
        self.assertFalse(schema["additionalProperties"])
        self.assertEqual(schema["required"], ["url"])
        self.assertEqual(set(schema["properties"]), {"url"})

    def test_no_filename_in_any_admitted_schema(self):
        for name in gw.ALLOWED_TOOLS:
            schema = gw.filtered_input_schema(name)
            props = json.dumps(schema["properties"])
            self.assertNotIn("filename", props, name)
            self.assertNotIn('"path"', props, name)
            self.assertFalse(schema["additionalProperties"])

    def test_depth_schema_accepts_number_or_integer(self):
        schema = gw.filtered_input_schema("browser_snapshot")
        self.assertEqual(sorted(schema["properties"]["depth"]["type"]),
                         ["integer", "number"])

    def test_tools_list_filters_and_rewrites_schemas(self):
        backend = FakeBackend()
        gateway, sink = make_gateway(backend)
        gateway._list_backend_tools = lambda: backend.tools
        gateway.handle_request(None, {"jsonrpc": "2.0", "id": 1,
                                      "method": "tools/list"})
        result = sink.messages[-1]["result"]
        names = {t["name"] for t in result["tools"]}
        self.assertIn("browser_snapshot", names)
        self.assertIn("browser_navigate", names)
        self.assertNotIn("browser_tabs", names)
        for tool in result["tools"]:
            self.assertFalse(tool["inputSchema"]["additionalProperties"])
            self.assertNotIn("filename",
                             json.dumps(tool["inputSchema"]))
        # Admitted set is cached for tools/call gating.
        self.assertEqual(gateway._admitted,
                         {"browser_snapshot", "browser_navigate",
                          "browser_wait_for"})

    def test_call_not_admitted_by_tools_list_is_rejected(self):
        # Initialized session (backend live), but tools/list was never
        # called: nothing is admitted yet.
        gateway, sink = make_gateway(FakeBackend())
        gateway._admitted = set()
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 2, "method": "tools/call",
            "params": {"name": "browser_snapshot", "arguments": {}}})
        self.assertIn("error", sink.messages[-1])
        self.assertIn("not admitted", sink.messages[-1]["error"]["message"])


class TestProtocolGating(unittest.TestCase):
    def test_wrong_protocol_fails_before_backend(self):
        gateway, sink = make_gateway(None)
        gateway._start_backend = mock.Mock()
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": "2024-11-05"}})
        self.assertIn("error", sink.messages[-1])
        gateway._start_backend.assert_not_called()

    def test_pre_init_refuses_tools_and_resources(self):
        gateway, sink = make_gateway(None)
        gateway._start_backend = mock.Mock()
        for method in ("tools/list", "tools/call", "resources/list",
                       "prompts/list", "ping"):
            gateway.handle_request(None, {"jsonrpc": "2.0", "id": 3,
                                          "method": method})
            self.assertIn("error", sink.messages[-1], method)
        gateway._start_backend.assert_not_called()

    def test_missing_jsonrpc_version_rejected(self):
        gateway, sink = make_gateway(FakeBackend())
        gateway.handle_request(None, {"id": 1, "method": "ping"})
        self.assertIn("error", sink.messages[-1])

    def test_backend_protocol_mismatch_no_raw_body(self):
        # initialize() must reject a mismatched version without echoing
        # the backend's value into the error text. The mismatched reply
        # is pre-seeded into the reader's pending buffer, so no real fd
        # is needed.
        session = gw.BackendSession.__new__(gw.BackendSession)
        session._next_id = 1
        # The reply must carry the request id the session will send (1).
        session._pending = (b'{"jsonrpc": "2.0", "id": 1, '
                            b'"result": {"protocolVersion": "1996-01-01"}}\n')

        class _Stdin:
            def write(self, data):
                pass

            def flush(self):
                pass

        class _Stdout:
            def fileno(self):
                return -1

        session.proc = type("P", (), {"stdin": _Stdin(),
                                      "stdout": _Stdout()})()
        with self.assertRaises(gw.GatewayError) as ctx:
            session.initialize()
        self.assertIn("protocol mismatch", str(ctx.exception))
        self.assertNotIn("1996", str(ctx.exception))


class TestInMemoryHandshake(unittest.TestCase):
    def test_initialize_list_call_roundtrip(self):
        backend = FakeBackend()
        # Start uninitialized: initialize must be the first accepted call.
        gateway, sink = make_fresh_gateway(backend)
        gateway._start_backend = lambda: setattr(gateway, "backend", backend)
        # initialize -> tools/list -> tools/call, all through the
        # whitelist gate.
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": gw.PROTOCOL,
                       "capabilities": {}}})
        self.assertIn("result", sink.messages[-1])
        self.assertFalse(gateway._initialized)
        gateway.handle_request(None, {"jsonrpc": "2.0", "method": "notifications/initialized"})
        self.assertTrue(gateway._initialized)
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        self.assertIn("result", sink.messages[-1])
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 3, "method": "tools/call",
            "params": {"name": "browser_snapshot",
                       "arguments": {"boxes": True}}})
        last = sink.messages[-1]
        self.assertIn("result", last)
        forwarded = [m for m in backend.calls if m[0] == "tools/call"]
        self.assertEqual(len(forwarded), 1)
        # A denied tool never reaches the backend even by name.
        gateway.handle_request(None, {
            "jsonrpc": "2.0", "id": 4, "method": "tools/call",
            "params": {"name": "browser_tabs",
                       "arguments": {"action": "new"}}})
        self.assertIn("error", sink.messages[-1])
        self.assertEqual(len(backend.calls),
                         len(forwarded) + 1)  # unchanged since the list


class TestPythonSyntax(unittest.TestCase):
    def test_all_sources_parse(self):
        for root, _dirs, files in os.walk(ROOT):
            if "__pycache__" in root:
                continue
            for name in files:
                if name.endswith(".py"):
                    path = os.path.join(root, name)
                    with open(path, "rb") as handle:
                        ast.parse(handle.read(), filename=path)


if __name__ == "__main__":
    unittest.main()