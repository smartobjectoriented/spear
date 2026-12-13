"""An --auto session gets the writes its operator chose; only its turns limit them.

Asked through the ChatGPT bridge to write `spear-connect watch`, a session
launched --auto ran every shell command as --safe: the request named the
bridge's "MCP read-only methods", the bare word "read-only" made the turn
read-only, and the refusal blamed the launch mode ("Granted in --ask or --auto
mode") that the session already had.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from cli import session_workspace, tool_handlers  # noqa: E402
from harness.safeguards import write_protection  # noqa: E402
from harness.tool_exposure import ToolExposurePolicy  # noqa: E402
from harness.tool_primitives import ExecutionMode, ToolResult  # noqa: E402
from harness.sandbox.workspace import Workspace  # noqa: E402

# The two requests of the failed bridge sessions, verbatim where it matters.

WATCH_REQUEST = (
    "Implement `spear-connect watch [SESSION_ID]` now. This is a small CLI UX "
    "task, not a standards question. Use the existing local MCP read-only "
    "`list_sessions` and `read_output` methods, cursor pagination, and existing "
    "loopback authentication configuration.")
WATCH_REQUEST_2 = (
    "New independent task: implement the local read-only command `spear-connect "
    "watch [SESSION_ID]` to allow the operator to see the live console.")
TEST_REQUEST = ("Run the unit tests of the ChatGPT bridge and report the final "
                "summary line. Do not modify any file.")


class ReadOnlyIntent(unittest.TestCase):
    policy = ToolExposurePolicy

    def test_read_only_naming_a_thing_is_not_a_read_only_task(self):
        for objective in (WATCH_REQUEST, WATCH_REQUEST_2,
                          "mount the cache as a read-only bind",
                          "expose a read-only API for the sessions"):
            with self.subTest(objective=objective):
                self.assertFalse(self.policy.read_only_intent(objective))

    def test_read_only_as_the_task_s_own_mode_still_is(self):
        for objective in ("read-only", "a read only pass over the tree",
                          "review src/ read-only and report what you find",
                          "Stay read-only: inspect the parser.",
                          "This is a read-only investigation.", TEST_REQUEST):
            with self.subTest(objective=objective):
                self.assertTrue(self.policy.read_only_intent(objective))

    def test_the_reason_quotes_the_request(self):
        self.assertIn("Do not modify any file.", self.policy.read_only_reason(TEST_REQUEST))
        self.assertEqual("", self.policy.read_only_reason(WATCH_REQUEST))

class SessionMode(unittest.TestCase):
    """The mode is the launch flags', every launch: never stored, never restored."""

    def test_flags_map_to_modes(self):
        for argv, mode in (([], ExecutionMode.SAFE), (["--safe"], ExecutionMode.SAFE),
                           (["--ask"], ExecutionMode.ASK), (["--auto"], ExecutionMode.AUTO),
                           (["--auto", "--fresh"], ExecutionMode.AUTO),
                           (["--auto", "--safe"], ExecutionMode.SAFE)):
            with self.subTest(argv=argv):
                self.assertEqual(mode, session_workspace.execution_mode_from_argv(argv))

    def test_the_bridge_puts_the_operator_mode_first_on_the_launcher_line(self):
        from bridge import chatgpt_bridge

        with tempfile.TemporaryDirectory() as temporary:
            bridge = chatgpt_bridge.Bridge(launcher="/bin/true", roots=[temporary],
                                           state_dir=temporary, log_root=temporary,
                                           spear_args=["--auto"])
            self.assertEqual(["--auto"], bridge.spear_args)

            with self.assertRaises(chatgpt_bridge.ToolError):
                bridge._args(["--safe"])

class CommandBoundary(unittest.TestCase):
    """run_cmd_result under each launch mode and each kind of turn."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        saved = (session_workspace.WORKSPACE, session_workspace.PROJECT_ROOT,
                 session_workspace.EXECUTION_MODE)

        def restore():
            (session_workspace.WORKSPACE, session_workspace.PROJECT_ROOT,
             session_workspace.EXECUTION_MODE) = saved

        self.addCleanup(restore)
        session_workspace.WORKSPACE = Workspace.from_path(self.tmp.name)
        session_workspace.PROJECT_ROOT = self.tmp.name

    def run_in(self, mode, command, restriction=("", "")):
        session_workspace.EXECUTION_MODE = mode
        runner = session_workspace.COMMAND_RUNNER

        with patch.object(runner, "ensure_sandbox",
                          return_value=ToolResult("ok", "sandbox available")), \
                patch.object(runner, "run_sandboxed",
                             return_value=ToolResult("ok", "done", stdout="ran\n")) as run:
            result = session_workspace.run_cmd_result(
                command, need_confirm=False, restriction=restriction,
                execution_mode=ExecutionMode.SAFE if restriction[0] else None)

        profile = run.call_args.args[2] if run.called else None

        return result, profile

    def test_auto_runs_a_write_and_a_test_with_the_tree_writable(self):
        for command in ("echo x > out.txt", "python3 -m unittest discover -s tests"):
            with self.subTest(command=command):
                result, profile = self.run_in(ExecutionMode.AUTO, command)

                self.assertEqual("ok", result.status)
                self.assertTrue(profile.workspace_write)

    def test_safe_refuses_the_write_and_names_the_modes_that_grant_it(self):
        result, profile = self.run_in(ExecutionMode.SAFE, "echo x > out.txt")

        self.assertEqual("denied", result.status)
        self.assertIsNone(profile)

    def test_ask_runs_the_write_once_approved(self):
        with patch.object(session_workspace, "confirm", return_value=True):
            result, profile = self.run_in(ExecutionMode.ASK, "echo x > out.txt")

        self.assertEqual("ok", result.status)
        self.assertTrue(profile.workspace_write)

    def test_a_read_only_turn_of_an_auto_session_says_why_not_the_launch_mode(self):
        result, profile = self.run_in(
            ExecutionMode.AUTO, "echo x > out.txt",
            ("request", 'the request says "Do not modify any file."'))

        self.assertEqual("denied", result.status)
        self.assertIsNone(profile)
        self.assertIn("required capabilities are not allowed: workspace:write", result.summary)
        self.assertIn("Do not modify any file.", result.summary)
        self.assertNotIn("--auto", result.summary)
        self.assertNotIn("Granted in", result.summary)

    def test_a_read_only_turn_runs_its_tests_with_the_tree_read_only(self):
        result, profile = self.run_in(
            ExecutionMode.AUTO, "python3 -m unittest discover -s tests",
            ("request", "the request prohibits changes"))

        self.assertEqual("ok", result.status)
        self.assertFalse(profile.workspace_write)

    def test_safe_launch_never_runs_the_test_a_read_only_turn_asked_for(self):
        result, profile = self.run_in(
            ExecutionMode.SAFE, "python3 -m unittest discover -s tests",
            ("request", "the request prohibits changes"))

        self.assertEqual("denied", result.status)
        self.assertIsNone(profile)

    def test_the_gate_and_the_roles_still_refuse_tests(self):
        for restriction in (("gate", "the investigation gate has not opened yet"),
                            ("role", "the reviewer role only reads")):
            with self.subTest(restriction=restriction[0]):
                result, profile = self.run_in(
                    ExecutionMode.AUTO, "python3 -m unittest discover -s tests",
                    restriction)

                self.assertEqual("denied", result.status)
                self.assertIsNone(profile)

    def test_a_test_runner_is_recognised(self):
        self.assertTrue(write_protection.is_test_run("cd client && python3 -m pytest tests/x.py"))
        self.assertTrue(write_protection.is_test_run("python3 -m unittest tests.test_x"))
        self.assertFalse(write_protection.is_test_run("python3 tool.py"))

class TurnRestriction(unittest.TestCase):
    def context(self, **fields):
        base = dict(role="main", read_only=False, metadata={}, write_gate=None)
        base.update(fields)
        return SimpleNamespace(**base)

    def test_nothing_restricts_an_ordinary_writing_turn(self):
        self.assertEqual(("", ""), tool_handlers.turn_restriction(self.context()))

    def test_each_restriction_names_itself(self):
        self.assertEqual("role", tool_handlers.turn_restriction(
            self.context(role="reviewer"))[0])
        kind, reason = tool_handlers.turn_restriction(self.context(
            read_only=True, metadata={"read_only_reason": 'the request says "read-only"'}))
        self.assertEqual(("request", 'the request says "read-only"'), (kind, reason))
        closed = SimpleNamespace(allowed=False)
        self.assertEqual("gate", tool_handlers.turn_restriction(
            self.context(write_gate=lambda path: closed))[0])


if __name__ == "__main__":
    unittest.main()
