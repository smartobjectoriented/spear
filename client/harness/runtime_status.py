"""`spear-status`: what this session runs on, answered by SPEAR itself.

The sandbox starts every command with a cleared environment and binds only
what the command names, so a turn cannot see its own model, mode, bridge or
supervisor from the shell. The control plane answers this command from the
session's own process instead, and never hands it to a shell. It states no
credential: endpoints and file locations, never keys or tokens.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Callable, Mapping

COMMAND = "spear-status"

#: The line that tells the model the command exists.
HINT = ("\n\n## SPEAR runtime\n\n`spear-status` in the terminal, on its own, prints this "
        "session's runtime: execution mode, model and endpoint, sandbox, workspace, "
        "the bridge session and the local supervisor's state. Files outside the "
        "workspace are readable by absolute path; credentials are never shown.\n")


def _read(path: Path, limit: int = 200) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace").strip()[:limit]
    except OSError:
        return ""


def _alive(pid_file: Path, needle: str) -> int | None:
    """The pid recorded in `pid_file`, while it still runs `needle`."""

    try:
        pid = int(_read(pid_file) or "0")
        cmdline = Path(f"/proc/{pid}/cmdline").read_bytes().replace(b"\0", b" ")
    except (ValueError, OSError):
        return None

    return pid if pid > 0 and needle.encode() in cmdline else None


def _bridge(state: Path) -> list[str]:
    session = os.environ.get("SPEAR_BRIDGE_SESSION", "")
    group = os.environ.get("SPEAR_BRIDGE_GROUP", "")
    run = Path(os.environ.get("SPEAR_CONNECT_RUN", "/tmp/spear-connect"))
    pid = _alive(run / "bridge.pid", "chatgpt_bridge.py")
    sessions = state / "bridge" / "sessions"
    count = sum(1 for _ in sessions.iterdir()) if sessions.is_dir() else 0
    lines = [f"  bridge        {'running (pid %d)' % pid if pid else 'not seen from here'}; "
             f"sessions mode {_read(state / 'connect' / 'mode') or 'unset'}, "
             f"thinking {_read(state / 'connect' / 'thinking') or 'unset'}"]

    if session:
        lines.append(f"  this session  bridge session {session}"
                     + (f", supervision group {group}" if group else "")
                     + f"; console {sessions / session / 'console.log'}")
    else:
        lines.append("  this session  not started by the bridge")

    lines.append(f"  on record     {count} bridge sessions under {sessions}")

    return lines


def _supervisor(state: Path) -> list[str]:
    home = state / "supervisor"
    run = Path(os.environ.get("SPEAR_SUPERVISOR_RUN", "/tmp/spear-supervisor"))
    pid = _alive(run / "supervisor.pid", "local_supervisor.py")
    lines = [f"  supervisor    {'running (pid %d)' % pid if pid else 'not running'}; "
             f"state {home}"]

    try:
        record = json.loads((home / "state.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return lines + ["                no plan recorded"]

    items = record.get("items") or []
    done = sum(1 for item in items if item.get("state") == "passed")
    lines.append(f"                controller {record.get('controller')}"
                 + (f" ({record['stop_reason']})" if record.get("stop_reason") else "")
                 + f", worker {record.get('session')}, {done}/{len(items)} items passed")

    for item in items:
        if item.get("state") not in ("ready", "passed"):
            lines.append(f"                {item.get('id')}: {item.get('state')}"
                         + (f" ({item['reason']})" if item.get("reason") else ""))

    return lines


class Door:
    """Answers `spear-status` from the facts the session hands it."""

    def __init__(self, facts: Callable[[], Mapping[str, object]]):
        self._facts = facts

    def run(self, command: str) -> tuple[int, str]:
        from harness import host_commands

        words, problem = host_commands.words(command, COMMAND)

        if problem:
            return 2, problem

        if len(words) > 1:
            return 2, f"{COMMAND} takes no arguments."

        facts = dict(self._facts())
        state = Path(os.environ.get("SPEAR_STATE_DIR") or facts.get("state_dir") or "/state")
        lines = ["SPEAR runtime"]

        for label, key in (("code", "code"), ("mode", "mode"), ("model", "model"),
                           ("endpoint", "endpoint"), ("thinking", "thinking"),
                           ("workspace", "workspace"), ("terminal cwd", "cwd"),
                           ("sandbox", "sandbox")):
            if facts.get(key):
                lines.append(f"  {label:<13} {facts[key]}")

        lines.append(f"  state         {state}")
        lines += _bridge(state)
        lines += _supervisor(state)
        lines.append("  reads         outside the workspace by absolute path, read-only; "
                     "credential files are refused and masked")

        return 0, "\n".join(lines)
