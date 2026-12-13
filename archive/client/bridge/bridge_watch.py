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
import shutil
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


class BridgeUnreachable(WatchError):
    """A failure that may pass: no answer, a timeout, a server error."""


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
            kind = BridgeUnreachable if exc.code >= 500 else WatchError
            raise kind(f"the bridge answered HTTP {exc.code}"
                       + (" (wrong token?)" if exc.code in (401, 403) else ""))
        except (urllib.error.URLError, OSError) as exc:
            raise BridgeUnreachable(f"no bridge at {self.url} "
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

    #: Off a terminal, how often a changed progress line is printed, and
    #: after how long without a finished line the watcher says it is alive.
    LIVE_EVERY = 10.0
    HEARTBEAT = 30.0

    def __init__(self, client, session, state_dir, out, tail, *, live=None,
                 clock=time.monotonic):
        self.client = client
        self.live = out.isatty() if live is None else live
        self.clock = clock
        self.shown_live = ""
        self.live_printed = ""
        self.live_at = float("-inf")
        self.progress_at = clock()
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

    def _clear_live(self):
        if self.live and self.shown_live:
            self.write("\r\033[K")
            self.shown_live = ""

    def notice(self, text):
        """A line of the watcher's own, never mixed into the progress line."""
        self._clear_live()
        self.write(f"\033[2m── {text} ──\033[0m\n")

    def _finished(self, text, start):
        """Finished console lines, each once, with the messages sent among them."""
        for message in sorted((item for item in self.pending
                               if item[0] is None or item[0] <= start + len(text)),
                              key=lambda item: item[0] or 0):
            at = max(0, (message[0] or start) - start)
            self._clear_live()
            self.write(text[:at])
            text = text[at:]
            start += at
            self._show_message(message[1], message[2])
            self.pending.remove(message)

        if text:
            self._clear_live()
            self.write(text)

    def _progress(self, line, state):
        """The line being drawn: a spinner, its time and token count."""
        line = line.rstrip()

        if self.live:
            width = max(20, shutil.get_terminal_size((100, 24)).columns - 12)
            stamp = time.strftime("%H:%M:%S")
            shown = f"{line[:width]}\033[2m  ⟳ {stamp}\033[0m"

            if shown != self.shown_live:
                self.write("\r\033[K" + shown)
                self.shown_live = shown

            return

        now = self.clock()

        if line and line != self.live_printed and now - self.live_at >= self.LIVE_EVERY:
            self.write(f"… {line.strip()}\n")
            self.live_printed, self.live_at = line, now
            self.progress_at = now
        elif state == "running" and now - self.progress_at >= self.HEARTBEAT:
            self.notice(f"{self.session}: running, no new output for "
                        f"{int(now - self.progress_at)}s")
            self.progress_at = now

    def poll(self):
        """Print what is new; the session's state after it.

        The console is not append-only: a progress line is redrawn in place
        (\\r, erase), and the bridge's cleaned text keeps only its last
        drawing, so the text after the last newline changes, and may shrink,
        from one read to the next. Only finished lines advance the cursor;
        the unfinished one is read again every time and shown as it is now.
        """
        listed = self.client.call("list_sessions", {})
        mine = next((item for item in listed.get("bridge_sessions") or ()
                     if item.get("session") == self.session), None)

        if mine is None:
            raise WatchError(f"the bridge has no session {self.session}")

        aligned = True

        if self.cursor is None:
            end = int(mine.get("console_chars") or 0)
            self.cursor = max(0, end - self.tail) if self.tail >= 0 else 0
            aligned = self.cursor == 0
            self.write(f"\033[2m── following {self.session} in {mine.get('cwd')} "
                       f"(started {mine.get('started')}, {mine.get('messages_sent')} "
                       f"messages sent){' — last ' + str(self.tail) + ' chars' if self.cursor else ''}"
                       f" · Ctrl-C stops watching, not the session ──\033[0m\n")

        self.pending += self._messages()
        text, cursor = "", self.cursor

        while True:
            page = self.client.call("read_output", {"session": self.session,
                                                    "cursor": cursor,
                                                    "max_chars": PAGE})
            text += page.get("output", "")
            cursor = page.get("cursor", cursor)

            if not page.get("more"):
                break

        # A tail that starts inside a line starts at the next one.

        if not aligned:
            skip = text.find("\n") + 1
            text, self.cursor = text[skip:], self.cursor + skip

        cut = text.rfind("\n") + 1

        if cut:
            self._finished(text[:cut], self.cursor)
            self.cursor += cut
            self.progress_at = self.clock()

        state = page.get("state") or mine.get("state")

        if state != self.state:
            self.notice(f"{self.session}: {state}")
            self.state = state

        self._progress(text[cut:], state)

        return state


def watch(client, state_dir, session=None, *, interval=1.0, tail=4000, once=False,
          out=sys.stdout, sleep=time.sleep, live=None):
    """Follow `session`, or each newest running session in turn."""
    waiting = False
    unreachable = False

    while True:
        current = session

        if current is None:
            try:
                listed = client.call("list_sessions", {})
            except BridgeUnreachable as exc:
                if once:
                    raise

                if not unreachable:
                    out.write(f"\033[2m── {exc}; retrying ──\033[0m\n")
                    out.flush()
                    unreachable = True

                sleep(min(10.0, interval * 4))
                continue

            if unreachable:
                out.write("\033[2m── the bridge answers again ──\033[0m\n")
                out.flush()
                unreachable = False

            current = (newest_running(listed.get("bridge_sessions") or ())
                       or {}).get("session")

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
        follower = Follower(client, current, state_dir, out, tail, live=live)
        failing = 0
        gone = False

        while True:
            try:
                state = follower.poll()
            except BridgeUnreachable as exc:
                if once:
                    raise

                if not failing:
                    follower.notice(f"{exc}; retrying")

                failing += 1

                sleep(min(10.0, interval * 2 ** min(failing, 4)))
                continue
            except WatchError:
                # A restarted bridge has none of its former sessions.
                if session is not None or not failing:
                    raise

                follower.notice(f"{current} is gone from the bridge")
                gone = True
                break

            if failing:
                follower.notice("the bridge answers again")
                failing = 0

            if once:
                return 0

            if str(state).startswith("exited"):
                break

            sleep(interval)

        follower._clear_live()

        if session is not None:
            return 0

        if gone:
            continue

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
