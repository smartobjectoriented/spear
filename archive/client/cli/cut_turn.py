"""What the history keeps of a turn that ended without its answer."""

from __future__ import annotations

from collections.abc import Sequence


def cut_turn_reply(response: str, tool_log: Sequence[str], reason: str) -> str | None:
    """The assistant entry a cut or interrupted turn leaves, or None.

    Without one, the next turn starts from nothing and /fix finds no exchange
    to correct, though a turn that ran 150 tool calls and concluded nothing is
    the one most worth a correction.
    """

    if response.strip():
        return response.strip()

    if not tool_log:
        return None

    return (f"[turn cut: {reason} after {len(tool_log)} tool calls. "
            f"Work already done this turn:\n"
            + "\n".join(tool_log[-3:])[:1200]
            + "\n]")
