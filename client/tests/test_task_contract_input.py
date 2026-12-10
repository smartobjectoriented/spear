import json
import unittest
from unittest.mock import patch, Mock

from cli.task_contract_input import parse_contract
from runtime.task_contract_runner import CheckRunStatus
from harness.tool_primitives import ToolResult


def payload(**kw):
    check = dict(id="check", required=True, scope="specific test", command="true")
    check.update(kw)
    return json.dumps({"id": "task", "checks": [check]})


class ParseTests(unittest.TestCase):
    def test_parse(self):
        declaration = parse_contract(payload())
        self.assertEqual(declaration.commands(), (("check", "true"),))

    def test_strict_fields(self):
        for text in (payload(required="true"), payload(required=False),
                     payload(command=""), payload(extra=1),
                     '{"id":"x","id":"y","checks":[]}'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                parse_contract(text)


class ExecutorTests(unittest.TestCase):
    def test_actual_exit_status_required_and_profile_confined(self):
        from cli import project_checks as checks
        cases = [
            (ToolResult("ok", "done", exit_code=0), CheckRunStatus.COMPLETED, 0),
            (ToolResult("ok", "done"), CheckRunStatus.BLOCKED, None),
            (ToolResult("failed", "test failed", exit_code=1), CheckRunStatus.COMPLETED, 1),
            (ToolResult("failed", "missing", exit_code=127), CheckRunStatus.BLOCKED, None),
            (ToolResult("timeout", "timed out"), CheckRunStatus.BLOCKED, None),
        ]
        for tool_result, status, code in cases:
            runner = Mock()
            runner.ensure_sandbox.return_value = ToolResult("ok", "available")
            runner.run_sandboxed.return_value = tool_result
            with self.subTest(tool_result=tool_result), patch.object(checks, "PROJECT_VERIFY_RUNNER", runner), patch.object(checks.session_workspace, "WORKSPACE", object()), patch.object(checks, "PROJECT_VERIFY_ON_HOST", True):
                result = checks.run_task_contract_check("true")
                self.assertEqual((result.status, result.exit_code), (status, code))
                profile = runner.run_sandboxed.call_args.args[2]
                self.assertFalse(profile.workspace_write)
                self.assertFalse(profile.network)

    def test_real_sandbox_exit_code_is_preserved(self):
        import subprocess
        from harness.sandbox import BubblewrapSandbox
        result = BubblewrapSandbox()._result_from_completed(
            subprocess.CompletedProcess(["true"], 0, b"", b""))
        self.assertEqual(result.exit_code, 0)
