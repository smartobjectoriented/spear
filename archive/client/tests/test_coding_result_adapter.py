"""The coding bridge preserves the model-visible result and observed effects."""
import unittest

from agent.host import ToolRecord
from agent.integration.agent_core_turn import _core_envelope
from cli.tool_routing import envelope_to_record
from harness.tool_registry import coding_tool_specs
from harness.tool_router import ToolResultEnvelope, ToolResultStatus


def envelope(
    *,
    name="write_file",
    status=ToolResultStatus.OK,
    success=True,
    text="full result",
    model_content="full result",
    exit_code=None,
    metadata=None,
    affected_paths=(),
    read_paths=(),
):
    return ToolResultEnvelope(
        tool_call_id="call-1",
        action_id="action-1",
        tool_name=name,
        success=success,
        status=status,
        text=text,
        model_content=model_content,
        category="command" if name == "terminal" else "file",
        duration_seconds=0.01,
        output_bytes=len(text.encode("utf-8")),
        exit_code=exit_code,
        metadata=metadata or {},
        affected_paths=tuple(affected_paths),
        read_paths=tuple(read_paths),
        mutation=bool(affected_paths),
        error_category=None if success else status.value,
        error_summary=None if success else text[:240],
    )


class CodingResultAdapterTests(unittest.TestCase):
    def test_round_trip_preserves_normal_terminal_record(self):
        source = ToolRecord(
            "call-1", "terminal", {"command": "pwd"}, "/workspace\n", True,
            read_paths=("/workspace",), command="pwd", exit_code=0,
            metadata={"mutation_effect": "noop"},
        )
        result = envelope_to_record(
            _core_envelope(source), arguments=source.arguments
        )
        self.assertEqual(result, source)

    def test_refusal_and_timeout_flags_are_reconstructed_from_status(self):
        refused = ToolRecord(
            "call-1", "write_file", {"path": "x", "content": "x"},
            '{"error":"denied"}', False, refused=True,
        )
        refused_result = envelope_to_record(
            _core_envelope(refused), arguments=refused.arguments
        )
        self.assertTrue(refused_result.refused)
        self.assertFalse(refused_result.ok)

        timed_out = ToolRecord(
            "call-1", "terminal", {"command": "sleep 20"},
            "timed out", False, command="sleep 20", timed_out=True,
        )
        timeout_result = envelope_to_record(
            _core_envelope(timed_out), arguments=timed_out.arguments
        )
        self.assertTrue(timeout_result.timed_out)
        self.assertFalse(timeout_result.refused)

    def test_unverified_mutation_is_demoted_and_observed_path_is_retained(self):
        source = ToolRecord(
            "call-1", "write_file", {"path": "file.txt", "content": "x"},
            "write completed", True,
            metadata={
                "mutation_effect": "unverified",
                "mutation_observed": True,
                "mutation_path": "/workspace/file.txt",
            },
        )
        result = envelope_to_record(
            _core_envelope(source), arguments=source.arguments
        )
        self.assertFalse(result.ok)
        self.assertEqual(result.changed_paths, ("/workspace/file.txt",))

    def test_noop_mutation_does_not_report_changed_paths(self):
        source = ToolRecord(
            "call-1", "write_file", {"path": "file.txt", "content": "x"},
            "unchanged", True, changed_paths=("/workspace/file.txt",),
            metadata={"mutation_effect": "noop"},
        )
        result = envelope_to_record(
            _core_envelope(source), arguments=source.arguments
        )
        self.assertEqual(result.changed_paths, ())

    def test_record_contains_exact_model_content_not_full_stored_text(self):
        result = envelope_to_record(
            envelope(text="full stored result", model_content="model preview"),
            arguments={"path": "x"},
        )
        self.assertEqual(result.result, "model preview")
        self.assertNotEqual(result.result, "full stored result")

    def test_coding_result_policy_preserves_hermes_output_caps(self):
        for spec in coding_tool_specs():
            self.assertGreaterEqual(spec.result_policy.model_context_chars, 120_000)
            self.assertGreaterEqual(spec.result_policy.preview_chars, 120_000)
            self.assertFalse(spec.result_policy.store_large_results)


if __name__ == "__main__":
    unittest.main()
