"""The session's private /tmp and what a sandboxed command may run.

The /tmp tests run through the real coding host, command policy and bwrap
sandbox: the defect was that write_file refused /tmp while bash saw a /tmp
of its own, so a file the model wrote could not be run or read back.
"""

from __future__ import annotations

import io
import json
import os
import shutil
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from agent import dispatch, tools
from cli import session_workspace, tool_routing
from task.classification import request_scope
from harness.sandbox import session_scratch
from harness.safeguards.command_policy import CommandPolicy
from harness.tool_primitives import CommandClassification, ExecutionMode, PathPolicyError
from runtime.cancellation import NEVER_CANCELLED
from exploration.progress_monitor import ProgressMonitor

# Settings of the former restrictive profile: nothing reads them any more.

OBSOLETE = {"SPEAR_HARNESS_PROFILE": "standard", "SPEAR_SANDBOX_EPHEMERAL_TMP": "1"}


def _context(objective="work in /tmp"):
    return SimpleNamespace(
        task_id="task_tmp", cancellation=NEVER_CANCELLED, work_phase=None,
        checkpoint_manager=None, checkpoint=None, role="main", read_only=False,
        advisory=False, standard_binding=None, execution_core="coding",
        conversation=[], dropped_tool_results=frozenset(),
        working_state=SimpleNamespace(objective=objective))


class ScratchPaths(unittest.TestCase):
    def test_tmp_names_the_scratch(self):
        root = session_scratch.directory()
        self.assertEqual(session_scratch.to_host("/tmp/a/b.py"), root / "a/b.py")
        self.assertEqual(session_scratch.label(root / "a/b.py"), "/tmp/a/b.py")
        self.assertEqual(oct(root.stat().st_mode & 0o777), "0o700")

    def test_workspace_resolves_tmp_into_the_scratch(self):
        resolved = session_workspace.WORKSPACE.resolve("/tmp/x/y.txt")
        self.assertEqual(resolved, session_scratch.directory() / "x/y.txt")
        self.assertEqual(session_workspace.WORKSPACE.relative(resolved), "/tmp/x/y.txt")

    def test_a_link_out_of_the_scratch_is_an_escape(self):
        link = session_scratch.directory() / "out"
        link.unlink(missing_ok=True)
        link.symlink_to("/etc")

        try:
            with self.assertRaises(PathPolicyError):
                session_workspace.WORKSPACE.resolve("/tmp/out/passwd")
        finally:
            link.unlink()

    def test_other_sessions_scratch_is_foreign(self):
        own = session_scratch.directory()
        self.assertFalse(session_scratch.foreign(own / "f"))
        self.assertTrue(session_scratch.foreign(own.parent / "1-other/f"))
        self.assertTrue(session_scratch.foreign(own.parent))
        for path in (own.parent / "1-other/f", own / "f"):
            self.assertIn("this session's own is /tmp",
                          CommandPolicy().classify(f"cat {path}").reason)


@unittest.skipUnless(shutil.which("bwrap"), "needs the bubblewrap sandbox")
class SharedTmp(unittest.TestCase):
    def setUp(self):
        self.host = tool_routing.coding_host(_context(), {}, lambda record: None)
        self.state = tools.new_state()

    def call(self, name, **arguments):
        with patch.object(session_workspace, "EXECUTION_MODE", ExecutionMode.AUTO), \
                redirect_stdout(io.StringIO()):
            text, _ = dispatch.execute(self.host, self.state, "c", name, arguments, (name,))

        return json.loads(text)

    def test_typed_write_then_terminal_read(self):
        written = self.call("write_file", path="/tmp/typed.txt", content="from the tool\n")
        self.assertNotIn("error", written)
        self.assertEqual(self.call("terminal", command="cat /tmp/typed.txt")["output"],
                         "from the tool")

    def test_terminal_write_then_typed_read_patch_delete(self):
        self.call("terminal", command="printf 'a = 1\\n' > /tmp/shell.txt")
        self.assertIn("a = 1", self.call("read_file", path="/tmp/shell.txt")["content"])
        self.assertTrue(self.call("patch", path="/tmp/shell.txt", old_string="a = 1",
                                  new_string="a = 2")["success"])
        self.assertEqual(self.call("terminal", command="cat /tmp/shell.txt")["output"], "a = 2")
        self.assertEqual(self.call("search_files", pattern="a = 2",
                                   path="/tmp")["total_count"], 1)
        self.assertTrue(self.call("delete_file", path="/tmp/shell.txt",
                                  reason="test")["success"])
        self.assertEqual(self.call("terminal", command="test -e /tmp/shell.txt; echo $?")
                         ["output"], "1")

    def test_the_host_tmp_is_not_what_tmp_names(self):
        name = f"spear-scratch-probe-{os.getpid()}"
        self.call("write_file", path=f"/tmp/{name}", content="x")
        self.assertFalse(Path("/tmp", name).exists())
        self.assertTrue((session_scratch.directory() / name).exists())

    def test_wrapper_directories_do_not_pile_up(self):
        def wrappers():
            listing = self.call("terminal", command="ls /tmp")["output"].split()
            return sum(name.startswith("tmp.") for name in listing)

        before = wrappers()
        self.call("terminal", command="true")
        self.call("terminal", command="true")
        self.assertLessEqual(wrappers(), before)

    def test_python_scripts_run_inside_the_sandbox(self):
        self.call("write_file", path="/tmp/probe.py",
                  content="import tempfile\nprint('ran', tempfile.gettempdir())\n")
        self.assertEqual(self.call("terminal", command="python3 /tmp/probe.py")["output"],
                         "ran /tmp")
        heredoc = self.call("terminal", command=(
            "python3 - <<'PY'\nimport socket\ns = socket.socket(socket.AF_UNIX)\n"
            "s.bind('/tmp/sock')\nprint('bound')\nPY"))
        self.assertEqual(heredoc["output"], "bound")
        venv = self.call("terminal", command=f"{sys.executable} -c 'print(1 + 1)'")
        self.assertEqual(venv["output"], "2")

    def test_the_sandbox_is_still_the_boundary(self):
        out = self.call("terminal", command="python3 -c 'open(\"/etc/spear-probe\", \"w\")'")
        self.assertIn("Read-only file system", out["output"])
        # Only the declared trees under $HOME are mounted, not its own files.

        dotfile = next(path for path in (Path.home() / ".bashrc", Path.home() / ".profile",
                                         Path("/etc/shadow")) if path.exists())
        home = self.call("terminal", command=(
            f"python3 -c 'import os; print(os.path.exists({json.dumps(str(dotfile))}))'"))
        self.assertEqual(home["output"], "False")

    @patch.dict(os.environ, OBSOLETE)
    def test_obsolete_settings_do_not_restore_the_old_restrictions(self):
        self.call("write_file", path="/tmp/probe.py", content="print(1)\n")
        self.assertEqual(self.call("terminal", command="python3 /tmp/probe.py")["output"], "1")


class SandboxedCommandPolicy(unittest.TestCase):
    def classify(self, command):
        return CommandPolicy().classify_script(command)

    def test_interpreters_and_scripts_write_the_workspace(self):
        with patch.dict(os.environ, OBSOLETE):
            for command in ("python3 -c 'print(1)'", "python3 tool.py", "bash run.sh",
                            "python3 - <<'PY'\nimport os\nos.remove('x')\nPY",
                            "/opt/spear/client/bin/python -m pytest", "chmod +x t.sh"):
                with self.subTest(command=command):
                    self.assertNotEqual(self.classify(command).classification,
                                        CommandClassification.DANGEROUS)

    def test_privilege_and_removal_stay_judged(self):
        for command in ("sudo true", "rm -rf src", "mount /dev/sda1 /mnt",
                        "find . -delete", f"cat {Path.home()}/.ssh/id_rsa",
                        "bash -c 'rm -rf src'"):
            with self.subTest(command=command):
                self.assertEqual(self.classify(command).classification,
                                 CommandClassification.DANGEROUS)

    def test_dev_null_is_never_bound_from_the_host(self):
        self.assertEqual(CommandPolicy().classify(
            "curl -sS -o /dev/null https://example.com").host_read_paths, ())


class ExplicitGrants(unittest.TestCase):
    def test_a_grant_beyond_the_named_file_broadens_the_scope(self):
        for text in ("Fix client/bridge/bridge_events.py. You are authorized to modify the "
                     "related bridge modules too.",
                     "Change client/harness/sandbox/__init__.py; you may add a new module for it.",
                     "Tu peux modifier les modules voisins."):
            with self.subTest(text=text):
                self.assertTrue(request_scope.broadened(text))

    def test_a_refusal_is_not_a_grant(self):
        for text in ("Fix client/bridge/bridge_events.py.",
                     "Fix bridge_events.py; you may not modify other files.",
                     "Tu ne peux pas modifier les modules voisins."):
            with self.subTest(text=text):
                self.assertFalse(request_scope.broadened(text))


class AdvisoryScope(unittest.TestCase):
    """Only authorize() is asked: nothing is written to the real tree."""

    def refusal(self, objective, path, mode=ExecutionMode.AUTO):
        host = tool_routing.coding_host(_context(objective), {}, lambda record: None)

        with patch.object(session_workspace, "EXECUTION_MODE", mode), \
                redirect_stdout(io.StringIO()):
            return host.authorize("patch", {"path": path, "old_string": "a",
                                            "new_string": "b"})

    def test_a_sibling_is_advice_in_auto(self):
        with patch.dict(os.environ, OBSOLETE):
            self.assertIsNone(self.refusal("Fix bridge/bridge_events.py.",
                                           "bridge/bridge_subscriptions.py"))

    def test_a_sibling_is_still_refused_in_ask(self):
        self.assertIn("family", self.refusal("Fix bridge/bridge_events.py.",
                                             "bridge/bridge_subscriptions.py",
                                             ExecutionMode.ASK) or "")

    def test_an_explicit_grant_lets_ask_write_a_sibling(self):
        self.assertIsNone(self.refusal(
            "Fix bridge/bridge_events.py. You are authorized to modify the related "
            "bridge modules too.", "bridge/bridge_subscriptions.py", ExecutionMode.ASK))

    def test_a_prohibition_still_refuses_in_auto(self):
        self.assertIn("not to change", self.refusal(
            "Fix bridge/bridge_events.py. Do not change bridge/bridge_stats.py.",
            "bridge/bridge_stats.py") or "")


class Budgets(unittest.TestCase):
    def test_the_defaults_and_an_operator_override(self):
        with patch.dict(os.environ, OBSOLETE):
            os.environ.pop("SPEAR_STALL_THRESHOLD", None)
            self.assertEqual(ProgressMonitor().stall_threshold, 8)

        with patch.dict(os.environ, {"SPEAR_STALL_THRESHOLD": "12"}):
            self.assertEqual(ProgressMonitor().stall_threshold, 12)

    def test_the_liveness_defaults(self):
        from cli import terminal_ui

        if "SPEAR_TURN_LIVENESS" not in os.environ:
            self.assertEqual(terminal_ui.TURN_LIVENESS_SECONDS, 900)

        if "SPEAR_HARNESS_STEP_ALLOWANCE" not in os.environ:
            self.assertEqual(terminal_ui.LIVENESS.step_allowance, 300.0)

    def test_no_profile_module_is_left(self):
        with self.assertRaises(ImportError):
            __import__("harness.harness_profile")


if __name__ == "__main__":
    unittest.main()
