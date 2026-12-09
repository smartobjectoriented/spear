"""The session's private /tmp, shared by the sandbox and the file tools.

One host directory per SPEAR process, mode 0700, removed at exit. The
sandbox binds it at /tmp for every command, and the typed file tools map
/tmp/... onto it, so a file written by either is seen by the other. Neither
the host's /tmp nor another session's is reachable through it.
"""

from __future__ import annotations

import atexit
import os
import shutil
import tempfile
import threading
from pathlib import Path

#: Where commands and file tools see the scratch.
SANDBOX_TMP = "/tmp"

_lock = threading.Lock()
_directory: Path | None = None


def _parent() -> Path:
    """Where sessions keep their scratch: outside the host's /tmp, so the
    sandbox can show it under its own path without nesting it in itself."""
    configured = os.environ.get("SPEAR_SCRATCH_ROOT")

    if configured:
        return Path(configured).expanduser()

    cache = os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache")
    return Path(cache) / "spear" / "scratch"


def _prune(parent: Path) -> None:
    """Remove the scratch of sessions whose process is gone (a crash or a
    kill skips atexit)."""
    for entry in parent.iterdir():
        pid = entry.name.split("-", 1)[0]

        if not pid.isdigit() or int(pid) == os.getpid():
            continue

        try:
            os.kill(int(pid), 0)
        except ProcessLookupError:
            shutil.rmtree(entry, ignore_errors=True)
        except OSError:
            pass


def directory(create: bool = True) -> Path | None:
    """The host directory behind /tmp, created on first use."""
    global _directory

    with _lock:
        if _directory is None and create:
            try:
                parent = _parent()
                parent.mkdir(parents=True, exist_ok=True, mode=0o700)
                _prune(parent)
                made = tempfile.mkdtemp(prefix=f"{os.getpid()}-", dir=parent)
            except OSError:
                return None

            _directory = Path(made).resolve()
            atexit.register(shutil.rmtree, str(_directory), ignore_errors=True)

        return _directory


def to_host(path: str | Path) -> Path | None:
    """The host path behind a /tmp path or a path already in the scratch."""
    text = os.path.normpath(str(path))
    root = directory()

    if root is None or not os.path.isabs(text):
        return None

    # The host directory itself usually lives under the host's /tmp, so its
    # own path is recognised before the /tmp prefix is translated.

    candidate = Path(text)

    if candidate.is_relative_to(root):
        return candidate

    if text == SANDBOX_TMP or text.startswith(SANDBOX_TMP + "/"):
        rest = text[len(SANDBOX_TMP):].lstrip("/")
        return root / rest if rest else root

    return None


def foreign(path: str | Path) -> bool:
    """True for the scratch parent or another session's scratch in it."""
    parent = _parent().resolve()
    candidate = Path(os.path.normpath(str(path)))

    return (candidate == parent or candidate.is_relative_to(parent)) and not contains(candidate)


def parent() -> Path:
    return _parent().resolve()


def contains(host_path: str | Path) -> bool:
    root = directory(create=False)
    return root is not None and Path(host_path).is_relative_to(root)


def label(host_path: str | Path) -> str | None:
    """How a scratch file is named to the model: by its /tmp path."""
    root = directory(create=False)

    if root is None or not Path(host_path).is_relative_to(root):
        return None

    rest = Path(host_path).relative_to(root).as_posix()
    return SANDBOX_TMP if rest == "." else f"{SANDBOX_TMP}/{rest}"


#: The files the coding core's terminal wrapper keeps in its `mktemp -d`.
_WRAPPER_FILES = frozenset({"snap", "inner", "out", "cwd", "env"})


def sweep_wrappers() -> None:
    """Remove the terminal wrapper's per-command directories.

    The core makes one per command and never removes it; left alone they
    fill the session's /tmp listing. Only a directory holding the wrapper's
    own files and nothing else is removed, so a model's mktemp -d stays.
    """
    root = directory(create=False)

    if root is None:
        return

    for entry in root.glob("tmp.*"):
        try:
            names = {child.name for child in entry.iterdir()}
        except OSError:
            continue

        if "inner" in names and names <= _WRAPPER_FILES:
            shutil.rmtree(entry, ignore_errors=True)
