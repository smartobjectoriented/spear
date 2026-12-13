# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""The effect boundary for file mutations: verify what landed, before success.

A write that returned without an exception has said only that the filesystem
accepted the call -- not that the file holds the intended bytes, and not that
a deletion removed anything. Every file mutation in SPEAR -- the typed tools
and the coding core's host ports alike -- passes through here, and success is
reported only from what was observed afterwards, in the same authorized
filesystem view the mutation ran in:

  CHANGED     the intended bytes are on disk (or, for a deletion, the path
              is verifiably absent);
  NOOP        the file already held exactly this state -- nothing was
              observed to change, and the audit and the evidence say so;
  FAILED      the operation raised and nothing was observed to land;
  PARTIAL     the operation raised and something was observed anyway -- a
              truncated write, a half-removed tree;
  UNVERIFIED  the operation raised nothing, and the readback does not match:
              the file may hold partial or foreign content.

A PARTIAL or UNVERIFIED outcome is a failure as far as the model is told,
but the observed effect is still recorded -- checkpoint, cache invalidation --
so recovery sees what actually happened and /undo still restores the
pre-mutation state. Nothing here fabricates success: the verdict comes from
reading the filesystem back, never from a tool's own claim.

Deliberately dependency-free, like tool_primitives: it imports nothing from
the CLI, so both the registry's handlers and the control plane's host ports
share exactly one implementation of what "the file changed" means.
"""

from __future__ import annotations

import os
from dataclasses import dataclass
from enum import StrEnum


class MutationEffect(StrEnum):
    CHANGED = "changed"
    NOOP = "noop"
    FAILED = "failed"
    PARTIAL = "partial"
    UNVERIFIED = "unverified"


@dataclass(frozen=True)
class MutationOutcome:
    """What one file mutation was OBSERVED to do.

    observed is whether the file's content differs from what it held before
    the call -- the one fact the checkpoint, the read caches and the evidence
    plane all need, whatever the verdict below turned out to be.

    recovery_failed says the checkpoint could not record an observed effect,
    so /undo does NOT hold what the file held before: the failure is part of
    the outcome and is never left to a trace line alone.
    """

    effect: MutationEffect
    path: str
    observed: bool
    detail: str = ""
    recovery_failed: bool = False

    @property
    def verified(self) -> bool:
        """Whether the outcome may be reported as a completed mutation.

        Only a CHANGED or NOOP effect whose recovery was recorded. A partial
        or unverified effect, and any effect the checkpoint failed to record,
        are failures as far as success is concerned -- the observed change
        stays visible to recovery, but it is never a completion.
        """
        return (self.effect in (MutationEffect.CHANGED, MutationEffect.NOOP)
                and not self.recovery_failed)


def _read_bytes(path: str) -> bytes | None:
    """The file's exact bytes, or None when it cannot be read back.

    An existing file that cannot be read compares unequal to everything, so
    it is never mistaken for a verified write.
    """
    try:
        with open(path, "rb") as handle:
            return handle.read()
    except OSError:
        return None


def _signature(path: str) -> tuple | None:
    """What tells one state of a file from the next; None when it is gone.
    A file that cannot be looked at compares unequal to everything, so it is
    never mistaken for an unchanged one."""
    try:
        state = os.stat(path)
    except FileNotFoundError:
        return None
    except OSError:
        return object()

    return (state.st_size, state.st_mtime_ns, state.st_ctime_ns, state.st_ino)


def observe_change(path: str, raw) -> MutationOutcome:
    """Run `raw` (a diff some other program applied, say), then report
    whether the file was OBSERVED to change. With no intended bytes to check
    against, the change itself is the only claim success may rest on.

    `raw` may return a failure string -- the applier's own verdict, say --
    which is reported as the detail of a FAILED or PARTIAL outcome. A
    non-empty return with the file observed changed is a PARTIAL: the
    applier said no, and the file moved anyway.
    """
    before = _signature(path)
    error = ""
    verdict = raw()

    if isinstance(verdict, str) and verdict:
        error = verdict

    observed = _signature(path) != before

    if error:
        return MutationOutcome(
            MutationEffect.PARTIAL if observed else MutationEffect.FAILED,
            path, observed,
            error + (" -- and the file was observed to change anyway" if observed else ""))

    if observed:
        return MutationOutcome(MutationEffect.CHANGED, path, True)

    return MutationOutcome(
        MutationEffect.NOOP, path, False,
        "the file was observed unchanged")


def write_and_verify(path: str, intended: str | bytes | None, *, raw_write,
                     encoding: str = "utf-8",
                     errors: str = "surrogateescape") -> MutationOutcome:
    """Run `raw_write`, then verify the file from the disk before reporting.

    `intended` is the exact content the file must hold afterwards -- text or
    bytes; None when it is unknown and only observation counts. `raw_write`
    performs the real I/O -- parent directories, encodings and newline
    handling stay the caller's, exactly as they were; this function adds
    nothing between the caller and the disk.
    """
    before = _read_bytes(path)
    error = ""

    try:
        raw_write()
    except (OSError, UnicodeError) as exc:
        error = str(exc) or type(exc).__name__

    after = _read_bytes(path)
    observed = after != before

    if error:
        return MutationOutcome(
            MutationEffect.PARTIAL if observed else MutationEffect.FAILED,
            path, observed,
            error + (" -- and the file was observed to change anyway" if observed else ""))

    if intended is None:
        return MutationOutcome(
            MutationEffect.CHANGED if observed else MutationEffect.NOOP,
            path, observed,
            "" if observed else "the file content did not change")

    expected = (intended if isinstance(intended, bytes)
                else intended.encode(encoding, errors))

    if after == expected:
        return MutationOutcome(
            MutationEffect.CHANGED if before != expected else MutationEffect.NOOP,
            path, observed,
            "" if before != expected else
            "the file already held exactly this content; nothing was observed to change")

    if after is None:
        detail = "the file could not be read back after the write"
    else:
        detail = (f"the file holds {len(after)} byte(s) where {len(expected)} "
                  f"were written")

    return MutationOutcome(MutationEffect.UNVERIFIED, path, observed, detail)


def delete_and_verify(path: str, *, raw_delete, tree: bool = False) -> MutationOutcome:
    """Run `raw_delete`, then verify the path's absence from the disk.

    `tree` marks a recursive removal, whose failure can leave part of the
    tree gone: that is a PARTIAL, never a plain FAILED.
    """
    existed = os.path.lexists(path)
    error = ""

    try:
        raw_delete()
    except (OSError, UnicodeError) as exc:
        error = str(exc) or type(exc).__name__

    still = os.path.lexists(path)

    if not still:
        return MutationOutcome(
            MutationEffect.CHANGED if existed else MutationEffect.NOOP,
            path, existed,
            "" if existed else "the path was already absent; nothing was observed to change")

    if error:
        return MutationOutcome(
            MutationEffect.PARTIAL if tree else MutationEffect.FAILED,
            path, True,
            error + (" -- part of the tree may still be gone" if tree else ""))

    return MutationOutcome(MutationEffect.UNVERIFIED, path, True,
                           "the delete reported nothing, and the path is still there")