"""The optional execution port: dispatch delegates, fakes keep the legacy path.

M3B2a prepares the seam only. A host that exposes ``execute_tool`` owns the
whole call and ``dispatch.execute`` delegates to it -- then applies the error
cap and ``after_tool`` exactly once. A host without the port keeps the
authorize-then-handler path unchanged, so no fake host grows the method.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from agent import dispatch, tools
from agent.host import ToolRecord
from harness.control_plane import SpearHost


class DelegatingHost:
    """A host with the optional port: authorization and handlers are traps."""

    def __init__(self, root):
        self.workspace_root = root
        self.records = []
        self.authorize_calls = 0
        self.handler_calls = 0

    def authorize(self, name, arguments):
        self.authorize_calls += 1
        raise AssertionError("the port owns authorization; authorize must not run")

    def after_tool(self, record):
        self.records.append(record)

    def execute_tool(self, host, state, call_id, name, arguments, available):
        record = ToolRecord(call_id, name, dict(arguments), "port result", True,
                            metadata={"via": "port"})
        return "port result", record


class LegacyHost:
    """The existing fake: no port, so the legacy path must run."""

    def __init__(self, root):
        self.workspace_root = root
        self.records = []
        self.authorize_calls = 0

    def authorize(self, name, arguments):
        self.authorize_calls += 1
        return None

    def resolve_write(self, path):
        return str(Path(self.workspace_root, path)), None

    resolve_read = resolve_write

    def write_file(self, path, content, *, action):
        Path(path).write_text(content)

    def after_tool(self, record):
        self.records.append(record)


class ExecutionPort(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()

    def test_port_path_skips_authorize_and_handlers_and_reports_once(self):
        host = DelegatingHost(self.root)
        text, record = dispatch.execute(host, tools.new_state(), "c1", "write_file",
                                        {"path": "a.txt", "content": "x"},
                                        ("write_file",))

        self.assertEqual(text, "port result")
        self.assertIs(record, host.records[0])
        self.assertEqual(host.authorize_calls, 0)
        self.assertEqual(host.handler_calls, 0)
        self.assertEqual(len(host.records), 1)
        self.assertEqual(record.result, "port result")
        self.assertTrue(record.ok)
        self.assertEqual(record.metadata["via"], "port")

    def test_port_path_does_not_recheck_availability(self):
        # The port owns the unknown-tool decision; a tool outside `available`
        # still reaches it.
        host = DelegatingHost(self.root)
        text, record = dispatch.execute(host, tools.new_state(), "c1", "bash",
                                        {"command": "ls"}, ("write_file",))

        self.assertEqual(text, "port result")
        self.assertEqual(record.name, "bash")
        self.assertEqual(len(host.records), 1)

    def test_port_result_still_crosses_the_error_cap(self):
        # The seam shares the dispatcher's tail: a handler string carrying an
        # oversized error field is bounded on the way out, and the record
        # holds what the model read.
        class BoundingHost(DelegatingHost):
            def execute_tool(self, host_, state, call_id, name, arguments, available):
                import json
                raw = json.dumps({"error": "e" * 3000, "note": "kept"})
                return raw, ToolRecord(call_id, name, {}, raw, False)

        host = BoundingHost(self.root)
        text, record = dispatch.execute(host, tools.new_state(), "c1", "patch",
                                        {}, ("patch",))
        self.assertEqual(text, record.result)
        self.assertIn("[truncated]", text)
        self.assertLess(len(text), 3000)
        self.assertEqual(len(host.records), 1)

    def test_legacy_host_without_the_port_keeps_the_old_path(self):
        host = LegacyHost(self.root)
        text, record = dispatch.execute(host, tools.new_state(), "c1", "write_file",
                                        {"path": "a.txt", "content": "x"},
                                        ("write_file",))

        self.assertEqual(host.authorize_calls, 1)
        self.assertFalse(record.refused)
        self.assertEqual(Path(self.root, "a.txt").read_text(), "x")
        self.assertEqual(host.records, [record])

    def test_legacy_unknown_tool_and_refusal_unchanged(self):
        host = LegacyHost(self.root)
        text, record = dispatch.execute(host, tools.new_state(), "c1", "bash",
                                        {}, ("write_file",))
        self.assertTrue(record.refused)
        self.assertIn("does not exist", text)
        self.assertEqual(host.authorize_calls, 0)

        class Refusing(LegacyHost):
            def authorize(self, name, arguments):
                return "refused: not in scope"

        refusing = Refusing(self.root)
        text, record = dispatch.execute(refusing, tools.new_state(), "c2", "write_file",
                                        {"path": "a.txt", "content": "x"},
                                        ("write_file",))
        self.assertTrue(record.refused)
        self.assertIn("not in scope", text)
        self.assertEqual(Path(self.root, "a.txt").exists(), False)

    def test_spear_host_port_delegates_and_without_it_raises(self):
        calls = []
        self.records = []

        def port(host, state, call_id, name, arguments, available):
            calls.append((call_id, name))
            return ("done", ToolRecord(call_id, name, {}, "done", True))

        wired = SpearHost(workspace_root=self.root, authorize=lambda *a: None,
                          resolve=lambda *a: (self.root, ), write=None, delete=None,
                          run=None, record=self.records.append, execute_tool=port)
        text, record = dispatch.execute(wired, tools.new_state(), "c1", "read_file",
                                        {"path": "a.txt"}, ("read_file",))

        self.assertEqual(calls, [("c1", "read_file")])
        self.assertEqual(text, "done")
        self.assertTrue(record.ok)

        unwired_records = []
        unwired = SpearHost(workspace_root=self.root, authorize=lambda *a: None,
                            resolve=lambda *a: (self.root,), write=None, delete=None,
                            run=None, record=unwired_records.append)
        with self.assertRaises(AttributeError):
            unwired.execute_tool
        # dispatch.execute finds no port on it, so the legacy path runs.
        text, record = dispatch.execute(unwired, tools.new_state(), "c1", "bash",
                                        {}, ("read_file",))
        self.assertTrue(record.refused)
        self.assertIn("does not exist", text)
        self.assertEqual(unwired_records, [record])


if __name__ == "__main__":
    unittest.main()