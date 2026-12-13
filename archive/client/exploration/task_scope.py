"""Task focus is behavioral guidance, never an authorization boundary."""
from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import PurePosixPath


@dataclass(frozen=True)
class TaskScope:
    root: str
    scope_id: str
    objective: str
    focus: tuple[str, ...] = ()
    non_goals: tuple[str, ...] = ()

    def prompt_note(self):
        return ("\n\n## Operator task focus (advisory, not access control)\n"
                f"Task: {self.scope_id}\nObjective: {self.objective}\n"
                "Initial focus: " + (", ".join(self.focus) or "follow the objective") +
                "\nNon-goals: " + ("; ".join(self.non_goals) or "none specified") +
                "\nExplore dependencies, use existing tools, build and test normally. "
                "Keep changes relevant to the objective. A necessary change outside "
                "the initial focus is legitimate: explain its causal connection, "
                "prefer the smallest useful extension and report it in the final answer. "
                "Record unrelated findings separately rather than repairing them by default. "
                "Do not treat this guidance as a filesystem permission or refuse "
                "a useful operation merely because its path is outside the focus.\n")

    def outside_focus(self, paths):
        """Known project changes outside initial focus; not a complete change audit."""
        if not self.focus:
            return ()
        outside = []
        for path in paths:
            if not isinstance(path, str) or not path:
                continue
            absolute = os.path.abspath(os.path.join(self.root, path))
            relative = os.path.relpath(absolute, self.root)
            if relative == ".." or relative.startswith("../") or relative == ".":
                # External scratch and other roots are not classified here.
                continue
            if not any(relative == f.rstrip("/") or
                       (f.endswith("/") and relative.startswith(f))
                       for f in self.focus):
                if relative not in outside:
                    outside.append(relative)
        return tuple(outside)


class ScopeMonitor:
    """A bounded, non-blocking reminder after observed changes."""
    def __init__(self, scope):
        self.scope = scope
        self._seen = set()

    def observe(self, paths):
        new = tuple(p for p in self.scope.outside_focus(paths) if p not in self._seen)
        if not new or len(self._seen) >= 256:
            return None
        self._seen.update(new[:256 - len(self._seen)])
        return new[:8]

    def diagnostic(self, paths):
        return ("Task focus review: observed project changes outside the initial focus: "
                + json.dumps(paths, ensure_ascii=True)
                + ". Check whether they are causally necessary for the objective. "
                "If so, continue and explain the extension; otherwise avoid further "
                "unrelated work and report the finding. No permission has changed.")


def parse_scope(text, root):
    if len(text) > 32768:
        raise ValueError("scope exceeds 32768 characters")

    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("duplicate scope field: " + key)
            result[key] = value
        return result

    raw = json.loads(text, object_pairs_hook=unique)
    if not isinstance(raw, dict) or not {"id", "objective"} <= raw.keys() or raw.keys() - {
            "id", "objective", "focus", "non_goals"}:
        raise ValueError("scope requires id and objective; optional focus and non_goals")

    def field(value, limit):
        if not isinstance(value, str) or not value.strip() or len(value) > limit:
            raise ValueError("invalid scope text")
        return value.strip()

    def sequence(key, limit):
        values = raw.get(key, [])
        if not isinstance(values, list) or len(values) > 64:
            raise ValueError("invalid scope list: " + key)
        return tuple(field(v, limit) for v in values)

    focus = sequence("focus", 1024)
    for path in focus:
        if (PurePosixPath(path).is_absolute() or
                any(part in ("", ".", "..") for part in path.rstrip("/").split("/"))):
            raise ValueError("focus paths must be project-relative files or subtrees ending in /")
    return TaskScope(os.path.realpath(root), field(raw["id"], 128),
                     field(raw["objective"], 4096), focus, sequence("non_goals", 1024))
