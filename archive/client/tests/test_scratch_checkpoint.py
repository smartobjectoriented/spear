# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""HARNESS-01D: the session scratch must be a checkpoint root.

A write_file or delete_file under /tmp resolved into the session's private
scratch (session_scratch.py), then died in the checkpoint manager with
"checkpoint target escapes workspace": the manager knew the workspace and
the declared corpora, but not the scratch every file tool maps /tmp onto.
The typed tools worked only when the checkpoint was None -- which is what
the earlier tests built -- so the defect survived to the production path.

These run the real coding host through agent.dispatch with a REAL
CheckpointManager and a REAL checkpoint, the way a session runs.
"""

from __future__ import annotations

import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from agent import dispatch, tools
from cli import session_workspace, tool_routing
from harness.sandbox import session_scratch
from harness.checkpoint import (
    CheckpointError, CheckpointManager, MutationType, PathRollbackStatus,
    RollbackStatus,
)
from harness.tool_primitives import ExecutionMode
from harness.tool_router import ToolExecutionContext
from harness.sandbox.workspace import Workspace
from runtime.cancellation import NEVER_CANCELLED
from state.tracing import TraceEmitter


def _context(manager=None, checkpoint=None, objective="work in /tmp"):
    """The agent context a coding turn carries: everything production sets.

    The checkpoint manager and checkpoint are non-null here on purpose --
    the defect only existed with a real one.
    """

    return SimpleNamespace(
        task_id="task_01d", cancellation=NEVER_CANCELLED, work_phase=None,
        checkpoint_manager=manager, checkpoint=checkpoint, role="main",
        read_only=False, advisory=False, standard_binding=None,
        execution_core="coding", conversation=[], dropped_tool_results=frozenset(),
        working_state=SimpleNamespace(objective=objective))


class ScratchCheckpointTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.workspace = root / "workspace"
        self.workspace.mkdir()

        self.old_workspace = session_workspace.WORKSPACE
        self.old_root = session_workspace.PROJECT_ROOT
        self.addCleanup(setattr, session_workspace, "WORKSPACE", self.old_workspace)
        self.addCleanup(setattr, session_workspace, "PROJECT_ROOT", self.old_root)
        session_workspace.WORKSPACE = Workspace.from_path(self.workspace)
        session_workspace.PROJECT_ROOT = str(self.workspace)

        # A private scratch root for this test process alone. When the tests
        # run inside a SPEAR sandbox /tmp already IS a session scratch, so
        # the temp tree is nested in it; that does not change what these
        # assert -- the foreign-scratch case uses a fabricated SIBLING path
        # under the scratch parent, which no scratch root contains.
        self.scratch_parent = root / "scratch-parent"
        patcher = patch.dict(os.environ, {"SPEAR_SCRATCH_ROOT": str(self.scratch_parent)})
        patcher.start()
        self.addCleanup(patcher.stop)
        session_scratch._directory = None
        self.addCleanup(setattr, session_scratch, "_directory", None)

        self.manager = CheckpointManager(root / "checkpoints", self.workspace)
        self.checkpoint = self.manager.begin_checkpoint("task_01d", "session_01d")

    def host(self):
        return tool_routing.coding_host(
            _context(self.manager, self.checkpoint), {}, lambda record: None)

    def call(self, name, **arguments):
        with patch.object(session_workspace, "EXECUTION_MODE", ExecutionMode.AUTO), \
                redirect_stdout(io.StringIO()):
            text, record = dispatch.execute(
                self.host(), tools.new_state(), "c", name, arguments, (name,))

        return json.loads(text), record

    def scratch(self):
        return session_scratch.directory()

    # -- the defect itself -------------------------------------------------

    def test_typed_write_patch_delete_under_tmp_with_a_real_checkpoint(self):
        written, record = self.call("write_file", path="/tmp/scratch1d.txt",
                                    content="first\n")
        self.assertNotIn("error", written, written)
        target = self.scratch() / "scratch1d.txt"
        self.assertEqual(target.read_text(), "first\n")

        patched, record = self.call("patch", path="/tmp/scratch1d.txt",
                                    old_string="first", new_string="second")
        self.assertTrue(patched.get("success"), patched)
        self.assertEqual(target.read_text(), "second\n")

        deleted, record = self.call("delete_file", path="/tmp/scratch1d.txt",
                                    reason="done")
        self.assertTrue(deleted.get("success"), deleted)
        self.assertFalse(target.exists())

    def test_scratch_mutations_are_captured_and_rolled_back(self):
        self.call("write_file", path="/tmp/made.txt", content="made\n")
        created = self.checkpoint.paths[self.checkpoint_key("/tmp/made.txt")]
        self.assertFalse(created.original_exists)
        self.assertIsNotNone(created.post_mutation_hash)

        # A file that existed before the task: captured, changed by the task,
        # and put back by rollback.
        target = self.scratch() / "pre.txt"
        target.write_text("original\n")
        self.manager.capture(self.checkpoint, target)
        target.write_text("task change\n")
        self.manager.record_mutation(self.checkpoint, target, "edit_1d")

        result = self.manager.rollback(self.checkpoint)
        self.assertEqual(result.status, RollbackStatus.SUCCESS)
        self.assertEqual(target.read_text(), "original\n")
        self.assertFalse((self.scratch() / "made.txt").exists())

    def checkpoint_key(self, tmp_path):
        """The checkpoint's stored key for a /tmp path: absolute, like any
        secondary root's."""

        resolved = session_scratch.to_host(tmp_path)
        self.assertTrue(str(resolved).startswith(str(self.scratch())))
        self.assertIn(str(resolved), self.checkpoint.paths)
        return str(resolved)

    def test_a_foreign_scratch_is_neither_a_root_nor_resolvable(self):
        # Another session's scratch: a path under a parent no scratch root
        # of this process contains, and not under /tmp either, so the
        # workspace cannot resolve it into the session's own scratch. The
        # checkpoint refuses it and the typed tool refuses it, before
        # anything is read or written. The path is fabricated -- both
        # refusals are containment checks, so it need not exist.
        sibling = Path("/spear-01d-foreign-999999") / "other" / "stolen.txt"

        self.assertIsNone(session_scratch.to_host(sibling))

        with self.assertRaises(CheckpointError):
            self.manager.capture(self.checkpoint, sibling)
        with self.assertRaises(CheckpointError):
            self.manager.record_mutation(self.checkpoint, sibling, "edit_1d")

        refused, record = self.call("write_file", path=str(sibling), content="x")
        self.assertIn("error", refused, refused)
        self.assertFalse(sibling.exists())

    def test_a_symlink_out_of_the_scratch_is_still_refused(self):
        link = self.scratch() / "escape"
        link.unlink(missing_ok=True)
        link.symlink_to("/etc")

        with self.assertRaises(CheckpointError):
            self.manager.capture(self.checkpoint, link)

        refused, record = self.call("write_file", path="/tmp/escape/passwd",
                                    content="x")
        self.assertIn("error", refused, refused)

    def test_the_workspace_checkpoint_and_rollback_are_unchanged(self):
        kept = self.workspace / "a.txt"
        kept.write_text("original\n")
        self.manager.capture(self.checkpoint, kept)
        kept.write_text("task change\n")
        self.manager.record_mutation(self.checkpoint, kept, "edit_1d")

        self.call("write_file", path="b.txt", content="scratch-free\n")
        self.assertTrue((self.workspace / "b.txt").exists())

        result = self.manager.rollback(self.checkpoint)
        self.assertEqual(result.status, RollbackStatus.SUCCESS)
        self.assertEqual(kept.read_text(), "original\n")
        self.assertFalse((self.workspace / "b.txt").exists())

        keys = set(self.checkpoint.paths)
        self.assertIn("a.txt", keys)
        self.assertIn("b.txt", keys)

    def test_a_stale_scratch_from_a_previous_session_conflicts_rollback(self):
        # The recorded path belongs to a scratch that no longer exists --
        # the shape a resumed session would find. Rollback must report a
        # conflict and touch nothing, not raise and not write into a path it
        # can no longer prove ownership of.
        gone = self.scratch() / "gone.txt"
        self.manager.capture(self.checkpoint, gone)
        gone.write_text("was here\n")
        self.manager.record_mutation(self.checkpoint, gone, "edit_1d")

        moved = self.scratch().with_name("moved-away")
        self.scratch().rename(moved)
        session_scratch._directory = None    # the live scratch is gone

        result = self.manager.rollback(self.checkpoint)
        self.assertEqual(result.status, RollbackStatus.CONFLICT)
        self.assertEqual(result.paths[0].status, PathRollbackStatus.CONFLICT)
        # Nothing was restored into the dead path, and the moved file is
        # exactly as the task left it.
        self.assertEqual((moved / "gone.txt").read_text(), "was here\n")

    def test_the_checkpoint_root_survives_a_scratch_that_never_existed(self):
        # A manager built before any scratch is used must still resolve the
        # scratch once the session creates it: the root is consulted live.
        manager = CheckpointManager(self.manager.storage_root, self.workspace)
        checkpoint = manager.begin_checkpoint("task_01d2", "session_01d2")
        target = self.scratch() / "late.txt"
        manager.capture(checkpoint, target)
        self.assertIn(str(target), checkpoint.paths)


class ScratchCaptureHookTests(unittest.TestCase):
    """The capture/record hooks tolerate a scratch path directly."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.workspace = root / "workspace"
        self.workspace.mkdir()
        self.old = (session_workspace.WORKSPACE, session_workspace.PROJECT_ROOT)
        self.addCleanup(setattr, session_workspace, "WORKSPACE", self.old[0])
        self.addCleanup(setattr, session_workspace, "PROJECT_ROOT", self.old[1])
        session_workspace.WORKSPACE = Workspace.from_path(self.workspace)
        session_workspace.PROJECT_ROOT = str(self.workspace)

        patcher = patch.dict(os.environ,
                             {"SPEAR_SCRATCH_ROOT": str(root / "scratch-parent")})
        patcher.start()
        self.addCleanup(patcher.stop)
        session_scratch._directory = None
        self.addCleanup(setattr, session_scratch, "_directory", None)

        self.manager = CheckpointManager(root / "checkpoints", self.workspace)
        self.checkpoint = self.manager.begin_checkpoint("task_hooks", "session_hooks")

    def context(self):
        return ToolExecutionContext(
            task_id="task_hooks", trace=TraceEmitter(), cache={},
            result_store=None, cancellation=NEVER_CANCELLED,
            checkpoint_manager=self.manager, checkpoint=self.checkpoint,
            action_id="act_1d")

    def test_capture_and_record_a_scratch_file(self):
        target = session_scratch.directory() / "hook.txt"
        target.write_text("before\n")
        context = self.context()
        session_workspace._capture_checkpoint_path(context, target)
        target.write_text("after\n")
        session_workspace._record_mutation(context, target)

        item = self.checkpoint.paths[str(target)]
        self.assertTrue(item.original_exists)
        self.assertEqual(item.mutation_type, MutationType.MODIFIED)

        result = self.manager.rollback(self.checkpoint)
        self.assertEqual(result.status, RollbackStatus.SUCCESS)
        self.assertEqual(target.read_text(), "before\n")


if __name__ == "__main__":
    unittest.main()