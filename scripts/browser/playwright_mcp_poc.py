#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Host-only Playwright MCP smoke test; never touches a work tab."""

import argparse
import collections
import http.server
import json
import os
import queue
import re
import secrets
import subprocess
import tempfile
import threading
import time

PROTOCOL = "2025-06-18"
MAX_LINE = 1024 * 1024
PACKAGE = "@playwright/mcp@0.0.86"


class PocError(Exception):
    pass


STDERR_CODES = ("ENOENT", "EACCES", "EPERM", "ENETUNREACH", "ENOTFOUND",
                "ECONNREFUSED", "ECONNRESET", "ETIMEDOUT", "E404",
                "EBADENGINE", "ERESOLVE", "EAI_AGAIN", "EINTEGRITY")


def stderr_diagnostic(line):
    """Return only fixed diagnostic labels, never raw browser or npm text."""
    for code in STDERR_CODES:
        if re.search(rb"\b" + code.encode("ascii") + rb"\b", line):
            return code
    lower = line.lower()
    for marker, label in (
        (b"unknown option", "Unrecognized command-line option"),
        (b"unsupported option", "Unsupported command-line option"),
        (b"extension not installed", "Playwright extension not installed"),
        (b"extension not found", "Playwright extension not found"),
        (b"timed out", "Operation timed out"),
        (b"timeout", "Operation timed out"),
        (b"connection refused", "Connection refused"),
        (b"approval", "Extension approval diagnostic"),
    ):
        if marker in lower:
            return label
    return "[stderr detail withheld]"


def read_stderr(stream, tail):
    """Drain stderr continuously; keep at most 20 sanitized, bounded lines."""
    skipping = False
    try:
        while True:
            line = stream.readline(4097)
            if not line:
                return
            if skipping:
                skipping = not line.endswith(b"\n")
                continue
            if len(line) > 4096:
                tail.append("[oversized stderr detail withheld]")
                skipping = not line.endswith(b"\n")
            else:
                tail.append(stderr_diagnostic(line))
    except (OSError, ValueError):
        return


class Mcp:
    def __init__(self, command, cwd):
        # No inherited Playwright configuration or automatic extension token.
        names = ("PATH", "HOME", "USER", "LANG", "LC_ALL", "DISPLAY",
                 "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR",
                 "DBUS_SESSION_BUS_ADDRESS", "XDG_CONFIG_HOME", "XDG_CACHE_HOME")
        env = {k: os.environ[k] for k in names if k in os.environ}
        self.process = subprocess.Popen(
            command, cwd=cwd, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.stderr_tail = collections.deque(maxlen=20)
        self.stderr_thread = threading.Thread(
            target=read_stderr, args=(self.process.stderr, self.stderr_tail), daemon=True)
        self.stderr_thread.start()
        self.lines = queue.Queue(maxsize=32)
        self.next_id = 0
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        while True:
            line = self.process.stdout.readline(MAX_LINE + 1)
            if not line or len(line) > MAX_LINE:
                self.lines.put(None)
                return
            self.lines.put(line)

    def send(self, message):
        try:
            self.process.stdin.write(json.dumps(message).encode() + b"\n")
            self.process.stdin.flush()
        except (OSError, ValueError):
            raise PocError("MCP server disconnected") from None

    def request(self, method, params, timeout=30):
        self.next_id += 1
        request_id = self.next_id
        self.send(dict(jsonrpc="2.0", id=request_id, method=method, params=params))
        deadline = time.monotonic() + timeout
        while True:
            try:
                line = self.lines.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                raise PocError("MCP request timed out: " + method) from None
            if line is None:
                raise PocError("MCP server closed or oversized response")
            try:
                reply = json.loads(line)
            except ValueError:
                raise PocError("Invalid MCP JSON") from None
            if not isinstance(reply, dict) or reply.get("jsonrpc") != "2.0":
                raise PocError("Invalid MCP response")
            if "id" not in reply and "method" in reply:
                continue
            if reply.get("id") != request_id or "error" in reply:
                raise PocError("MCP request failed: " + method)
            result = reply.get("result")
            if not isinstance(result, dict):
                raise PocError("Invalid MCP result")
            return result

    def initialize(self):
        answer = self.request("initialize", {
            "protocolVersion": PROTOCOL, "capabilities": {},
            "clientInfo": {"name": "spear-browser-poc", "version": "1"}})
        if answer.get("protocolVersion") != PROTOCOL:
            raise PocError("Incompatible MCP protocol")
        self.send(dict(jsonrpc="2.0", method="notifications/initialized"))
        tools = {}
        cursor = None
        seen = set()
        for _ in range(10):
            result = self.request("tools/list", {"cursor": cursor} if cursor else {})
            for tool in result.get("tools", []):
                if not isinstance(tool, dict) or not isinstance(tool.get("name"), str):
                    raise PocError("Invalid MCP tool list")
                tools[tool["name"]] = tool
            cursor = result.get("nextCursor")
            if not cursor:
                return tools
            if not isinstance(cursor, str) or cursor in seen:
                break
            seen.add(cursor)
        raise PocError("Incomplete MCP tool list")

    def call(self, name, arguments):
        if name not in ("browser_snapshot", "browser_click"):
            raise PocError("Tool outside POC allowlist")
        result = self.request("tools/call", {"name": name, "arguments": arguments}, 120)
        if result.get("isError"):
            raise PocError("Browser tool failed: " + name)
        return "\n".join(p.get("text", "") for p in result.get("content", [])
                         if isinstance(p, dict) and p.get("type") == "text"
                         and isinstance(p.get("text"), str))

    def close(self):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.stderr_thread.join(timeout=2)


def exercise(mcp, url, nonce, clicked):
    tools = mcp.initialize()
    if not {"browser_snapshot", "browser_click"} <= tools.keys():
        raise PocError("Required browser tools not advertised")
    print("PASS: MCP " + PROTOCOL + " and required tools", flush=True)
    snapshot = mcp.call("browser_snapshot", {})
    button = "SPEAR action " + nonce
    if url not in snapshot or "SPEAR READY " + nonce not in snapshot or button not in snapshot:
        raise PocError("Selected tab is not the disposable POC page; no click performed")
    print("PASS: selected Chrome tab is the POC page", flush=True)
    props = tools["browser_click"].get("inputSchema", {}).get("properties", {})
    args = {}
    if "element" in props:
        args["element"] = button
    if "target" in props:
        args["target"] = "#spear-poc-button"
    elif "ref" in props:
        line = next((line for line in snapshot.splitlines() if button in line), "")
        match = re.search(r"\[ref=([A-Za-z0-9_-]+)\]", line)
        if not match:
            raise PocError("No button reference in snapshot")
        args["ref"] = match.group(1)
    else:
        raise PocError("Unsupported browser_click schema")
    mcp.call("browser_click", args)
    if not clicked.wait(5):
        raise PocError("No click acknowledgement from local server")
    snapshot = mcp.call("browser_snapshot", {})
    if url not in snapshot or "SPEAR CLICK OK " + nonce not in snapshot:
        raise PocError("Click acknowledged but page state not verified")
    print("PASS: real click, local POST and resulting page state", flush=True)


def fixture():
    nonce = secrets.token_hex(12)
    path = "/poc/" + nonce
    clicked = threading.Event()
    page = (f'<!doctype html><title>SPEAR Browser POC</title>'
            f'<p id="status">SPEAR READY {nonce}</p>'
            f'<button id="spear-poc-button">SPEAR action {nonce}</button>'
            f'<script>document.getElementById("spear-poc-button").onclick=async()=>{{'
            f'const r=await fetch("{path}",{{method:"POST"}});'
            f'if(r.ok)document.getElementById("status").textContent="SPEAR CLICK OK {nonce}";'
            f'}};</script>').encode()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            if self.path != path:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(page)))
            self.end_headers()
            self.wfile.write(page)

        def do_POST(self):
            if self.path != path:
                self.send_error(404)
                return
            self.send_response(204)
            self.end_headers()
            clicked.set()

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    url = "http://127.0.0.1:%d%s" % (server.server_port, path)
    return server, url, nonce, clicked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile-dir-name", help="Chrome profile, e.g. Profile 1")
    args = parser.parse_args()
    server, url, nonce, clicked = fixture()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    mcp = None
    try:
        print("Open this URL in your already-running Chrome: " + url, flush=True)
        input("Press Enter, then approve ONLY that POC tab in Playwright Extension: ")
        with tempfile.TemporaryDirectory(prefix="spear-browser-poc-") as cwd:
            command = ["npx", "--yes", PACKAGE, "--extension", "--no-webmcp",
                       "--codegen", "none", "--session-name", "SPEAR"]
            if args.profile_dir_name:
                command += ["--profile-dir-name", args.profile_dir_name]
            try:
                mcp = Mcp(command, cwd)
                exercise(mcp, url, nonce, clicked)
            finally:
                if mcp:
                    mcp.close()
        return 0
    except PocError as exc:
        print("FAIL: " + str(exc))
    except (OSError, EOFError, KeyboardInterrupt):
        print("FAIL: interrupted or host prerequisite unavailable")
    finally:
        server.shutdown()
        server.server_close()
    if mcp and mcp.stderr_tail:
        print("stderr (last 20 lines, filtered):")
        for line in list(mcp.stderr_tail):
            print("  " + line)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())