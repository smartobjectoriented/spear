"""The evidence contract must judge recorded facts, never model claims."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from evidence.task_contract import (
    CheckSpec,
    CheckStatus,
    ContractOutcome,
    Observation,
    TaskContract,
)


def sample_contract() -> TaskContract:
    return TaskContract("oc02", (
        CheckSpec("targeted_test", required=True, scope="targeted native test"),
        CheckSpec("generic_build", required=False, scope="generic cmake build"),
    ))


class Declaration(unittest.TestCase):
    def test_empty_contract_rejected(self):
        with self.assertRaises(ValueError):
            TaskContract("x", ())

    def test_duplicate_check_id_rejected(self):
        with self.assertRaises(ValueError):
            TaskContract("x", (CheckSpec("a", True, "s"),
                               CheckSpec("a", False, "s")))

    def test_blank_ids_rejected(self):
        with self.assertRaises(ValueError):
            CheckSpec(" ", True, "s")
        with self.assertRaises(ValueError):
            CheckSpec("a", True, "")

    def test_contract_without_required_check_rejected(self):
        with self.assertRaises(ValueError):
            TaskContract("x", (CheckSpec("a", required=False, scope="s"),))

    def test_contract_is_frozen_after_declaration(self):
        # The check set cannot be extended or replaced after declaration;
        # a late-declared check could never have valid observations.
        contract = sample_contract()
        with self.assertRaises(Exception):
            contract.checks = (CheckSpec("late", True, "s"),)

    def test_contract_normalizes_mutable_input(self):
        # A list handed in at construction must not let a later caller-side
        # mutation change the frozen contract.
        specs = [CheckSpec("a", required=True, scope="s")]
        contract = TaskContract("x", specs)
        specs.append(CheckSpec("b", required=False, scope="s"))
        self.assertEqual(len(contract.checks), 1)


class Oc02Case(unittest.TestCase):
    """The production case: targeted test passed, broad build blocked."""

    def test_scoped_success_does_not_waive_blocked_broader_check(self):
        contract = sample_contract()
        evaluation = contract.evaluate((
            Observation("targeted_test", 0, generation=3),
            Observation("generic_build", None, generation=3,
                        blocked_reason="capnp headers missing"),
        ), current_generation=3)

        self.assertEqual(evaluation.outcome,
                         ContractOutcome.BLOCKED_EXTERNAL)
        self.assertEqual(evaluation.verified, (
            (r for r in evaluation.results
             if r.check_id == "targeted_test").__next__(),))
        self.assertEqual([r.check_id for r in evaluation.blocked_optional],
                         ["generic_build"])
        self.assertEqual(evaluation.failed, ())
        # The blocked check is reported, never silently waived.
        self.assertEqual(evaluation.blocked_optional[0].detail,
                         "capnp headers missing")

    def test_relevant_failure_fails_even_with_scoped_pass(self):
        contract = sample_contract()
        evaluation = contract.evaluate((
            Observation("targeted_test", 0, generation=3),
            Observation("generic_build", 1, generation=3,
                        blocked_reason=None),
        ), current_generation=3)
        # A generic_build that actually ran and failed is a failed result,
        # not a blocked external one.
        self.assertEqual(evaluation.failed[0].check_id, "generic_build")
        # The optional failure still keeps the contract from being verified;
        # a scoped pass never waives a relevant failure.
        self.assertEqual(evaluation.outcome, ContractOutcome.FAILED)
        self.assertNotIn(evaluation.outcome,
                         (ContractOutcome.VERIFIED, ContractOutcome.BLOCKED_EXTERNAL))


class StaleEvidence(unittest.TestCase):
    def test_stale_pass_never_passes(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 0, generation=1),
        ), current_generation=2)
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)
        self.assertEqual(evaluation.stale[0].status, CheckStatus.STALE)
        self.assertEqual(evaluation.verified, ())

    def test_edits_after_pass_invalidate_the_pass(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        first = contract.evaluate(
            (Observation("tests", 0, generation=1),), current_generation=1)
        self.assertEqual(first.outcome, ContractOutcome.VERIFIED)
        # The tree moved; the same recorded evidence can no longer pass.
        second = contract.evaluate(
            (Observation("tests", 0, generation=1),), current_generation=2)
        self.assertEqual(second.outcome, ContractOutcome.UNVERIFIED)

    def test_fresh_reobservation_after_edit_restores_verified(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 0, generation=1),
            Observation("tests", 0, generation=3),
        ), current_generation=3)
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(evaluation.stale, ())

    def test_stale_failure_surfaces_as_stale_not_failure(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 1, generation=1),
        ), current_generation=2)
        self.assertEqual(evaluation.stale[0].status, CheckStatus.STALE)
        self.assertEqual(evaluation.failed, ())


class ObservationValidation(unittest.TestCase):
    def _contract(self) -> TaskContract:
        return TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))

    def test_bool_exit_code_rejected(self):
        with self.assertRaises(TypeError):
            Observation("tests", True, generation=1)
        with self.assertRaises(TypeError):
            Observation("tests", False, generation=1)

    def test_float_and_string_exit_code_rejected(self):
        with self.assertRaises(TypeError):
            Observation("tests", 0.0, generation=1)
        with self.assertRaises(TypeError):
            Observation("tests", "0", generation=1)

    def test_float_generation_rejected(self):
        with self.assertRaises(TypeError):
            Observation("tests", 0, generation=1.0)
        with self.assertRaises(TypeError):
            Observation("tests", 0, generation="1")

    def test_float_current_generation_rejected(self):
        contract = self._contract()
        with self.assertRaises(ValueError):
            contract.evaluate((), current_generation=1.0)
        with self.assertRaises(ValueError):
            contract.evaluate((), current_generation="1")

    def test_negative_generation_rejected(self):
        with self.assertRaises(ValueError):
            Observation("tests", 0, generation=-1)

    def test_future_generation_rejected_at_evaluation(self):
        contract = self._contract()
        with self.assertRaises(ValueError):
            contract.evaluate(
                (Observation("tests", 0, generation=5),),
                current_generation=3)

    def test_negative_current_generation_rejected(self):
        contract = self._contract()
        with self.assertRaises(ValueError):
            contract.evaluate((), current_generation=-1)

    def test_stale_blocker_is_stale_not_blocked(self):
        # A blocker recorded before the last edit says nothing about the
        # current tree: it must neither pass nor hold the result at BLOCKED.
        contract = sample_contract()
        evaluation = contract.evaluate((
            Observation("targeted_test", 0, generation=3),
            Observation("generic_build", None, generation=2,
                        blocked_reason="capnp headers missing"),
        ), current_generation=3)
        self.assertEqual(evaluation.blocked_optional, ())
        self.assertEqual(evaluation.stale[0].check_id, "generic_build")
        self.assertNotEqual(evaluation.outcome, ContractOutcome.BLOCKED_EXTERNAL)
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)


class FalsePositiveGuards(unittest.TestCase):
    def test_missing_required_check_is_unverified_not_passed(self):
        contract = sample_contract()
        evaluation = contract.evaluate((
            Observation("generic_build", 0, generation=2),
        ), current_generation=2)
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)
        self.assertEqual(evaluation.unverified[0].check_id, "targeted_test")

    def test_exit_code_none_is_unverified_even_without_block(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate(
            (Observation("tests", None, generation=1),),
            current_generation=1)
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)
        self.assertEqual(evaluation.unverified[0].detail,
                         "observation recorded no exit status")

    def test_blocked_reason_is_never_a_pass(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 0, generation=1,
                        blocked_reason="sandbox denied"),
        ), current_generation=1)
        self.assertNotEqual(evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(evaluation.blocked_optional, ())  # it is required
        self.assertEqual(evaluation.results[0].status, CheckStatus.BLOCKED)

    def test_later_blocked_observation_supersedes_earlier_pass(self):
        contract = sample_contract()
        evaluation = contract.evaluate((
            Observation("targeted_test", 0, generation=2),
            Observation("generic_build", 0, generation=1),
            Observation("generic_build", None, generation=2,
                        blocked_reason="dependency removed from cache"),
        ), current_generation=2)
        self.assertEqual(evaluation.outcome,
                         ContractOutcome.BLOCKED_EXTERNAL)
        self.assertEqual(evaluation.blocked_optional[0].detail,
                         "dependency removed from cache")

    def test_unknown_check_observation_is_ignored(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 0, generation=1),
            Observation("other", 1, generation=1),
        ), current_generation=1)
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(len(evaluation.results), 1)

    def test_out_of_order_observations_keep_the_latest_generation(self):
        contract = TaskContract("c", (
            CheckSpec("tests", required=True, scope="targeted tests"),))
        evaluation = contract.evaluate((
            Observation("tests", 0, generation=2),
            Observation("tests", 1, generation=1),
        ), current_generation=2)
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)


class AllRequiredPassIsVerified(unittest.TestCase):
    def test_verified_when_every_required_check_currently_passes(self):
        contract = TaskContract("c", (
            CheckSpec("lint", required=True, scope="lint"),
            CheckSpec("tests", required=True, scope="targeted tests"),
        ))
        evaluation = contract.evaluate((
            Observation("lint", 0, generation=2),
            Observation("tests", 0, generation=2),
        ), current_generation=2)
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(len(evaluation.verified), 2)


if __name__ == "__main__":
    unittest.main()