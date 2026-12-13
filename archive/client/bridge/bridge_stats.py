"""One-shot statistics on a SPEAR session the ChatGPT bridge drives.

    bridge_stats.py [SESSION_ID] [--state-dir DIR] [--url URL]

Prints, and exits: the session's id, its state, its recorded start, how long
it has run while it is not exited (the record keeps the start, not the end),
the messages the bridge sent to it, and its recorded tool calls, counted by
their recorded status. Without a session id it shows the newest one still
running, or the newest one at all when none is running.

It reads, and never acts: list_sessions and tool_results, the bridge's
read-only tools, over its loopback endpoint and with its token, read from the
file the bridge keeps (never printed, never passed on a command line). What
the record does not keep — an end time, a per-model time, any token usage —
is labelled unavailable, never guessed. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path

try:
    from bridge import bridge_watch
except ImportError:
    # Run directly: the checkout's client directory is one above this file.
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    from bridge import bridge_watch

UNAVAILABLE = "unavailable"


class StatsError(Exception):
    pass


def select_session(sessions, requested=None):
    """The session to show: the one named, else the newest running, else the newest."""
    if requested is not None:
        found = next((item for item in sessions
                      if item.get("session") == requested), None)

        if found is None:
            raise StatsError(f"the bridge has no session {requested}")

        return found

    found = bridge_watch.newest_running(sessions)

    if found is None:
        found = max(sessions, key=lambda item: item.get("started", ""), default=None)

    if found is None:
        raise StatsError("no bridge session: the bridge has started none")

    return found


def tool_call_counts(client, session):
    """Whether any audit session is recorded, its tool calls, by recorded status."""
    pages, cursor = [], 0

    while True:
        page = client.call("tool_results", {"session": session, "cursor": cursor,
                                            "max_chars": 200000})
        pages.append(page.get("json", ""))
        cursor = page.get("cursor", cursor)

        if not page.get("more"):
            break

    recorded = json.loads("".join(pages)) or []
    counts = {}

    for entry in recorded:
        for call in entry.get("calls") or ():
            status = str(call.get("status") or "no status recorded")
            counts[status] = counts.get(status, 0) + 1

    return bool(recorded), sum(counts.values()), counts


def elapsed(started, state):
    """How long the session has run, from its recorded start.

    None when the record cannot say (an exited session keeps no end time).
    """
    if str(state).startswith("exited"):
        return None

    try:
        since = time.mktime(time.strptime(str(started), "%Y-%m-%dT%H:%M:%S"))
    except (TypeError, ValueError):
        return UNAVAILABLE

    seconds = max(0, int(time.time() - since))
    hours, minutes = divmod(seconds // 60, 60)
    seconds %= 60

    if hours:
        return f"{hours}h {minutes:02d}m {seconds:02d}s"

    if minutes:
        return f"{minutes}m {seconds:02d}s"

    return f"{seconds}s"


def render(record, has_record, total, counts):
    lines = [f"session   {record.get('session')}",
             f"state     {record.get('state')}",
             f"started   {record.get('started')}"]
    running = elapsed(record.get("started"), record.get("state"))

    if running is None:
        lines.append(f"elapsed   {UNAVAILABLE} (the record keeps the start, not the end)")
    elif running == UNAVAILABLE:
        lines.append(f"elapsed   {UNAVAILABLE} (no recorded start time)")
    else:
        lines.append(f"elapsed   {running} since the start")

    lines.append(f"cwd       {record.get('cwd')}")
    lines.append(f"messages  {record.get('messages_sent')} sent")

    if not has_record:
        lines.append("tool calls  unavailable "
                     "(no recorded audit session for this bridge session)")
    elif total == 0:
        lines.append("tool calls  0 recorded")
    else:
        by_status = ", ".join(f"{count} {status}"
                              for status, count in sorted(counts.items(),
                                                          key=lambda item: (-item[1], item[0])))
        lines.append(f"tool calls  {total} recorded: {by_status}")

    return lines


def stats(client, session=None, *, out=None):
    """Print the summary of `session`, or of the one selected for it."""
    out = sys.stdout if out is None else out
    sessions = client.call("list_sessions", {}).get("bridge_sessions") or ()
    record = select_session(sessions, session)
    has_record, total, counts = tool_call_counts(client, record.get("session"))
    out.write("\n".join(render(record, has_record, total, counts)) + "\n")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="spear-connect stats",
        description="One-shot statistics on a SPEAR session the bridge drives (read-only).")
    parser.add_argument("session", nargs="?", help="a bridge session id; default: "
                        "the newest running one, else the newest one at all")
    parser.add_argument("--state-dir", default=os.environ.get("SPEAR_STATE_DIR", "/state"))
    parser.add_argument("--url", default=os.environ.get("SPEAR_BRIDGE_URL",
                                                        bridge_watch.DEFAULT_URL))
    args = parser.parse_args(argv)

    if args.session is not None and not args.session.replace("-", "").isalnum():
        parser.error("a session id is letters and digits")

    try:
        client = bridge_watch.Client(args.url, bridge_watch.load_token(args.state_dir))
        return stats(client, args.session)
    except (StatsError, bridge_watch.WatchError) as exc:
        sys.stderr.write(f"spear-connect stats: {exc}\n")
        return 1


if __name__ == "__main__":
    sys.exit(main())
