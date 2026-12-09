# Copyright (C) 2026 heig-vd
# SPDX-License-Identifier: GPL-2.0
"""Effective-connectivity checks and bounded-backoff recovery for tunnels.

    network_watch.py check    --one-shot: print "ok" or the failure reason
    network_watch.py watch    --keep watching and recover, until the parent dies

The launcher that runs this holds a lock on the state directory for as long
as it runs; this process is its child and ends when that shell ends, or
when the lock holder dies -- so exactly one watch runs per container,
without a second daemon.

WHAT IS CHECKED. A process that is alive is not a tunnel that works: a
laptop suspend kills the SSH TCP connection without closing the listener,
and a VPN drop leaves the MCP tunnel-client running while its control
plane is unreachable. So the check is EFFECTIVE, in two halves:

  * inference (host side, when SPEAR_NET_CHECK_INFERENCE is set):
    SPEAR_API_BASE, e.g. http://127.0.0.1:8082/v1 -- a GET on /models.
  * MCP (container side, when SPEAR_NET_CHECK_MCP is set):
    SPEAR_BRIDGE_PORT on the loopback -- an MCP initialize handshake.

A check that cannot run (no variable set) passes: there is nothing here to
watch, and the loop just waits for the parent.

WHAT RECOVERY IS. A callback the launcher installed by hand: `recover`
runs it when a check fails and the backoff says it is time to try again.
The callback is the launcher's own -- it knows how to re-open an ssh
forward or restart the tunnel-client; this module knows nothing about
either, only when. Backoff doubles from SPEAR_NET_BACKOFF_START (default
5s) to SPEAR_NET_BACKOFF_MAX (default 60s) and resets to the start after
every success, so a long VPN outage does not hammer a dead host while a
short one recovers quickly.

Everything is stdlib, bounded, and never prints a secret: an error says
what failed (a URL, an exit code), never what was sent.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import sys
import time
import urllib.error
import urllib.request

CHECK_INTERVAL = float(os.environ.get("SPEAR_NET_INTERVAL", "5"))
BACKOFF_START = float(os.environ.get("SPEAR_NET_BACKOFF_START", "5"))
BACKOFF_MAX = float(os.environ.get("SPEAR_NET_BACKOFF_MAX", "60"))
PARENT_ALIVE_POLL = float(os.environ.get("SPEAR_NET_PARENT_POLL", "2"))


def log(message):
    """One line to stderr, timestamped, never containing what was sent."""
    stamp = time.strftime("%H:%M:%S")
    print(f"[network-watch {stamp}] {message}", file=sys.stderr, flush=True)


# ── effective checks ───────────────────────────────────────────────────


def check_inference(base, timeout=6.0):
    """(True, "") when the endpoint answers, else (False, why-not).

    The endpoint is checked as an OpenAI-compatible server, not as a TCP
    port: a suspended-VPN ssh forward keeps its listener, so a bare
    connect succeeds while every real request hangs. Any HTTP answer is
    an answer -- a 401 still proves the path works end to end.
    """
    url = base.rstrip("/") + "/models"
    request = urllib.request.Request(url, method="GET")

    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            response.read(64)
            return True, ""
    except urllib.error.HTTPError as exc:
        exc.close()
        # The server answered: the path is effective whatever it thinks.
        return True, ""
    except (urllib.error.URLError, socket.timeout, OSError, ValueError) as exc:
        return False, f"{url}: {getattr(exc, 'reason', exc)}"


def check_mcp(port, host="127.0.0.1", timeout=6.0):
    """(True, "") when the bridge completes an MCP initialize handshake.

    One full request over HTTP, the smallest one that proves the bridge
    serves: the same initialize the tunnel's plugin session opens with.
    """
    body = json.dumps({
        "jsonrpc": "2.0",
        "id": 1,
        "method": "initialize",
        "params": {
            "protocolVersion": "2026-07-28",
            "capabilities": {},
            "clientInfo": {"name": "network-watch", "version": "1"},
        },
    }).encode()
    request = urllib.request.Request(
        f"http://{host}:{port}/mcp", data=body, method="POST",
        headers={"Content-Type": "application/json",
                 "Accept": "application/json, text/event-stream",
                 "MCP-Protocol-Version": "2026-07-28"})
    token = os.environ.get("SPEAR_BRIDGE_TOKEN", "")

    if token:
        request.add_header("Authorization", f"Bearer {token}")

    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            chunk = response.read(256)
            return True, "" if chunk else f"port {port}: empty answer"
    except urllib.error.HTTPError as exc:
        exc.close()
        # An HTTP-level refusal (e.g. 401 with no token) still proves the
        # bridge process serves this port.
        return True, ""
    except (urllib.error.URLError, socket.timeout, OSError, ValueError) as exc:
        return False, f"127.0.0.1:{port}: {getattr(exc, 'reason', exc)}"


def run_checks():
    """Every configured check. Returns (ok, failures-text).

    A configured check that fails is the failure; several failures are
    joined, so one log line says the whole picture.
    """
    failures = []
    inference = os.environ.get("SPEAR_NET_CHECK_INFERENCE", "").rstrip("/")
    mcp = os.environ.get("SPEAR_NET_CHECK_MCP", "")

    if inference:
        ok, why = check_inference(inference)
        if not ok:
            failures.append(f"inference {why}")

    if mcp:
        ok, why = check_mcp(mcp)
        if not ok:
            failures.append(f"mcp {why}")

    if not failures:
        return True, ""

    return False, "; ".join(failures)


# ── the loop ───────────────────────────────────────────────────────────


def parent_dead():
    """True when the launcher (the parent shell) has ended.

    getppid() becomes 1 (or the nearest reaper) when the parent goes away;
    that is the one exit signal that needs no cooperation from it.
    """
    try:
        return os.getppid() == 1
    except OSError:
        return True


def backoff_after(nth_failure):
    """The wait after the nth consecutive failure: start doubled, capped."""
    return min(BACKOFF_START * (2 ** max(nth_failure - 1, 0)), BACKOFF_MAX)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("mode", choices=("check", "watch"))
    args = parser.parse_args(argv)

    if args.mode == "check":
        ok, why = run_checks()
        print("ok" if ok else why)
        return 0 if ok else 1

    failures = 0

    while not parent_dead():
        ok, why = run_checks()

        if ok:
            if failures:
                log("recovered: the checks pass again")
            failures = 0
        else:
            failures += 1
            log(f"unreachable: {why}")

            # One recovery per backoff window: a host that stays down is
            # not redialled more often than the backoff says, and a check
            # that starts passing again resets the count -- so the next
            # outage begins at the short first wait, not the long tail of
            # this one.

            if _due(failures):
                _recover()

        # Sleep in slices, so a container stop is felt at once rather than
        # after a full backoff window; the wait grows between the first
        # failure and the cap.

        waited = 0.0
        limit = CHECK_INTERVAL if ok else backoff_after(failures)

        while waited < limit and not parent_dead():
            time.sleep(1)
            waited += 1

    return 0


_last_recovery = 0.0


def _due(failures):
    """True when a new recovery attempt is allowed at this failure count."""
    global _last_recovery
    now = time.monotonic()

    if now - _last_recovery >= backoff_after(failures):
        _last_recovery = now
        return True

    return False


def _recover():
    """The launcher's recovery callback, if it installed one."""
    command = os.environ.get("SPEAR_NET_RECOVER_CMD", "").strip()

    if not command:
        return

    import subprocess

    try:
        result = subprocess.run(["/bin/sh", "-c", command],  # noqa: S602
                                capture_output=True, timeout=90)
    except subprocess.TimeoutExpired:
        log("recovery callback timed out")
        return
    except OSError as exc:
        log(f"recovery callback could not run: {exc}")
        return

    if result.returncode:
        log(f"recovery callback exited {result.returncode}")
        return

    log("recovery callback ran")


if __name__ == "__main__":
    sys.exit(main())