"""A capability no spelling can get stops the turn.

Told "Granted in --ask or --auto mode ... instead of retrying", a turn still
respelled the same refused test run seven times, then spent thirteen minutes
generating a heredoc that the same refusal stopped. The refusal breaker
counted those as different operations, because each command was different.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from harness import control_plane
from harness.safeguards import refusal_breaker  # noqa: E402
from agent.integration.agent_context import RuntimeTerminalReason  # noqa: E402
from agent.integration.agent_runtime import AgentRuntime  # noqa: E402
from state.tracing import EventType, TraceEmitter  # noqa: E402
from tests.test_agent_loop import Host, call, turn  # noqa: E402
from tests.test_agent_runtime import MemoryRecorder, make_context  # noqa: E402
from tests.test_core_runtime import TOOLS, Backend, _Recording  # noqa: E402

REFUSAL = ("refused: required capabilities are not allowed: workspace:write for this "
           "turn, because the request says \"Do not modify any file.\". The session's "
           "auto mode does not lift a limit the turn itself set.")
AUTO_READ_ONLY = ("auto", "request")


class Counting(unittest.TestCase):
    def observe(self, breaker, command, result=REFUSAL, refused=True,
                authorization=AUTO_READ_ONLY):
        return breaker.observe("terminal", {"command": command}, result, refused,
                               authorization=authorization)

    def test_two_spellings_of_one_missing_capability_trip(self):
        breaker = refusal_breaker.RefusalBreaker()

        self.assertFalse(self.observe(breaker, "python3 -m pytest tests"))
        self.assertTrue(self.observe(breaker, "PYTHONDONTWRITEBYTECODE=1 python3 -m unittest"))
        self.assertIn("workspace:write", breaker.conclusion())
        self.assertIn("Do not modify any file.", breaker.conclusion())

    def test_a_change_of_authorization_starts_again(self):
        breaker = refusal_breaker.RefusalBreaker()

        self.observe(breaker, "echo a > a", authorization=("auto", "gate"))
        self.assertFalse(self.observe(breaker, "echo a > a", authorization=("auto", "")))

    def test_another_capability_is_another_count(self):
        breaker = refusal_breaker.RefusalBreaker()
        network = REFUSAL.replace("workspace:write", "network")

        self.observe(breaker, "pip install x")
        self.assertFalse(self.observe(breaker, "curl x", result=network))

    def test_failures_and_other_refusals_keep_their_own_limit(self):
        breaker = refusal_breaker.RefusalBreaker()

        for index in range(4):
            self.assertFalse(self.observe(breaker, f"curl{index}",
                                          result="refused: 'curl' is not allowlisted"))

        for index in range(10):
            self.assertFalse(self.observe(breaker, "false", result="exit 1", refused=False))

    def test_the_policy_class_names_it(self):
        self.assertEqual("capability", control_plane.policy_class(REFUSAL))
        self.assertEqual("capability", control_plane.policy_class(
            "workspace_mutating commands are disabled in safe mode"))


class _CapabilityRefusing(_Recording):
    """A host whose turn has no workspace:write: every write is refused."""

    def __init__(self, host, record, states):
        super().__init__(host, record)
        self.states = states

    def authorization_state(self):
        return self.states[0] if len(self.states) == 1 else self.states.pop(0)

    def authorize(self, name, arguments):
        if name == "terminal" and ">" in str(arguments.get("command")):
            return REFUSAL
        return self._host.authorize(name, arguments)


class ATurnIsStopped(unittest.TestCase):
    def run_turn(self, turns, states=(AUTO_READ_ONLY,)):
        root = tempfile.mkdtemp()
        Path(root, "a.sh").write_text("#!/bin/sh\necho alpha\n")
        backend = Backend(turns)
        self.recorder = MemoryRecorder()
        context = make_context(backend, rounds=500, actions=500,
                               trace=TraceEmitter(self.recorder))
        context.execution_core = "coding"
        context.tools = TOOLS
        context.project_root = root
        host = Host(root)
        context.coding_host = lambda ctx, cache, record: _CapabilityRefusing(
            host, record, list(states))
        return AgentRuntime().run(context), backend

    def test_respelling_a_refused_write_ends_the_turn_at_the_second(self):
        respelled = [turn("", call("a", "terminal", command="echo a > out.txt")),
                     turn("", call("b", "terminal", command="cat > out.txt <<'EOF'\na\nEOF")),
                     turn("", call("c", "terminal", command="printf a > out.txt")),
                     turn("never reached")]
        result, backend = self.run_turn(respelled)

        self.assertEqual(RuntimeTerminalReason.STALLED, result.terminal_reason)
        self.assertIn("2 commands were refused for the same missing capability "
                      "(workspace:write)", result.final_response)
        self.assertEqual(2, len(backend.raw))
        self.assertIn(EventType.REPEATED_REFUSAL_STOPPED,
                      [event.event_type for event in self.recorder.events])

    def test_a_turn_that_changes_course_after_one_refusal_finishes(self):
        result, _ = self.run_turn([
            turn("", call("a", "terminal", command="echo a > out.txt")),
            turn("", call("r", "read_file", path="a.sh")),
            turn("Blocked on workspace:write; a.sh echoes alpha.")])

        self.assertEqual(RuntimeTerminalReason.COMPLETED, result.terminal_reason)

    def test_an_authorization_that_changed_between_refusals_is_not_a_loop(self):
        result, _ = self.run_turn([
            turn("", call("a", "terminal", command="echo a > out.txt")),
            turn("", call("b", "terminal", command="echo b > out.txt")),
            turn("done")], states=(("auto", "gate"), ("auto", "request")))

        self.assertEqual(RuntimeTerminalReason.COMPLETED, result.terminal_reason)


if __name__ == "__main__":
    unittest.main()
