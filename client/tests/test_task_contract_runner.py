"""The contract runner must record typed evidence, never invent it."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from evidence.task_contract import CheckSpec, ContractOutcome, CheckStatus
from runtime.task_contract_runner import (
    CheckRun,
    CheckRunStatus,
    CheckRunner,
    ContractRunner,
    DeclaredCheck,
    TaskContractDeclaration,
)


def sample_declaration() -> TaskContractDeclaration:
    return TaskContractDeclaration(
        contract_id="oc-02",
        checks=(
            DeclaredCheck(
                spec=CheckSpec("targeted_test", required=True,
                               scope="native targeted test"),
                command="ctest --test-dir build -R native_targeted",
            ),
            DeclaredCheck(
                spec=CheckSpec("broad_build", required=False,
                               scope="generic cmake build"),
                command="cmake --build build",
            ),
        ),
    )


class FakeRunner:
    """A check runner that returns canned typed results and records calls."""

    def __init__(self, results=None, default=None):
        self.results = results or {}
        self.default = default
        self.calls: list[str] = []

    def __call__(self, command: str) -> CheckRun:
        self.calls.append(command)
        if command in self.results:
            return self.results[command]
        if self.default is not None:
            return self.default
        raise AssertionError(f"unexpected command: {command!r}")


class FakeTree:
    """Mutable tree state: generation and source epoch as the runtime sees
    them."""

    def __init__(self, generation: int = 0, epoch: object = 0):
        self.generation = generation
        self.epoch = epoch

    def generation_source(self) -> int:
        return self.generation

    def epoch_source(self) -> object:
        return self.epoch


class DeclarationTests(unittest.TestCase):
    def test_requires_at_least_one_check(self):
        with self.assertRaises(ValueError):
            TaskContractDeclaration(contract_id="c", checks=())

    def test_requires_at_least_one_required_check(self):
        with self.assertRaises(ValueError):
            TaskContractDeclaration(contract_id="c", checks=(
                DeclaredCheck(
                    spec=CheckSpec("a", required=False, scope="s"),
                    command="true",
                ),
            ))

    def test_rejects_duplicate_check_ids(self):
        with self.assertRaises(ValueError):
            TaskContractDeclaration(contract_id="c", checks=(
                DeclaredCheck(
                    spec=CheckSpec("a", required=True, scope="s"),
                    command="true",
                ),
                DeclaredCheck(
                    spec=CheckSpec("a", required=False, scope="s2"),
                    command="false",
                ),
            ))

    def test_rejects_empty_command(self):
        with self.assertRaises(ValueError):
            DeclaredCheck(
                spec=CheckSpec("a", required=True, scope="s"),
                command="   ",
            )

    def test_normalizes_mutable_input(self):
        checks = [DeclaredCheck(
            spec=CheckSpec("a", required=True, scope="s"), command="true")]
        declaration = TaskContractDeclaration(contract_id="c", checks=checks)
        checks.clear()
        self.assertEqual(len(declaration.checks), 1)
        self.assertEqual(declaration.checks[0].command, "true")

    def test_to_contract_keeps_bindings_and_flags(self):
        declaration = sample_declaration()
        contract = declaration.to_contract()
        self.assertEqual(contract.contract_id, "oc-02")
        self.assertEqual(
            contract.spec_for("targeted_test").scope, "native targeted test")
        self.assertFalse(contract.spec_for("broad_build").required)


class CheckRunTypeTests(unittest.TestCase):
    def test_completed_requires_exit_code(self):
        with self.assertRaises(ValueError):
            CheckRun(status=CheckRunStatus.COMPLETED)

    def test_blocked_requires_reason(self):
        with self.assertRaises(ValueError):
            CheckRun(status=CheckRunStatus.BLOCKED)
        with self.assertRaises(ValueError):
            CheckRun(status=CheckRunStatus.BLOCKED, blocked_reason="  ")

    def test_blocked_cannot_carry_exit_code(self):
        with self.assertRaises(ValueError):
            CheckRun(status=CheckRunStatus.BLOCKED, exit_code=1,
                     blocked_reason="missing capnp")

    def test_exit_code_must_not_be_bool(self):
        with self.assertRaises(TypeError):
            CheckRun(status=CheckRunStatus.COMPLETED, exit_code=True)

    def test_exit_code_must_be_a_real_int(self):
        with self.assertRaises(TypeError):
            CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0.0)
        with self.assertRaises(TypeError):
            CheckRun(status=CheckRunStatus.COMPLETED, exit_code="0")

    def test_status_must_be_a_check_run_status(self):
        with self.assertRaises(TypeError):
            CheckRun(status="completed", exit_code=0)
        with self.assertRaises(TypeError):
            CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0,
                     blocked_reason=1)

    def test_completed_cannot_be_blocked(self):
        with self.assertRaises(ValueError):
            CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0,
                     blocked_reason="oops")


class ExactCommandTests(unittest.TestCase):
    def test_runs_the_declared_command_verbatim(self):
        runner = FakeRunner(results={
            "ctest --test-dir build -R native_targeted":
                CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0),
            "cmake --build build":
                CheckRun(status=CheckRunStatus.BLOCKED,
                         blocked_reason="capnp missing"),
        })
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        contract.run()
        self.assertEqual(
            runner.calls,
            ["ctest --test-dir build -R native_targeted",
             "cmake --build build"])

    def test_runner_must_return_a_check_run(self):
        def bad_runner(command: str):
            return "exit 0"

        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), bad_runner,
                                  tree.generation_source, tree.epoch_source)
        with self.assertRaises(TypeError):
            contract.run()


class CacheTests(unittest.TestCase):
    def test_runs_each_command_once_per_generation_and_epoch(self):
        runner = FakeRunner(default=CheckRun(
            status=CheckRunStatus.COMPLETED, exit_code=0))
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        contract.run()
        contract.run()
        self.assertEqual(len(runner.calls), 2)

    def test_generation_change_invalidates_cache(self):
        runner = FakeRunner(default=CheckRun(
            status=CheckRunStatus.COMPLETED, exit_code=0))
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        contract.run()
        tree.generation += 1
        contract.run()
        self.assertEqual(len(runner.calls), 4)

    def test_source_epoch_change_invalidates_cache(self):
        runner = FakeRunner(default=CheckRun(
            status=CheckRunStatus.COMPLETED, exit_code=0))
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        contract.run()
        tree.epoch = "epoch-2"
        contract.run()
        self.assertEqual(len(runner.calls), 4)


class MutationDuringRunTests(unittest.TestCase):
    def test_observation_is_stamped_with_pre_run_generation(self):
        tree = FakeTree()

        def mutating_runner(command: str) -> CheckRun:
            # The command itself edits the tree while it runs.
            tree.generation += 1
            return CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0)

        contract = ContractRunner(sample_declaration(), mutating_runner,
                                  tree.generation_source, tree.epoch_source)
        observations = contract.run()
        # The mixed run is discarded: no observation may pass on a tree
        # that moved mid-run, so every check comes back blocked at the
        # current generation.
        for obs in observations:
            self.assertIsNone(obs.exit_code)
            self.assertTrue(obs.blocked_reason)
            self.assertEqual(obs.generation, tree.generation)
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)

    def test_epoch_change_mid_run_is_also_discarded(self):
        tree = FakeTree()

        def epoch_moving_runner(command: str) -> CheckRun:
            # The command moves the source epoch without touching the
            # mutation generation: a source edit the generation counter
            # does not see must still invalidate the run.
            tree.epoch = "epoch-2"
            return CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0)

        contract = ContractRunner(sample_declaration(), epoch_moving_runner,
                                  tree.generation_source, tree.epoch_source)
        observations = contract.run()
        # The mixed run is discarded: no observation may pass on a tree
        # that moved mid-run, so every check comes back blocked at the
        # current generation, and nothing is cached.
        for obs in observations:
            self.assertIsNone(obs.exit_code)
            self.assertTrue(obs.blocked_reason)
        self.assertEqual(len(contract._cache), 0)
        # A later pass over the now-stable tree is a fresh, verified run.
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)

    def test_mixed_run_is_not_cached_and_later_stable_rerun_succeeds(self):
        tree = FakeTree()
        moved = [False]
        calls: list[str] = []

        def flaky_runner(command: str) -> CheckRun:
            calls.append(command)
            if not moved[0]:
                # The first command moves the tree; the run is abandoned
                # and the remaining commands are never attempted.
                moved[0] = True
                tree.generation += 1
            return CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0)

        contract = ContractRunner(sample_declaration(), flaky_runner,
                                  tree.generation_source, tree.epoch_source)
        first_evaluation = contract.evaluate()
        self.assertEqual(first_evaluation.outcome, ContractOutcome.UNVERIFIED)
        # One command ran before the move was detected; the second check
        # never ran against the moved tree, and the mixed run cached
        # nothing.
        self.assertEqual(len(calls), 1)
        self.assertEqual(len(contract._cache), 0)
        # The rerun sees a stable tree: both commands run, the contract
        # verifies, and the cache now holds that key only.
        second_evaluation = contract.evaluate()
        self.assertEqual(second_evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(len(calls), 3)
        self.assertEqual(len(contract._cache), 2)
        self.assertEqual(contract._cache_key, (1, 0))

    def test_cache_holds_only_the_latest_stable_key(self):
        runner = FakeRunner(default=CheckRun(
            status=CheckRunStatus.COMPLETED, exit_code=0))
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        contract.run()
        tree.generation += 1
        contract.run()
        # The superseded generation's evidence is evicted, not kept.
        self.assertEqual(len(contract._cache), 2)
        self.assertEqual(contract._cache_key, (1, 0))


class MissingRunnerTests(unittest.TestCase):
    def test_no_runner_blocks_every_check(self):
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), None,
                                  tree.generation_source, tree.epoch_source)
        observations = contract.run()
        self.assertEqual(len(observations), 2)
        for obs in observations:
            self.assertIsNone(obs.exit_code)
            self.assertTrue(obs.blocked_reason)

    def test_no_runner_with_required_check_is_unverified_not_failed(self):
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), None,
                                  tree.generation_source, tree.epoch_source)
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)

    def test_raising_runner_is_a_block_not_a_failure(self):
        def raising_runner(command: str) -> CheckRun:
            raise RuntimeError("sandbox denied")

        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), raising_runner,
                                  tree.generation_source, tree.epoch_source)
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.UNVERIFIED)
        for result in evaluation.results:
            self.assertEqual(result.status, CheckStatus.BLOCKED)


class Oc02Tests(unittest.TestCase):
    def test_required_pass_plus_blocked_optional_stays_blocked_external(self):
        runner = FakeRunner(results={
            "ctest --test-dir build -R native_targeted":
                CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0),
            "cmake --build build":
                CheckRun(status=CheckRunStatus.BLOCKED,
                         blocked_reason="capnp missing"),
        })
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.BLOCKED_EXTERNAL)
        by_id = {r.check_id: r for r in evaluation.results}
        self.assertEqual(by_id["targeted_test"].status, CheckStatus.VERIFIED)
        self.assertEqual(by_id["broad_build"].status, CheckStatus.BLOCKED)
        # The two scopes stay separately reported: the required scope
        # passed, the optional scope is blocked externally -- neither is
        # waived into a pass nor downgraded into a failure.
        self.assertEqual(len(evaluation.verified), 1)
        self.assertEqual(len(evaluation.blocked_optional), 1)
        self.assertEqual(evaluation.failed, ())

    def test_relevant_failure_fails_the_contract(self):
        runner = FakeRunner(results={
            "ctest --test-dir build -R native_targeted":
                CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0),
            "cmake --build build":
                CheckRun(status=CheckRunStatus.COMPLETED, exit_code=1),
        })
        tree = FakeTree()
        contract = ContractRunner(sample_declaration(), runner,
                                  tree.generation_source, tree.epoch_source)
        evaluation = contract.evaluate()
        self.assertEqual(evaluation.outcome, ContractOutcome.FAILED)
        by_id = {r.check_id: r for r in evaluation.results}
        self.assertEqual(by_id["broad_build"].status, CheckStatus.FAILED)


class GenerationSourceTests(unittest.TestCase):
    def test_rejects_negative_generation(self):
        tree = FakeTree(generation=-1)
        contract = ContractRunner(sample_declaration(), None,
                                  tree.generation_source, tree.epoch_source)
        with self.assertRaises(ValueError):
            contract.run()

    def test_rejects_bool_generation(self):
        def bad_source() -> int:
            return True

        contract = ContractRunner(sample_declaration(), None, bad_source)
        with self.assertRaises(TypeError):
            contract.run()

    def test_rejects_float_generation(self):
        def bad_source() -> int:
            return 3.0

        contract = ContractRunner(sample_declaration(), None, bad_source)
        with self.assertRaises(TypeError):
            contract.run()


if __name__ == "__main__":
    unittest.main()