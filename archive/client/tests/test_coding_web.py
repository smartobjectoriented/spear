"""Focused native coding Web integration, with no live network."""
import io
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from agent import dispatch, tools
from cli import session_workspace, tool_routing
from harness.tool_exposure import ToolExposurePolicy
from harness.tool_primitives import ExecutionMode
from harness.tool_router import ToolHandlerResult, ToolResultStatus
from agent.integration.agent_roles import AgentRole
from runtime.cancellation import NEVER_CANCELLED

NAMES = ("search_internet", "fetch_url")


class CodingWeb(unittest.TestCase):
    def test_exposure(self):
        for online in (False, True):
            for role in (AgentRole.MAIN, AgentRole.REVIEWER):
                for objective in ("correct main.py", "explain without editing files"):
                    view = ToolExposurePolicy().select(
                        tool_routing.TOOL_REGISTRY, role, objective=objective,
                        toolset="coding", web_enabled=online)
                    self.assertEqual(set(NAMES) & set(view.names),
                                     set(NAMES) if online and role == AgentRole.MAIN else set())
                    for item in view.definitions:
                        if item.name == "fetch_url":
                            self.assertEqual(set(item.input_schema["properties"]), {"url", "pages"})

    def call(self, name, args, *, online=True, status=ToolResultStatus.OK):
        records = []
        context = SimpleNamespace(
            task_id="task_web", cancellation=NEVER_CANCELLED, work_phase=None,
            checkpoint_manager=None, checkpoint=None, role="main", read_only=True,
            advisory=False, standard_binding=None, execution_core="coding",
            conversation=[], dropped_tool_results=frozenset(),
            working_state=SimpleNamespace(objective="research without editing files"))
        result = ToolHandlerResult("source evidence", status=status)
        with patch.object(session_workspace, "EXECUTION_MODE", ExecutionMode.AUTO), \
             patch.object(tool_routing, "NETWORK_ENABLED", online), \
             patch.object(tool_routing, "_registered_search_internet", return_value=result) as search, \
             patch.object(tool_routing, "_registered_fetch_url", return_value=result) as fetch, \
             redirect_stdout(io.StringIO()):
            host = tool_routing.coding_host(context, {}, records.append)
            text, record = dispatch.execute(host, tools.new_state(), "c", name, args, NAMES)
        self.assertEqual(records, [record])
        return record, search.call_count, fetch.call_count

    def test_search_and_fetch_reach_registered_handlers(self):
        for name, args, counts in (
            ("search_internet", {"query": "EVL"}, (1, 0)),
            ("fetch_url", {"url": "https://example.org/", "pages": "1-2"}, (0, 1))):
            record, search, fetch = self.call(name, args)
            self.assertTrue(record.ok, record.result)
            self.assertEqual((search, fetch), counts)
            self.assertEqual(record.metadata["source"], "external_web")
            self.assertFalse(record.changed_paths)

    def test_offline_and_save_as_refused(self):
        for name, args, online in (
            ("search_internet", {"query": "EVL"}, False),
            ("fetch_url", {"url": "https://example.org/", "save_as": "file.pdf"}, True)):
            record, search, fetch = self.call(name, args, online=online)
            self.assertTrue(record.refused, record.result)
            self.assertEqual((search, fetch), (0, 0))

    def test_provider_failure_is_not_success(self):
        record, search, fetch = self.call("search_internet", {"query": "EVL"},
                                         status=ToolResultStatus.FAILED)
        self.assertFalse(record.ok)
        self.assertEqual((search, fetch), (1, 0))


if __name__ == "__main__":
    unittest.main()
