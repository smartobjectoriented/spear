"""Stop a turn that keeps asking for what was already refused.

A refusal is deterministic: the same operation, against the same boundary,
is refused the same way every time. A turn in the Phase 13 benchmark issued
one refused `ls` of a directory outside its workspace 482 times, until the
round budget ran out. Three repetitions are not yet a loop -- seven runs
that repeated a refused call three times still finished correctly -- so the
limit is five, the smallest that stopped none of them.

Two calls are the same operation when they name the same tool, target and
refusal once spacing, quoting, a leading ./ and trailing slashes are set
aside, and the refusal's paths and numbers are masked.

A refusal for a missing capability is counted by the capability instead,
whatever the command: no spelling of a test run gets workspace:write in a
turn that does not have it, and a turn respelled one seven times. Two such
refusals under the same authorization (the session's mode and the turn's own
limit) stop the turn; a change of authorization starts the count again.
"""

from __future__ import annotations

import os
import re
from collections import Counter

LIMIT = int(os.environ.get("SPEAR_REFUSAL_REPEATS", "5"))
CAPABILITY_LIMIT = int(os.environ.get("SPEAR_CAPABILITY_REFUSALS", "2"))

_MISSING = re.compile(r"required capabilities are not allowed: ([a-z_:]+(?:, [a-z_:]+)*)")

_PATH = re.compile(r"(?:/[\w.@+-]+)+/?")
_NUMBER = re.compile(r"\d+")


def _target(name: str, arguments) -> str:
    arguments = arguments if isinstance(arguments, dict) else {}

    if name == "terminal":
        text = str(arguments.get("command") or "")
    else:
        text = str(arguments.get("path") or arguments.get("pattern") or "")

    text = re.sub(r"[\"']", "", text)
    text = re.sub(r"(?<![\w.])\./", "", text)
    text = re.sub(r"/+(?=\s|$)", "", text)

    return " ".join(text.split())


def _reason(result: str) -> str:
    first = str(result or "").strip().splitlines()[0] if str(result or "").strip() else ""

    return _NUMBER.sub("#", _PATH.sub("<path>", first))[:160]


def signature(name: str, arguments, result: str) -> tuple[str, str, str]:
    return name, _target(name, arguments), _reason(result)


def capability_signature(name: str, result: str, authorization) -> tuple[str, str, str] | None:
    """The operation a capability refusal stands for, or None for any other."""
    found = _MISSING.search(str(result or ""))

    if not found:
        return None

    return name, f"any command needing {found.group(1)}", f"authorization {authorization!r}"


class RefusalBreaker:
    """Counts refusals by operation; trips at `limit` of the same one."""

    def __init__(self, limit: int = LIMIT, capability_limit: int = CAPABILITY_LIMIT):
        self.limit = max(1, int(limit))
        self.capability_limit = max(1, int(capability_limit))
        self.counts: Counter = Counter()
        self.tripped: tuple[str, str, str] | None = None
        self.refusal = ""

    def observe(self, name: str, arguments, result: str, refused: bool,
                authorization=None) -> bool:
        if not refused or self.tripped is not None:
            return self.tripped is not None

        key = capability_signature(name, result, authorization)
        limit = self.capability_limit

        if key is None:
            key, limit = signature(name, arguments, result), self.limit

        self.counts[key] += 1

        if self.counts[key] >= limit:
            lines = str(result or "").strip().splitlines()
            self.tripped, self.refusal = key, (lines[0] if lines else "")[:800]

        return self.tripped is not None

    def conclusion(self) -> str:
        name, target, reason = self.tripped

        if target.startswith("any command needing "):
            return (f"I stopped: {self.counts[self.tripped]} commands were refused for the "
                    f"same missing capability ({target[len('any command needing '):]}), and "
                    f"nothing that decides it changed, so no other command could get it. The "
                    f"refusal was: {self.refusal}. The changes made before this point, if "
                    f"any, are listed above; the remaining step needs what the refusal names "
                    f"(a turn that allows it, or an operator decision).")

        return (f"I stopped: the same {name} operation ({target or 'no target'}) was "
                f"refused {self.counts[self.tripped]} times, and repeating it cannot change "
                f"that. The refusal was: {reason}. The changes made before this point, if "
                f"any, are listed above; the remaining step needs a different approach or "
                f"an operator decision.")
