"""H6 evidence comparison is advisory, bounded and grounded."""
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from agent import dispatch, tools
from agent.host import ToolRecord, CommandOutcome
from learning.causal_review import CausalReview, enabled
from tests.test_agent_loop import Host


def record(id="a", code=1, key="command", env="env", **overrides):
    metadata = {"causal_command_key": key, "causal_env_key": env,
                "causal_executed": True}
    metadata.update(overrides.pop("metadata", {}))
    return ToolRecord(id, "terminal", {"command": "private command"},
                      "private output", code == 0, exit_code=code,
                      metadata=metadata, **overrides)


class CausalReviewTests(unittest.TestCase):
    def test_failure_change_same_check_success_is_not_causal_proof(self):
        review = CausalReview()
        first = review.observe(record("a"), 0, 0)
        self.assertEqual(first.kind, "initial_failure")
        second = review.observe(record("b", 0), 1, 1)
        self.assertEqual(second.kind, "transition")
        self.assertEqual(second.metadata()["previous_call_id"], "a")
        self.assertEqual(second.metadata()["previous_exit_code"], 1)
        self.assertEqual(second.metadata()["generation_before"], 1)
        self.assertIn("not proof", second.diagnostic())
        self.assertNotIn("private", str(second.metadata()))
        self.assertNotIn("private", second.diagnostic())

    def test_transition_without_observed_mutation_and_reverse(self):
        review = CausalReview()
        review.observe(record("a", 0), 0, 0)
        failure = review.observe(record("b", 2), 0, 0)
        self.assertEqual(failure.kind, "transition")
        success = review.observe(record("c", 0), 0, 0)
        self.assertIn("Unobserved changes", success.diagnostic())
        self.assertEqual(success.metadata()["generation_before"], 0)

    def test_same_exit_is_not_claimed_to_be_same_error(self):
        review = CausalReview()
        review.observe(record("a", 1), 0, 0)
        note = review.observe(record("b", 2), 0, 0)
        self.assertEqual(note.kind, "repeated_failure")
        self.assertIn("does not establish identical errors", note.diagnostic())
        self.assertIsNone(review.observe(record("c", 2), 1, 1))

    def test_different_identity_is_not_a_comparison(self):
        review = CausalReview()
        review.observe(record("a", key="one"), 0, 0)
        self.assertIsNone(review.observe(record("b", 0, key="two"), 1, 1))
        self.assertEqual(review.observe(record("c", 0, key="one"), 1, 1).kind,
                         "transition")

    def test_environment_change_and_unknown_are_confounds(self):
        review = CausalReview()
        review.observe(record("a", env="old"), 0, 0)
        note = review.observe(record("b", 0, env="new"), 1, 1)
        self.assertEqual(note.environment, "changed_snapshot")
        self.assertNotIn("old", str(note.metadata()))
        self.assertNotIn("new", str(note.metadata()))
        note = review.observe(record("c", 1, env=None), 1, 1)
        self.assertEqual(note.environment, "unknown")

    def test_denied_timeout_cancelled_unknown_do_not_replace_baseline(self):
        review = CausalReview()
        review.observe(record("a"), 0, 0)
        for item in (record("denied", refused=True), record("timeout", timed_out=True)):
            note = review.observe(item, 0, 0)
            self.assertEqual(note.kind, "not_executed")
            self.assertIsNone(note.metadata()["exit_code"])
            self.assertIn("not evidence of a source defect", note.diagnostic())
        for item in (record("cancel", 130, metadata={"causal_executed": False}),
                     record("unknown", None), record("wrapper", -1),
                     record("ambiguous", key=None)):
            self.assertIsNone(review.observe(item, 0, 0))
        note = review.observe(record("b", 0), 1, 1)
        self.assertEqual(note.previous.call_id, "a")

    def test_masked_zero_does_not_replace_negative_baseline(self):
        review = CausalReview()
        review.observe(record("a"), 0, 0)
        masked = record("b", 0, command="make | tail -10")
        masked.result = '{"output":"error", "hint":"exit_code 0 here is the status of the last pipeline command"}'
        note = review.observe(masked, 0, 0)
        self.assertEqual(note.kind, "inconclusive_status")
        self.assertIn("Do not use it as a successful", note.diagnostic())
        self.assertEqual(review.observe(record("c", 0), 1, 1).previous.call_id, "a")

    def test_trailing_echo_status_is_inconclusive(self):
        review = CausalReview()
        note = review.observe(record("a", 0, command='make; echo "EXIT: $?"'), 0, 0)
        self.assertEqual(note.kind, "inconclusive_status")
        self.assertEqual(len(review._seen), 0)
        self.assertIsNone(review.observe(record("b", 0, command='echo "a; b"'), 0, 0))

    def test_bounded_history_and_advisories(self):
        review = CausalReview(capacity=2, max_initial=1, max_repeated=1,
                              max_transitions=1)
        self.assertIsNotNone(review.observe(record("a", key="a"), 0, 0))
        self.assertIsNone(review.observe(record("b", key="b"), 0, 0))
        self.assertIsNone(review.observe(record("c", key="c"), 0, 0))
        self.assertEqual(len(review._seen), 2)
        self.assertIsNone(review.observe(record("a2", 0, key="a"), 0, 0))
        self.assertIsNotNone(review.observe(record("c2", 0, key="c"), 0, 0))
        self.assertIsNone(review.observe(record("c3", 1, key="c"), 0, 0))

    def test_toggle(self):
        with patch.dict(os.environ, {"SPEAR_CAUSAL_REVIEW": "0"}):
            self.assertFalse(enabled())
        with patch.dict(os.environ, {"SPEAR_CAUSAL_REVIEW": "1"}):
            self.assertTrue(enabled())


class DispatchIdentityTests(unittest.TestCase):
    def test_actual_shell_identity_and_carried_environment(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "sub").mkdir()
            host = Host(root)
            state = tools.new_state()
            def run(command, **args):
                return dispatch.execute(host, state, "call", "terminal",
                                        {"command": command, **args}, ("terminal",))[1]
            first = run("false")
            second = run("false")
            self.assertTrue(first.metadata["causal_executed"])
            self.assertEqual(first.metadata["causal_command_key"],
                             second.metadata["causal_command_key"])
            run("export H6_TEST_MARK=one")
            third = run("false")
            self.assertNotEqual(second.metadata["causal_env_key"],
                                third.metadata["causal_env_key"])
            self.assertEqual(second.metadata["causal_command_key"],
                             third.metadata["causal_command_key"])
            different = run("false", workdir="sub")
            self.assertNotEqual(third.metadata["causal_command_key"],
                                different.metadata["causal_command_key"])
            self.assertNotEqual(third.metadata["causal_command_key"],
                                run("true").metadata["causal_command_key"])
            self.assertNotIn("H6_TEST_MARK", str(third.metadata))

    def test_cancelled_and_failed_start_are_not_executed(self):
        with tempfile.TemporaryDirectory() as root:
            host = Host(root)
            for status in ("cancelled", "timeout", "error"):
                with patch.object(host, "run_command",
                                  return_value=CommandOutcome(status, "", None)):
                    item = dispatch.execute(host, tools.new_state(), "a", "terminal",
                                            {"command": "false"}, ("terminal",))[1]
                    self.assertFalse(item.metadata["causal_executed"])
