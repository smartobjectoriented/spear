#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""SPEARKA Chrome MCP filter.

Speaks newline-delimited JSON-RPC (MCP protocol 2025-06-18) to one client
and forwards only allowlisted tools, with validated arguments, to one
Playwright MCP backend child. The image installs this file as
/run/spearka-browser/filter.py; controller.py subclasses Gateway and
provides the backend.

Security model, in one paragraph: this gateway is a strict filter, not a
sandbox. It whitelists tool names and argument properties, rejects
everything else, and never forwards arbitrary MCP methods. Tab scope is
enforced by the Chrome extension and the operator's manual approval --
do not claim an independent origin sandbox here.

No shell is ever used, no page content or raw backend stderr is logged,
and the backend is never spawned before an approved initialize.
"""

import json
import os
import select
import subprocess
import time
from urllib.parse import urlsplit

PROTOCOL = "2025-06-18"
MAX_LINE = 1024 * 1024            # bounded messages, both directions
DEFAULT_TIMEOUT = 30.0            # list/ping and other routine requests
CALL_TIMEOUT = 120.0              # manual tab approval in the extension
MAX_TEXT = 4096                   # bounded text/keys typed into pages
MAX_COORD = 1_000_000.0           # finite, bounded mouse coordinates
MAX_URL = 2048
MAX_DEPTH = 50
MAX_WAIT = 30.0                   # browser_wait_for time is 0..30 seconds
MAX_LIST_PAGES = 10               # tools/list pagination guard

SERVER_INFO = {"name": "spearka-chrome-gateway", "version": "0.1.0"}


class GatewayError(Exception):
    """Fatal, fail-closed condition; the session is torn down."""


# --------------------------------------------------------------------------
# Tool whitelist. Pinned to the @playwright/mcp 0.0.86 input schemas; a tool
# is only exposed if the upstream advertises it AND its schema carries every
# property the gateway allows (compatible-schema check). Anything not listed
# here is denied: no browser_tabs, no eval/code, no file/download/upload/
# cookie/storage/devtools parameters, no unknown fields.
#
# Property type names: "string", "integer", "number", "boolean", "array".
# --------------------------------------------------------------------------

S = "string"
I = "integer"
N = "number"
B = "boolean"
A = "array"

ALLOWED_TOOLS = {
    "browser_snapshot": {
        # depth is a finite positive number or an integer, as upstream
        # advertises it; both are accepted.
        "props": {"target": S, "depth": ("number", "integer"), "boxes": B},
        "required": (),
    },
    "browser_navigate": {
        "props": {"url": S},
        "required": ("url",),
    },
    "browser_navigate_back": {
        "props": {},
        "required": (),
    },
    "browser_click": {
        # element is the legacy alias for target; both optional-free.
        "props": {"target": S, "element": S, "doubleClick": B,
                  "button": S},
        "required": (),
    },
    "browser_scroll_to": {
        "props": {"target": S, "element": S},
        "required": ("target",),
    },
    "browser_hover": {
        "props": {"target": S, "element": S},
        "required": (),
    },
    "browser_drag": {
        "props": {"startTarget": S, "endTarget": S},
        "required": ("startTarget", "endTarget"),
    },
    "browser_type": {
        "props": {"target": S, "element": S, "text": S,
                  "slowly": B, "submit": B},
        "required": ("target", "text"),
    },
    "browser_press_key": {
        # Upstream accepts exactly one parameter: key.
        "props": {"key": S},
        "required": ("key",),
    },
    "browser_select_option": {
        "props": {"target": S, "values": A},
        "required": ("target", "values"),
    },
    "browser_mouse_move_xy": {
        "props": {"x": N, "y": N},
        "required": ("x", "y"),
    },
    "browser_mouse_click_xy": {
        "props": {"x": N, "y": N, "button": S},
        "required": ("x", "y"),
    },
    "browser_mouse_drag_xy": {
        "props": {"startX": N, "startY": N, "endX": N, "endY": N},
        "required": ("startX", "startY", "endX", "endY"),
    },
    "browser_mouse_wheel": {
        # Upstream requires both deltas.
        "props": {"deltaX": N, "deltaY": N},
        "required": ("deltaX", "deltaY"),
    },
    "browser_history": {
        "props": {"query": S, "maxResults": N},
        "required": (),
    },
    "browser_chrome_tabs": {
        "props": {"action": S, "url": S, "tabIds": A, "title": S},
        "required": (),
    },
    "browser_bookmarks": {
        "props": {"action": S, "query": S, "title": S, "url": S,
                  "parentId": S, "id": S},
        "required": (),
    },
    "browser_downloads": {
        "props": {"query": S, "maxResults": N},
        "required": (),
    },
    "browser_clear_data": {
        "props": {"types": A, "sinceMinutes": N},
        "required": ("types",),
    },
    "browser_site_settings": {
        "props": {"action": S, "setting": S, "url": S, "value": S},
        "required": ("action", "setting", "url"),
    },
    "browser_privacy": {
        "props": {"action": S, "key": S, "value": B},
        "required": (),
    },
    "browser_wait_for": {
        # First slice: only the time form, bounded 0..30 seconds.
        "props": {"time": N},
        "required": (),
    },
}

# Conservative read/write classification: only tools that read or scroll.
# Everything else is annotated as potentially mutating.
READ_ONLY_TOOLS = frozenset({"browser_snapshot", "browser_scroll_to", "browser_history",
                             "browser_downloads"})


def _bounded_text(value, limit, label):
    if not isinstance(value, str) or isinstance(value, bool):
        return "%s must be a string" % label
    if len(value) > limit:
        return "%s exceeds %d characters" % (label, limit)
    return None


def _bounded_number(value, limit, label):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return "%s must be a number" % label
    if value != value or value in (float("inf"), float("-inf")):
        return "%s must be finite" % label
    if abs(value) > limit:
        return "%s out of bounds" % label
    return None


def _validate_url(value):
    err = _bounded_text(value, MAX_URL, "url")
    if err:
        return err
    try:
        parts = urlsplit(value)
    except ValueError:
        return "url is not parseable"
    if parts.scheme.lower() not in ("http", "https"):
        return "url scheme must be http or https"
    if "@" in parts.netloc:
        return "url must not carry credentials"
    if not parts.hostname:
        return "url must carry an actual hostname"
    return None


def _type_ok(value, typ):
    """Check a value against one whitelist type name (or tuple of them)."""
    if isinstance(typ, tuple):
        return any(_type_ok(value, t) for t in typ)
    if typ == S:
        return isinstance(value, str)
    if typ == I:
        return isinstance(value, int) and not isinstance(value, bool)
    if typ == N:
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if typ == B:
        return isinstance(value, bool)
    if typ == A:
        return isinstance(value, list)
    return False


def validate_arguments(name, arguments):
    """Return an error string for a disallowed tool call, else None."""
    spec = ALLOWED_TOOLS.get(name)
    if spec is None:
        return "tool %r is not allowed" % name
    if not isinstance(arguments, dict):
        return "arguments must be an object"

    for key in arguments:
        if key not in spec["props"]:
            return "unknown parameter %r for %s" % (key, name)
    for key in spec["required"]:
        if key not in arguments:
            return "missing required parameter %r for %s" % (key, name)

    for key, value in arguments.items():
        typ = spec["props"][key]
        err = None
        if not _type_ok(value, typ):
            return "%s has an unsupported type for %s" % (key, name)
        if name == "browser_navigate" and key == "url":
            err = _validate_url(value)
        elif name == "browser_press_key" and key == "key":
            err = _bounded_text(value, 64, "key")
        elif name == "browser_type" and key == "text":
            err = _bounded_text(value, MAX_TEXT, "text")
        elif key == "tabIds":
            if len(value) > 100 or not all(_type_ok(v, I) for v in value):
                err = "tabIds must be up to 100 integers"
        elif key == "types":
            if len(value) > 8 or not all(isinstance(v, str) and len(v) <= 32 for v in value):
                err = "types must be up to 8 short strings"
        elif key in ("action", "setting", "value", "key", "parentId", "id") and isinstance(value, str):
            err = _bounded_text(value, 64, key)
        elif key in ("query", "title"):
            err = _bounded_text(value, 200, key)
        elif key == "url" and name != "browser_navigate":
            err = _bounded_text(value, MAX_URL, "url")
        elif name == "browser_history" and key == "query":
            err = _bounded_text(value, 200, "query")
        elif name == "browser_history" and key == "maxResults":
            if not 1 <= value <= 100:
                err = "maxResults out of bounds (1..100)"
        elif name == "browser_wait_for" and key == "time":
            if not 0.0 <= value <= MAX_WAIT:
                err = "time out of bounds (0..%g)" % MAX_WAIT
        elif key == "depth":
            # Advertised as finite and positive.
            if value <= 0:
                err = "depth must be positive"
            elif value > MAX_DEPTH:
                err = "depth out of bounds (<= %d)" % MAX_DEPTH
        elif _type_ok(value, N):
            err = _bounded_number(value, MAX_COORD, key)
        elif key == "values":
            if len(value) > 20:
                err = "values must be an array of at most 20 items"
            else:
                for item in value:
                    err = _bounded_text(item, 256, "values[]")
                    if err:
                        break
        if err:
            return err
    return None


def _json_type(typ):
    """One whitelist type name -> the JSON-schema type it maps to."""
    return {S: "string", I: "integer", N: "number", B: "boolean",
            A: "array"}[typ]


def filtered_input_schema(name):
    """The schema this gateway advertises for an allowed tool.

    Built exclusively from the gateway's own whitelist property
    definitions -- never the upstream schema verbatim -- with
    additionalProperties false so no unknown or forbidden field (no
    filename, no path) can ride along. Requireds mirror the whitelist
    exactly.
    """
    spec = ALLOWED_TOOLS[name]
    properties = {}
    for key, typ in spec["props"].items():
        if isinstance(typ, tuple):
            properties[key] = {"type": sorted(_json_type(t) for t in typ)}
        else:
            properties[key] = {"type": _json_type(typ)}
    return {
        "type": "object",
        "properties": properties,
        "required": list(spec["required"]),
        "additionalProperties": False,
    }


# --------------------------------------------------------------------------
# Backend child: one Playwright MCP process per session.
# --------------------------------------------------------------------------

class BackendSession:
    """Synchronous newline-JSON-RPC client over one backend child's stdio.

    Lines are read byte-by-byte through select() with a deadline, so a
    backend that trickles data can never block past the timeout and no
    buffered reader can hide bytes from the deadline.
    """

    def __init__(self, proc):
        self.proc = proc
        self._next_id = 1
        self._pending = b""

    def _read_line(self, deadline):
        """Return the next complete line, or raise GatewayError."""
        while True:
            index = self._pending.find(b"\n")
            if index != -1:
                line = self._pending[:index]
                self._pending = self._pending[index + 1:]
                if len(line) > MAX_LINE:
                    raise GatewayError("backend response too large")
                return line
            if len(self._pending) > MAX_LINE:
                raise GatewayError("backend response too large")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise GatewayError("backend request timed out")
            try:
                ready, _, _ = select.select([self.proc.stdout], [], [],
                                            min(remaining, 1.0))
            except (OSError, ValueError):
                raise GatewayError("backend pipe closed")
            if not ready:
                continue
            try:
                chunk = os.read(self.proc.stdout.fileno(), 65536)
            except OSError:
                raise GatewayError("backend pipe closed")
            if not chunk:
                raise GatewayError("backend exited")
            self._pending += chunk

    def request(self, method, params, timeout):
        request_id = self._next_id
        self._next_id += 1
        message = {
            "jsonrpc": "2.0",
            "id": request_id,
            "method": method,
            "params": params or {},
        }
        try:
            self.proc.stdin.write(
                (json.dumps(message) + "\n").encode("utf-8"))
            self.proc.stdin.flush()
        except (OSError, ValueError, BrokenPipeError):
            raise GatewayError("backend write failed")

        deadline = time.monotonic() + timeout
        while True:
            line = self._read_line(deadline)
            try:
                response = json.loads(line.decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                # Never echo raw backend output; skip malformed lines.
                continue
            if not isinstance(response, dict):
                continue
            if response.get("id") == request_id:
                return response
            # Notifications and replies to other ids are skipped, never
            # logged: content from the backend is untrusted.

    def notify(self, method, params=None):
        message = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            message["params"] = params
        try:
            self.proc.stdin.write(
                (json.dumps(message) + "\n").encode("utf-8"))
            self.proc.stdin.flush()
        except (OSError, ValueError, BrokenPipeError):
            raise GatewayError("backend write failed")

    def initialize(self, timeout=DEFAULT_TIMEOUT):
        response = self.request("initialize", {
            "protocolVersion": PROTOCOL,
            "capabilities": {},
            "clientInfo": {"name": "spearka-chrome-gateway", "version": "0.1.0"},
        }, timeout)
        if "error" in response:
            raise GatewayError("backend rejected initialize")
        version = response.get("result", {}).get("protocolVersion")
        if version != PROTOCOL:
            # Do not echo the backend's value into the error text.
            raise GatewayError("backend protocol mismatch")
        self.notify("notifications/initialized")
        return response.get("result", {})

    def close(self):
        if self.proc.poll() is not None:
            return
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
        except OSError:
            pass


# --------------------------------------------------------------------------
# Gateway.
# --------------------------------------------------------------------------

class Gateway:
    def __init__(self):
        self.backend = None
        self._backend_dir = None
        self._initialized = False
        self._initialize_replied = False
        self._admitted = set()

    # -- client session ---------------------------------------------------

    def _send(self, conn, message):
        data = (json.dumps(message) + "\n").encode("utf-8")
        if len(data) > MAX_LINE:
            raise GatewayError("response too large")
        conn.sendall(data)

    def _error(self, conn, request_id, code, message):
        self._send(conn, {
            "jsonrpc": "2.0",
            "id": request_id,
            "error": {"code": code, "message": message},
        })

    def _list_backend_tools(self):
        tools = []
        cursor = None
        for _ in range(MAX_LIST_PAGES):
            params = {"cursor": cursor} if cursor else {}
            response = self.backend.request("tools/list", params,
                                            DEFAULT_TIMEOUT)
            if "error" in response:
                raise GatewayError("backend tools/list failed")
            result = response.get("result", {})
            tools.extend(result.get("tools", []))
            cursor = result.get("nextCursor")
            if not cursor:
                return tools
        raise GatewayError("backend tools/list pagination runaway")

    def _compatible_tool(self, tool):
        """Admit only whitelisted tools whose upstream schema matches.

        The advertised schema is rebuilt from the gateway's own whitelist
        (filtered_input_schema), never the upstream schema verbatim.
        """
        name = tool.get("name")
        spec = ALLOWED_TOOLS.get(name)
        if spec is None:
            return None
        schema = tool.get("inputSchema")
        if not isinstance(schema, dict):
            return None
        props = schema.get("properties")
        if not isinstance(props, dict):
            return None
        upstream_required = schema.get("required", [])
        if not isinstance(upstream_required, list):
            return None
        # Every property the gateway permits must be known upstream, with
        # a compatible type, and every gateway-required property must be
        # required (or at least accepted) upstream.
        for key, typ in spec["props"].items():
            upstream = props.get(key)
            if not isinstance(upstream, dict):
                return None
            allowed = typ if isinstance(typ, tuple) else (typ,)
            json_names = {_json_type(t) for t in allowed}
            upstream_type = upstream.get("type")
            if isinstance(upstream_type, str):
                upstream_type = [upstream_type]
            if not isinstance(upstream_type, list):
                return None
            if not json_names.intersection(upstream_type):
                return None
            if key in spec["required"] and key not in upstream_required:
                return None
        listed = {
            "name": name,
            "description": tool.get("description", ""),
            "inputSchema": filtered_input_schema(name),
            "annotations": {
                "readOnlyHint": name in READ_ONLY_TOOLS,
                "destructiveHint": name not in READ_ONLY_TOOLS,
            },
        }
        return listed

    def handle_request(self, conn, message):
        """Dispatch one validated client request; returns nothing (replies
        are written to conn). Never forwards methods outside the whitelist.
        """
        if not isinstance(message, dict):
            self._error(conn, None, -32600, "invalid request")
            return
        if message.get("jsonrpc") != "2.0":
            self._error(conn, None, -32600, "invalid request: jsonrpc")
            return
        method = message.get("method")
        request_id = message.get("id", None)
        is_request = "id" in message
        if is_request:
            if not isinstance(request_id, (int, str)) or isinstance(request_id, bool):
                self._error(conn, None, -32600, "invalid request id")
                return
        if not isinstance(method, str):
            self._error(conn, request_id if is_request else None,
                        -32600, "invalid request")
            return

        params = message.get("params", {})

        if method == "initialize":
            if self._initialize_replied or self._initialized:
                self._error(conn, request_id, -32600,
                            "already initialized")
                return
            if not isinstance(params, dict):
                self._error(conn, request_id, -32602, "invalid params")
                return
            if not is_request:
                self._error(conn, None, -32600, "invalid request")
                return
            if params.get("protocolVersion") != PROTOCOL:
                # Fail closed on an incompatible protocol; no backend yet.
                self._error(conn, request_id, -32602,
                            "unsupported protocol version, expected %s"
                            % PROTOCOL)
                return
            if not isinstance(params.get("capabilities"), dict):
                self._error(conn, request_id, -32602, "invalid params")
                return
            try:
                self._start_backend()
            except GatewayError:
                # No raw backend detail reaches the client or the logs.
                self._error(conn, request_id, -32603,
                            "backend unavailable or not paired")
                return
            self._initialize_replied = True
            self._send(conn, {
                "jsonrpc": "2.0",
                "id": request_id,
                "result": {
                    "protocolVersion": PROTOCOL,
                    "capabilities": {"tools": {"listChanged": False}},
                    "serverInfo": SERVER_INFO,
                },
            })
            return

        if method == "notifications/initialized":
            if not is_request and self._initialize_replied and self.backend is not None:
                self._initialized = True
            return

        if not is_request:
            return

        # Everything else requires an approved, initialized session.
        if not self._initialized or self.backend is None:
            self._error(conn, request_id if is_request else None, -32600,
                        "session not initialized")
            return

        if method == "ping":
            self._send(conn, {"jsonrpc": "2.0", "id": request_id, "result": {}})
            return

        if method == "tools/list":
            try:
                tools = self._list_backend_tools()
            except GatewayError:
                self._error(conn, request_id, -32603,
                            "backend tools/list failed")
                return
            listed = [t for t in (self._compatible_tool(tool)
                                  for tool in tools) if t is not None]
            # Cache what was admitted: a later tools/call for anything
            # not in this list is rejected without touching the backend.
            self._admitted = {t["name"] for t in listed}
            self._send(conn, {
                "jsonrpc": "2.0",
                "id": request_id,
                "result": {"tools": listed},
            })
            return

        if method == "tools/call":
            if not isinstance(params, dict):
                self._error(conn, request_id, -32602, "invalid params")
                return
            name = params.get("name")
            arguments = params.get("arguments", {})
            if not isinstance(name, str):
                self._error(conn, request_id, -32602, "invalid params")
                return
            if not hasattr(self, "_admitted") or name not in self._admitted:
                # Not admitted by a previous tools/list: deny outright.
                self._error(conn, request_id, -32602,
                            "tool not admitted by tools/list")
                return
            rejection = validate_arguments(name, arguments)
            if rejection is not None:
                self._error(conn, request_id, -32602, rejection)
                return
            try:
                response = self.backend.request(
                    "tools/call",
                    {"name": name, "arguments": arguments},
                    CALL_TIMEOUT,
                )
            except GatewayError:
                self._error(conn, request_id, -32603, "backend call failed")
                return
            if "error" in response:
                # Raw backend error bodies are never relayed.
                self._error(conn, request_id, -32603, "backend call failed")
                return
            self._send(conn, {
                "jsonrpc": "2.0",
                "id": request_id,
                # The result is untrusted page content, as MCP expects.
                "result": response.get("result", {}),
            })
            return

        # Fail closed: resources, prompts, sampling, logging, arbitrary
        # methods are never forwarded.
        self._error(conn, request_id if is_request else None, -32601,
                    "method not found")

    def _start_backend(self):
        """Start the backend if needed; the subclass provides it."""
        raise GatewayError("no browser backend")

    def serve_session(self, conn):
        """Serve one client connection to completion (or failure)."""
        self._initialized = False
        self._initialize_replied = False
        self._admitted = set()
        reader = conn.makefile("rwb")
        try:
            while True:
                line = reader.readline(MAX_LINE + 1)
                if not line:
                    break
                if len(line) > MAX_LINE:
                    break  # fail closed on oversized input
                try:
                    message = json.loads(line.decode("utf-8"))
                except (UnicodeDecodeError, ValueError):
                    self._error(conn, None, -32700, "parse error")
                    continue
                try:
                    self.handle_request(conn, message)
                except (OSError, GatewayError):
                    break
        except (OSError, GatewayError):
            pass
        finally:
            try:
                reader.close()
            except OSError:
                pass
            self._teardown_backend()

    def _teardown_backend(self):
        try:
            if self.backend is not None:
                self.backend.close()
        finally:
            self.backend = None
            if self._backend_dir is not None:
                self._backend_dir.cleanup()
                self._backend_dir = None
            self._initialized = False
            self._initialize_replied = False
            self._admitted = set()
