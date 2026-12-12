"""A registry can keep same-name handlers isolated by execution toolset."""
import tempfile
import unittest

from harness.tool_registry import (
    ToolCategory,
    ToolMutability,
    ToolRegistry,
    ToolSpec,
)
from harness.tool_router import (
    ToolExecutionContext,
    ToolResultStatus,
    ToolRouter,
    action_signature,
)
from state.result_store import ResultStore
from state.tracing import TraceEmitter


class _Recorder:
    def record(self, event):
        pass


def _spec(name="write_file", *, toolset="default", roles=frozenset({"main"})):
    return ToolSpec(
        name,
        f"{toolset} handler",
        {
            "type": "object",
            "properties": {"value": {"type": "string"}},
            "required": ["value"],
        },
        ToolCategory.FILE_WRITE,
        ToolMutability.READ_ONLY,
        roles=roles,
        handler_key=name,
        toolset=toolset,
    )


class ToolsetRegistryTests(unittest.TestCase):
    def test_same_name_can_coexist_in_different_toolsets(self):
        registry = ToolRegistry()
        legacy = lambda *_: "legacy"
        coding = lambda *_: "coding"
        registry.register(_spec(toolset="default"), legacy)
        registry.register(_spec(toolset="coding"), coding)

        self.assertEqual(registry.get("write_file").toolset, "default")
        self.assertEqual(registry.get("write_file", toolset="coding").toolset, "coding")
        self.assertIs(registry.handler("write_file"), legacy)
        self.assertIs(registry.handler("write_file", toolset="coding"), coding)

    def test_duplicate_name_in_default_toolset_keeps_legacy_error(self):
        registry = ToolRegistry()
        registry.register(_spec(), lambda *_: "one")
        with self.assertRaisesRegex(ValueError, r"^duplicate tool: write_file$"):
            registry.register(_spec(), lambda *_: "two")

    def test_duplicate_name_in_non_default_toolset_identifies_toolset(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="coding"), lambda *_: "one")
        with self.assertRaisesRegex(ValueError, r"duplicate tool: write_file.*coding"):
            registry.register(_spec(toolset="coding"), lambda *_: "two")

    def test_get_and_handler_do_not_fall_back_between_toolsets(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="coding"), lambda *_: "coding")

        with self.assertRaisesRegex(KeyError, "unknown tool: write_file"):
            registry.get("write_file")
        with self.assertRaisesRegex(KeyError, "unknown tool: write_file"):
            registry.handler("write_file")

        registry.register(_spec(toolset="default"), lambda *_: "legacy")
        with self.assertRaisesRegex(KeyError, "unknown tool: write_file"):
            registry.get("write_file", toolset="missing")

    def test_list_specs_and_model_definitions_are_scoped(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="default"), lambda *_: "legacy")
        registry.register(_spec(toolset="coding"), lambda *_: "coding")
        registry.register(_spec("search_files", toolset="coding"), lambda *_: "search")

        self.assertEqual(
            [spec.name for spec in registry.list_specs()],
            ["write_file"],
        )
        self.assertEqual(
            [spec.name for spec in registry.list_specs(toolset="coding")],
            ["write_file", "search_files"],
        )
        self.assertEqual(
            [item.name for item in registry.definitions_for_model(toolset="coding")],
            ["write_file", "search_files"],
        )
        openai = registry.openai_definitions_for_model(toolset="coding")
        self.assertEqual(
            [item["function"]["name"] for item in openai],
            ["write_file", "search_files"],
        )

    def test_toolset_must_be_a_safe_identifier(self):
        with self.assertRaisesRegex(ValueError, "toolset"):
            _spec(toolset="../coding")

    def test_repeat_signatures_are_isolated_by_toolset(self):
        arguments = {"value": "same"}
        self.assertNotEqual(
            action_signature("write_file", arguments),
            action_signature("write_file", arguments, toolset="coding"),
        )
        self.assertEqual(
            action_signature("write_file", arguments),
            action_signature("write_file", arguments, toolset="default"),
        )


class ToolsetRouterTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.context = ToolExecutionContext(
            "task",
            TraceEmitter(_Recorder()),
            {},
            ResultStore(self.temporary.name),
        )

    def test_execute_selects_handler_by_toolset(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="default"), lambda *_: "LEGACY")
        registry.register(_spec(toolset="coding"), lambda *_: "CODING")
        router = ToolRouter(registry)

        legacy = router.execute(
            self.context, "legacy-call", "write_file", {"value": "x"}
        )
        coding = router.execute(
            self.context, "coding-call", "write_file", {"value": "x"},
            toolset="coding",
        )

        self.assertEqual(legacy.text, "LEGACY")
        self.assertEqual(coding.text, "CODING")

    def test_authorize_uses_the_requested_toolset(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="coding"), lambda *_: "CODING")
        router = ToolRouter(registry)

        self.assertIsNone(
            router.authorize(
                self.context, "write_file", {"value": "x"}, toolset="coding"
            )
        )
        refusal = router.authorize(self.context, "write_file", {"value": "x"})
        self.assertIn("unknown tool", refusal)

    def test_execute_does_not_fall_back_to_default_toolset(self):
        registry = ToolRegistry()
        registry.register(_spec(toolset="default"), lambda *_: "LEGACY")
        router = ToolRouter(registry)

        result = router.execute(
            self.context, "missing-toolset", "write_file", {"value": "x"},
            toolset="coding",
        )

        self.assertEqual(result.status, ToolResultStatus.UNKNOWN_TOOL)
        self.assertIn("unknown tool", result.text)


if __name__ == "__main__":
    unittest.main()
