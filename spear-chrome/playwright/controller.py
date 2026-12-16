#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Controller-owned stdio filter for the embedded Playwright MCP.

This is NOT a host gateway or a TCP MCP server. It reuses the tested
whitelist and protocol implementation, but serves only the controller's
stdio pipes. Playwright alone creates its authenticated loopback relay.
"""
import importlib.util
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path("/run/spear-browser")
NODE = ROOT / "node"
CLI = ROOT / "playwright-core/cli.js"
REQUESTS = ROOT / "requests"

# Python -I deliberately excludes the script directory from module lookup.
spec = importlib.util.spec_from_file_location("spear_browser_filter", ROOT / "filter.py")
policy = importlib.util.module_from_spec(spec)
spec.loader.exec_module(policy)
# Allow the full five-minute approval window, plus MCP transport overhead.
policy.CALL_TIMEOUT = 330.0
pair_spec = importlib.util.spec_from_file_location(
    "spear_browser_pairing", ROOT / "show_pairing.py")
pairing = importlib.util.module_from_spec(pair_spec)
pair_spec.loader.exec_module(pairing)


def display_pairing(path, stop):
    """Display only on a local operator terminal, never the MCP streams."""
    if os.environ.get("SPEAR_CHROME_OPERATOR_TTY") != "1":
        return
    try:
        tty = os.open("/dev/tty", os.O_WRONLY | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError:
        return
    try:
        last = None
        first_seen = None
        current = None
        while not stop.is_set():
            result = pairing.read_pairing(path)
            if not result:
                first_seen = None
                current = None
            else:
                address, generation = result
                if current != generation:
                    first_seen = time.monotonic()
                    current = generation
                # Only the extension's successful ready acknowledgement
                # suppresses manual pairing, not merely starting Chrome.
                if generation != last:
                    if (path.parent / ("automatic-" + generation)).is_file():
                        last = generation
                    elif time.monotonic() - first_seen >= 12.0:
                        os.write(tty, pairing.pairing_message(address).encode("utf-8"))
                        last = generation
            stop.wait(0.2)
    except OSError:
        pass
    finally:
        os.close(tty)


class Stdio:
    def makefile(self, mode):
        return sys.stdin.buffer

    def sendall(self, data):
        sys.stdout.buffer.write(data)
        sys.stdout.buffer.flush()


class EmbeddedBrowser(policy.Gateway):
    def __init__(self):
        # Gateway's socket-serving loop is not used in embedded mode.
        super().__init__(str(REQUESTS / "unused.sock"))
        self._pair_stop = None
        self._pair_thread = None

    def _teardown_backend(self):
        if self._pair_stop is not None:
            self._pair_stop.set()
            self._pair_thread.join(timeout=1)
            self._pair_stop = None
            self._pair_thread = None
        super()._teardown_backend()

    def _start_backend(self):
        if self._initialized and self.backend is not None:
            return
        if not NODE.is_file() or not CLI.is_file():
            raise policy.GatewayError("embedded Playwright not installed")
        try:
            self._backend_dir = tempfile.TemporaryDirectory(
                prefix="pair-", dir=REQUESTS)
            cwd = self._backend_dir.name
            if os.environ.get("SPEAR_CHROME_OPERATOR_TTY") == "1":
                self._pair_stop = threading.Event()
                self._pair_thread = threading.Thread(
                    target=display_pairing,
                    args=(Path(cwd) / "pairing.txt", self._pair_stop),
                    daemon=True,
                )
                self._pair_thread.start()
            env = {
                "PATH": "/usr/bin:/bin",
                "HOME": cwd,
                "LANG": "C.UTF-8",
                "SPEAR_CHROME_PAIR_FILE": str(Path(cwd) / "pairing.txt"),
            }
            if os.environ.get("SPEAR_BROWSER_STEP_MS", "").isdigit():
                env["SPEAR_BROWSER_STEP_MS"] = os.environ["SPEAR_BROWSER_STEP_MS"]
            argv = [
                str(NODE), str(CLI), "mcp",
                "--extension", "--no-webmcp", "--codegen", "none",
                "--session-name", "SPEAR", "--caps", "vision",
                "--cdp-timeout", "300000", "--ignore-roots",
                # The visible cursor's pause comes out of each action's time.
                "--timeout-action", "20000",
            ]
            proc = subprocess.Popen(
                argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL, cwd=cwd, env=env, bufsize=0,
            )
            self.backend = policy.BackendSession(proc)
            self.backend.initialize()
        except (OSError, policy.GatewayError):
            self._teardown_backend()
            raise policy.GatewayError("embedded browser unavailable") from None


def main():
    # A controller close must also stop its Node child and delete the
    # private pairing directory. EOF is the usual shutdown path.
    def stop(*_):
        raise SystemExit(0)

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    browser = EmbeddedBrowser()
    try:
        browser.serve_session(Stdio())
    finally:
        browser._teardown_backend()


if __name__ == "__main__":
    main()