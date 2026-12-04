"""Follow a SPEAR session the ChatGPT bridge drives, from a terminal.

    bridge_watch.py [SESSION_ID] [--state-dir DIR] [--url URL] [--interval S]
                    [--tail CHARS] [--once]

Without a session, it follows the newest one still running, waits for one when
there is none, and moves to the next once it ends. With one, it follows that
session until it ends.

It reads, and never acts: list_sessions, read_output and transcript, the
bridge's read-only tools, over its loopback endpoint and with its token, read
from the file the bridge keeps (never printed, never passed on a command
line); and the messages the bridge recorded beside the console. Nothing here
writes to the session, its files or the bridge, and Ctrl-C ends only this
process. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

PROTOCOL = "2026-07-28"
DEFAULT_URL = f"http://127.0.0.1:{os.environ.get('SPEAR_BRIDGE_PORT', '8765')}/mcp"
PAGE = 200000


class WatchError(Exception):
    pass


class Client:
    """The bridge's read-only tools over loopback MCP."""

    def __init__(self, url, token):
        self.url = url
        self._token = token

    def call(self, name, arguments):
        body = json.dumps({
            "jsonrpc": "2.0", "id": 1, "method": "tools/call",
            "params": {"name": name, "arguments": arguments, "_meta": {
                "io.modelcontextprotocol/protocolVersion": PROTOCOL,
                "io.modelcontextprotocol/clientInfo": {"name": "spear-connect-watch",
                                                       "version": "1"},
                "io.modelcontextprotocol/clientCapabilities": {}}}}).encode()
        request = urllib.request.Request(self.url, data=body, method="POST", headers={
            "Authorization": f"Bearer {self._token}",
            "Content-Type": "application/json",
            "Accept": "application/json, text/event-stream",
            "MCP-Protocol-Version": PROTOCOL, "Mcp-Method": "tools/call",
            "Mcp-Name": name})

        # The error says what failed and never what was sent: the request
        # carries the token.

        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                reply = json.loads(response.read())
        except urllib.error.HTTPError as exc:
            raise WatchError(f"the bridge answered HTTP {exc.code}"
                             + (" (wrong token?)" if exc.code in (401, 403) else ""))
        except (urllib.error.URLError, OSError) as exc:
            raise WatchError(f"no bridge at {self.url} "
                             f"({getattr(exc, 'reason', exc)}): spear-connect status")
        except ValueError:
            raise WatchError("the bridge's answer is not JSON")

        if "error" in reply:
            raise WatchError(f"bridge error: {reply['error'].get('message')}")

        result = reply.get("result") or {}
        text = "".join(item.get("text", "") for item in result.get("content") or ())

        if result.get("isError"):
            raise WatchError(text)

        return json.loads(text)


def load_token(state_dir):
    token = os.environ.get("SPEAR_BRIDGE_TOKEN", "").strip()

    if token:
        return token

    path = Path(state_dir) / "bridge" / "token"

    try:
        token = path.read_text(encoding="utf-8").strip()
    except OSError:
        token = ""

    if not token:
        raise WatchError(f"no bridge token in {path}: is the bridge set up here?")

    return token


def newest_running(sessions):
    running = [item for item in sessions if not str(item.get("state")).startswith("exited")]

    return max(running, key=lambda item: item.get("started", ""), default=None)


class Follower:
    """One session's console, its messages and its state, printed in order."""

    def __init__(self, client, session, state_dir, out, tail):
        self.client = client
        self.session = session
        self.inputs = Path(state_dir) / "bridge" / "sessions" / session / "inputs.jsonl"
        self.out = out
        self.cursor = None
        self.tail = tail
        self.state = None
        self.shown_inputs = 0
        self.shown_tasks = set()
        self.pending = []
        self.checked_transcript = 0.0

    def write(self, text):
        self.out.write(text)
        self.out.flush()

    def _messages(self):
        """Messages not yet shown, with the console position they were sent at.

        Recorded by the bridge in inputs.jsonl; a bridge older than that
        record leaves only each turn's request, read from the audit.
        """
        try:
            lines = self.inputs.read_text(encoding="utf-8").splitlines()
        except FileNotFoundError:
            return self._transcript_requests()
        except OSError:
            return []

        found = []

        for line in lines[self.shown_inputs:]:
            try:
                entry = json.loads(line)
            except ValueError:
                continue

            found.append((int(entry.get("console_chars") or 0),
                          ("answer" if entry.get("mid_turn") else "prompt"),
                          str(entry.get("text") or "")))

        self.shown_inputs = len(lines)

        return found

    def _transcript_requests(self):
        if time.monotonic() - self.checked_transcript < 10:
            return []

        self.checked_transcript = time.monotonic()
        text, cursor = "", 0

        try:
            while True:
                page = self.client.call("transcript", {"session": self.session,
                                                       "cursor": cursor, "max_chars": PAGE})
                text += page.get("json", "")
                cursor = page.get("cursor", cursor)

                if not page.get("more"):
                    break

            tasks = json.loads(text) if text else []
        except (WatchError, ValueError):
            return []

        found = []

        for task in tasks:
            key = task.get("task_id") or task.get("audit_session")

            if key in self.shown_tasks:
                continue

            self.shown_tasks.add(key)

            for message in task.get("conversation") or ():
                if message.get("role") == "user":
                    content = message.get("content")
                    request = (content if isinstance(content, str) else
                               "\n".join(block.get("text", "") for block in content or ()
                                         if isinstance(block, dict)))
                    found.append((None, "request", request.split("\n\n[Tools executed", 1)[0]))
                    break

        return found

    def _show_message(self, kind, text):
        self.write(f"\n\033[1;36m▶ {kind}:\033[0m {text.rstrip()}\n")

    def poll(self):
        """Print what is new; the session's state after it."""
        listed = self.client.call("list_sessions", {})
        mine = next((item for item in listed.get("bridge_sessions") or ()
                     if item.get("session") == self.session), None)

        if mine is None:
            raise WatchError(f"the bridge has no session {self.session}")

        if self.cursor is None:
            end = int(mine.get("console_chars") or 0)
            self.cursor = max(0, end - self.tail) if self.tail >= 0 else 0
            self.write(f"\033[2m── following {self.session} in {mine.get('cwd')} "
                       f"(started {mine.get('started')}, {mine.get('messages_sent')} "
                       f"messages sent){' — last ' + str(self.tail) + ' chars' if self.cursor else ''}"
                       f" · Ctrl-C stops watching, not the session ──\033[0m\n")

        self.pending += self._messages()

        while True:
            page = self.client.call("read_output", {"session": self.session,
                                                    "cursor": self.cursor,
                                                    "max_chars": PAGE})
            text, start = page.get("output", ""), self.cursor

            # A message goes where it was sent: before the output it caused.

            for message in sorted((item for item in self.pending
                                   if item[0] is None or item[0] <= start + len(text)),
                                  key=lambda item: item[0] or 0):
                at = max(0, (message[0] or start) - start)
                self.write(text[:at])
                text = text[at:]
                start += at
                self._show_message(message[1], message[2])
                self.pending.remove(message)

            self.write(text)
            self.cursor = page.get("cursor", self.cursor)

            if not page.get("more"):
                break

        state = page.get("state") or mine.get("state")

        if state != self.state:
            self.write(f"\n\033[2m── {self.session}: {state} ──\033[0m\n")
            self.state = state

        return state


def watch(client, state_dir, session=None, *, interval=1.0, tail=4000, once=False,
          out=sys.stdout, sleep=time.sleep):
    """Follow `session`, or each newest running session in turn."""
    waiting = False

    while True:
        current = session

        if current is None:
            current = (newest_running(client.call("list_sessions", {})
                                      .get("bridge_sessions") or ()) or {}).get("session")

        if current is None:
            if not waiting:
                out.write("\033[2m── no bridge session is running: waiting for one ──\033[0m\n")
                out.flush()
                waiting = True

            if once:
                return 0

            sleep(interval * 2)
            continue

        waiting = False
        follower = Follower(client, current, state_dir, out, tail)

        while True:
            state = follower.poll()

            if once:
                return 0

            if str(state).startswith("exited"):
                break

            sleep(interval)

        if session is not None:
            return 0

        # The next session is followed from its start.
        tail = -1


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="spear-connect watch",
        description="Follow a SPEAR session started from ChatGPT (read-only).")
    parser.add_argument("session", nargs="?", help="a bridge session id; default: "
                        "the newest running one, waiting for one if none")
    parser.add_argument("--state-dir", default=os.environ.get("SPEAR_STATE_DIR", "/state"))
    parser.add_argument("--url", default=os.environ.get("SPEAR_BRIDGE_URL", DEFAULT_URL))
    parser.add_argument("--interval", type=float, default=1.0, help="seconds between polls")
    parser.add_argument("--tail", type=int, default=4000,
                        help="console characters shown from before the start (-1: all)")
    parser.add_argument("--once", action="store_true", help="print what is there, then stop")
    args = parser.parse_args(argv)

    if args.session is not None and not args.session.replace("-", "").isalnum():
        parser.error("a session id is letters and digits")

    try:
        client = Client(args.url, load_token(args.state_dir))
        return watch(client, args.state_dir, args.session, interval=args.interval,
                     tail=args.tail, once=args.once)
    except KeyboardInterrupt:
        sys.stdout.write("\n")
        return 130
    except WatchError as exc:
        sys.stderr.write(f"spear-connect watch: {exc}\n")
        return 1


if __name__ == "__main__":
    sys.exit(main())
