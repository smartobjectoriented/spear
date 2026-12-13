"""The supervisor's own durable state: journal and journal-lock, atomic.

One JSON document holds the whole state, replaced atomically (temp file,
fsync, rename, fsync of the directory) after every change, and one journal
file records every step as an appended JSON line for the operator to read.
Two locks guard it: an flock held for the life of the process on the state
directory (no second controller runs against the same directory), and a
canonical per-worker lease (no second controller anywhere on this machine
dispatches to the same bridge worker). The lease does NOT exclude a manual
bridge send or a ChatGPT-driven turn, and does not span two URLs that name
the same bridge; both are documented limits, not enforced ones.

No token, no plan content and no console text is written here beyond what the
operator's own plan file already holds; the journal records ids, states and
counts only.
"""

from __future__ import annotations

import fcntl
import hashlib
import json
import os
import tempfile
import time
from pathlib import Path

SCHEMA_VERSION = 1


class SupervisorLockError(RuntimeError):
    """Another controller already holds the lock on this directory."""


class WorkerLease:
    """The canonical per-worker lease: one controller per bridge worker.

    The lock file is named by a hash of the (bridge URL, session) pair and
    lives under a root that is the same for every controller on this
    machine -- not under the controller's own state directory -- so two
    controllers started from different directories cannot dispatch to the
    same worker at the same time.

    What it does NOT enforce, and never claims: a manual `send` through
    the bridge, or a turn driven from ChatGPT, is no lease holder's
    business -- the supervisor catches those as an unexpected turn when it
    verifies its own dispatch against the baseline it recorded before the
    send. And two URLs that name the same bridge are two hashes: the lease
    is per (URL, session), not per worker process.
    """

    def __init__(self, root, url, session):
        key = hashlib.sha256(f"{url}\n{session}".encode("utf-8")).hexdigest()[:32]
        self.root = Path(root)
        self.path = self.root / f"worker-{key}.lock"
        self._stream = None

    def acquire(self):
        """The lease, for this process, or a SupervisorLockError."""
        self.root.mkdir(parents=True, mode=0o700, exist_ok=True)
        os.chmod(self.root, 0o700)
        descriptor = os.open(self.path, os.O_RDWR | os.O_CREAT, 0o600)

        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            os.close(descriptor)
            raise SupervisorLockError(
                f"another supervisor already holds the lease on the worker "
                f"at {self.path.parent}") from exc

        self._stream = os.fdopen(descriptor, "w")
        self._stream.write(str(os.getpid()))
        self._stream.truncate()
        self._stream.flush()

    def release(self):
        if self._stream is not None:
            try:
                fcntl.flock(self._stream.fileno(), fcntl.LOCK_UN)
            finally:
                self._stream.close()
                self._stream = None


def _atomic_write(path: Path, data: bytes) -> None:
    descriptor, temporary = tempfile.mkstemp(prefix=".sup-", dir=path.parent)

    try:
        os.fchmod(descriptor, 0o600)

        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())

        os.replace(temporary, path)

        # The directory is fsynced too: without it the rename itself can be
        # lost in a crash, leaving the state written but not present.

        directory_fd = os.open(path.parent, os.O_RDONLY)

        try:
            os.fsync(directory_fd)
        finally:
            os.close(directory_fd)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


class Journal:
    """The state document and the step journal, in one directory."""

    def __init__(self, directory, clock=time.time):
        self.root = Path(directory)
        self.root.mkdir(parents=True, mode=0o700, exist_ok=True)
        os.chmod(self.root, 0o700)
        self.state_path = self.root / "state.json"
        self.journal_path = self.root / "journal.jsonl"
        self.lock_path = self.root / "controller.lock"
        self._clock = clock
        self._lock_stream = None

    def acquire(self):
        """The one controller lock on this directory, for this process.

        The file is created, never replaced: a second controller that found
        it gone and recreated it would take the lock of a different inode
        than the first one holds.
        """
        descriptor = os.open(self.lock_path, os.O_RDWR | os.O_CREAT, 0o600)

        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            os.close(descriptor)
            raise SupervisorLockError(
                f"a supervisor already runs against {self.root}") from exc

        self._lock_stream = os.fdopen(descriptor, "w")
        self._lock_stream.write(str(os.getpid()))
        self._lock_stream.truncate()
        self._lock_stream.flush()

    def release(self):
        if self._lock_stream is not None:
            try:
                fcntl.flock(self._lock_stream.fileno(), fcntl.LOCK_UN)
            finally:
                self._lock_stream.close()
                self._lock_stream = None

    def load(self):
        """The persisted state, or an empty one when none was written."""
        try:
            data = json.loads(self.state_path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            return None
        except (OSError, ValueError) as exc:
            raise SupervisorLockError(
                f"unreadable supervisor state {self.state_path}: {exc}") from exc

        if not isinstance(data, dict) or data.get("schema_version") != SCHEMA_VERSION:
            raise SupervisorLockError(
                f"supervisor state {self.state_path} is not this schema")

        return data

    def save(self, state):
        data = json.dumps(state, ensure_ascii=False, sort_keys=True,
                          indent=1).encode("utf-8")
        _atomic_write(self.state_path, data)

    def record(self, event):
        """One step of the journal, appended and fsynced.

        A torn final line (a crash mid-append) is dropped by the reader, so
        the journal is appended with a plain write of one complete line.
        """
        event = {"at": self._clock(), **event}
        line = json.dumps(event, ensure_ascii=False, sort_keys=True) + "\n"

        with open(self.journal_path, "a", encoding="utf-8") as stream:
            stream.write(line)
            stream.flush()
            os.fsync(stream.fileno())

    def read_journal(self, limit=1000):
        """The recorded steps, oldest first, a torn last line dropped."""
        try:
            raw = self.journal_path.read_text(encoding="utf-8")
        except FileNotFoundError:
            return []

        found = []

        for line in raw.splitlines():
            if not line:
                continue

            try:
                found.append(json.loads(line))
            except ValueError:
                # Only the last line may be torn; anything before it that
                # does not parse means the journal was tampered with.

                if line is raw.splitlines()[-1]:
                    break

                raise

        return found[-limit:]