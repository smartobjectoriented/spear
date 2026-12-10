# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Track repeated observations across tools for advisory reasoning.

Equivalent unchanged reads and searches may indicate circling, but a
re-read can be legitimate. The coding runtime never refuses a read merely
because this ledger has seen it before.
"""

from __future__ import annotations

import os
import re
import shlex

#: How many times one turn may be sent back to the evidence it already holds.
#: Bounded like every other redirect: a redirect costs a round, and one that
#: changes nothing twice will not change anything on the third. 0 disables.
REDIRECTS = int(os.environ.get("SPEAR_EVIDENCE_REDIRECTS", "2"))

#: Consecutive observations of ground already observed that trip the redirect.
#: One re-read can be a legitimate double-check; three of them in a row, with
#: nothing changed since the first, is a turn circling instead of working.
STALE = 3

_SHELL_SYNTAX = re.compile(r"[|;&<>`$(){}\n]")
_SED_RANGE = re.compile(r"^(\d+)(?:,(\d+|\$))?p$")
_GREP_MEANING = frozenset("ivwxFEPr")


def _lines(path: str) -> int:
    try:
        with open(path, "rb") as handle:
            return sum(1 for _ in handle)
    except OSError:
        return 0


def _state(path: str):
    try:
        state = os.stat(path)
    except OSError:
        return None

    return (state.st_size, state.st_mtime_ns) if os.path.isfile(path) else "dir"


def _span(path: str, start: int, end: int | None):
    state = _state(path)

    if state is None or state == "dir":
        return None

    total = _lines(path)

    return ("lines", os.path.realpath(path), state, max(1, start),
            total if end is None else min(end, total))


def _search(pattern: str, path: str, flags: str, generation: int):
    state = _state(path)

    if state is None:
        return None

    return ("search", pattern, os.path.realpath(path), "".join(sorted(set(flags))),
            generation if state == "dir" else state)


def _terminal(command: str, cwd: str, generation: int):
    if not command or _SHELL_SYNTAX.search(command):
        return None

    try:
        words = shlex.split(command)
    except ValueError:
        return None

    if not words:
        return None

    program, args = os.path.basename(words[0]), words[1:]

    def at(path):
        return path if os.path.isabs(path) else os.path.join(cwd, path)

    if program in ("cat", "nl"):
        if any(word.startswith("-") and word not in ("-n", "-b", "-ba", "--")
               for word in args):
            return None

        keys = [_span(at(word), 1, None) for word in args if not word.startswith("-")]
    elif program == "sed" and len(args) == 3 and args[0] == "-n":
        match = _SED_RANGE.match(args[1])

        if not match:
            return None

        start = int(match.group(1))
        end = (None if match.group(2) == "$"
               else int(match.group(2) or start))
        keys = [_span(at(args[2]), start, end)]
    elif program == "head":
        count, rest = 10, list(args)

        if rest and re.fullmatch(r"-\d+", rest[0]):
            count, rest = int(rest[0][1:]), rest[1:]
        elif len(rest) > 1 and rest[0] == "-n" and rest[1].isdigit():
            count, rest = int(rest[1]), rest[2:]

        if not rest or any(word.startswith("-") for word in rest):
            return None

        keys = [_span(at(path), 1, count) for path in rest]
    elif program in ("grep", "rg", "egrep", "fgrep"):
        flags, operands = "", []

        for word in args:
            if word.startswith("--"):
                return None
            if word.startswith("-") and not operands:
                flags += "".join(c for c in word[1:] if c in _GREP_MEANING)
            else:
                operands.append(word)

        if len(operands) < 2:
            return None

        pattern = operands[0]
        keys = [_search(pattern, at(path), flags, generation) for path in operands[1:]]
    else:
        return None

    return keys if keys and all(keys) else None


def observations(name: str, arguments, *, cwd: str, resolve,
                 generation: int) -> list | None:
    """The observations one call would make, or None when it is not a pure
    read of known targets (and so is never refused here)."""
    try:
        if name == "read_file":
            path = resolve(str(arguments.get("path") or ""))
            offset = max(1, int(arguments.get("offset") or 1))
            limit = max(1, int(arguments.get("limit") or 500))
            key = _span(path, offset, offset + limit - 1)
            return [key] if key else None

        if name == "search_files":
            if str(arguments.get("target") or "content") != "content":
                return None
            path = resolve(str(arguments.get("path") or "."))
            key = _search(str(arguments.get("pattern") or ""), path,
                          str(arguments.get("file_glob") or ""), generation)
            return [key] if key else None

        if name == "terminal":
            return _terminal(str(arguments.get("command") or ""), cwd, generation)
    except Exception:                       # noqa: BLE001 -- a policy refusal
        return None                         # of the path is not ours to judge

    return None


class Ledger:
    """Equivalent observations this turn, and the change generation."""

    def __init__(self, redirects: int = REDIRECTS):
        self.redirects = max(0, int(redirects))
        self.seen: dict = {}
        self.generation = 0
        self._stale = 0
        self._redirects = 0

    @staticmethod
    def _describe(key) -> str:
        what = key[0]

        if what == "lines":
            return f"lines {key[3]}-{key[4]} of {key[1]}"
        if what == "search":
            return f"a search for '{key[1][:80]}' in {key[2]}"

        return "this target"

    def observed(self, keys, tool: str) -> None:
        """One call's observations, and the run of them gained no new ground.

        A call that showed anything the turn did not hold -- one new region,
        one new search target -- is fresh and resets the run; a call whose
        every key was already seen at the same state observes nothing new and
        counts towards the redirect below. Any mutation resets it too.
        """
        fresh = any(self.seen.get(key, (0, ()))[0] == 0 for key in keys or ())

        self._stale = 0 if fresh else self._stale + 1

        for key in keys or ():
            count, tools = self.seen.get(key, (0, frozenset()))
            self.seen[key] = (count + 1, tools | {tool})

    def redirect(self) -> str:
        """The evidence the turn already holds, as a demand to use it, or "".

        A run of STALE successful repeated observations may indicate circling.
        The model can decide whether more observation is useful.
        Bounded like every redirect in the runtime, and disabled with
        SPEAR_EVIDENCE_REDIRECTS=0.
        """
        if (self._stale < STALE or self.redirects < 1
                or self._redirects >= self.redirects):
            return ""

        self._redirects += 1
        self._stale = 0
        known = ", ".join(self._describe(key) for key in sorted(self.seen)[:6])

        return (
            "Recent successful observations repeat unchanged ground: "
            f"{known}. Reassess whether another read is useful. If a specific "
            "fact remains unclear, read it or choose a more discriminating "
            "experiment; otherwise use the evidence already obtained. "
            "This is advisory: reading remains available and no edit is "
            "required merely to demonstrate progress.")

    def changed(self) -> None:
        self.generation += 1
        self._stale = 0
