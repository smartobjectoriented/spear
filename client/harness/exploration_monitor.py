"""Advisory exploration monitor; never changes authorization or verdicts."""
from __future__ import annotations

import hashlib
import os
import shlex
from collections import deque
from dataclasses import dataclass

DEFAULT_THRESHOLD = 24
DEFAULT_MAX_GAP = 256
MAX_IDENTITIES = 256
_INSPECTION = frozenset("cat head tail sed nl less more bat wc stat file od hexdump xxd strings cut awk grep rg ls tree find diff".split())


def _digest(value: str) -> str:
    return hashlib.sha256(value.encode("utf-8", "replace")).hexdigest()


def is_inspection(name, arguments):
    """Diagnostic heuristic only; classification never affects progress."""
    if name in ("read_file", "search_files"):
        return True
    command = arguments.get("command")
    if not isinstance(command, str):
        return False
    try:
        words = shlex.split(command)
    except ValueError:
        return False
    if words and words[0] == "cd" and "&&" in words:
        words = words[words.index("&&") + 1:]
    return bool(words) and os.path.basename(words[0]) in _INSPECTION


@dataclass(frozen=True)
class ExplorationAdvisory:
    actions: int
    inspections: int
    failures: int
    repeated_results: int
    recent_distinct_results: int

    def diagnostic(self):
        return (f"{self.actions} actions since an observed change or relevant "
                f"successful verification ({self.inspections} inspections, "
                f"{self.failures} failed attempts, {self.repeated_results} "
                f"repeated results in the recent evidence window). "
                "Reassess the remaining uncertainty. If sufficient evidence "
                "exists, implement the smallest justified change and validate it. "
                "Otherwise identify the specific missing fact or blocker and "
                "choose a different way to obtain it. Do not edit merely to "
                "satisfy this advisory.")


class ExplorationMonitor:
    def __init__(self, *, implementation_task=False, threshold=DEFAULT_THRESHOLD,
                 max_gap=DEFAULT_MAX_GAP):
        if (type(threshold) is not int or type(max_gap) is not int
                or threshold < 2 or max_gap < threshold):
            raise ValueError("invalid exploration nudge spacing")
        self.implementation_task = bool(implementation_task)
        self.threshold = threshold
        self.max_gap = max_gap
        self._results = deque(maxlen=MAX_IDENTITIES)
        self._reset()

    def _reset(self):
        self.actions = self.inspections = self.failures = self.repeated = 0
        self._results.clear()
        self._gap = self.threshold
        self._next = self.threshold

    def observe(self, name, arguments, result, *, ok, mutation=False,
                verification=False):
        if not self.implementation_task:
            return None
        if mutation or (ok and verification):
            self._reset()
            return None
        self.actions += 1
        self.inspections += int(is_inspection(name, arguments))
        self.failures += int(not ok)
        if ok:
            digest = _digest(result)
            if digest in self._results:
                self.repeated += 1
                self._results.remove(digest)
            self._results.append(digest)
        if self.actions < self._next:
            return None
        self._next = self.actions + self._gap
        self._gap = min(self._gap * 2, self.max_gap)
        return ExplorationAdvisory(self.actions, self.inspections, self.failures,
                                   self.repeated, len(self._results))

    def to_dict(self):
        """Aggregate metrics only; never expose commands, paths or digests."""
        return {"actions": self.actions, "inspections": self.inspections,
                "failures": self.failures, "repeated_results": self.repeated,
                "recent_distinct_results": len(self._results)}
