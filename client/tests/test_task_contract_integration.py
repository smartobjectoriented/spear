"""Targeted tests for task contract runtime integration (H1.4)."""

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from evidence.task_contract import CheckSpec, ContractOutcome, CheckStatus
from runtime.task_contract_runner import (
    CheckRun,
    CheckRunStatus,
    DeclaredCheck,
    TaskContractDeclaration,
)
from runtime.task_contract_integration import (
    ContractIntegration,
    attach_contract_integration,
    contract_blocks_finalization,
    contract_note,
    contract_prevents_completion,
    get_contract_evaluation,
    run_contract_checks,
    should_suppress_generic_check,
)


class FakeRunner:
    def __init__(self, results=None):
        self.results = results or {}
        self.calls = []

    def __call__(self, command: str) -> CheckRun:
        self.calls.append(command)
        if command in self.results:
            return self.results[command]
        return CheckRun(status=CheckRunStatus.COMPLETED, exit_code=0)


class FakeWorkingState:
    def __init__(self):
        self.mutation_generation = 0
        self.terminal_status = "running"


class FakeContext:
    def __init__(self):
        self.working_state = FakeWorkingState()
        self.core_source_epoch = 0
        self.contract_integration = None
        self.project_commands = None


def sample_declaration() -> TaskContractDeclaration:
    return TaskContractDeclaration(
        contract_id="test-contract",
        checks=(
            DeclaredCheck(
                spec=CheckSpec("unit_test", required=True,
                               scope="unit tests"),
                command="pytest tests/unit -q",
            ),
            DeclaredCheck(
                spec=CheckSpec("lint", required=False,
                               scope="code style"),
                command="ruff check .",
            ),
        ),
    )


class ContractIntegrationTests(unittest.TestCase):
    def test_attach_creates_integration(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)

        self.assertIsNotNone(context.contract_integration)
        self.assertEqual(context.contract_integration.declaration, declaration)
        self.assertEqual(context.contract_integration.executor, runner)

    def test_run_contract_checks_without_integration_returns_none(self):
        context = FakeContext()
        evaluation = get_contract_evaluation(context)

        self.assertIsNone(evaluation)

    def test_run_contract_checks_with_integration_returns_evaluation(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)

        self.assertIsNotNone(evaluation)
        self.assertEqual(evaluation.outcome, ContractOutcome.VERIFIED)
        self.assertEqual(len(runner.calls), 2)
        self.assertIn("pytest tests/unit -q", runner.calls)
        self.assertIn("ruff check .", runner.calls)

    def test_contract_evaluation_caches_by_generation(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)

        eval1 = get_contract_evaluation(context)
        eval2 = get_contract_evaluation(context)

        self.assertEqual(eval1, eval2)
        self.assertEqual(len(runner.calls), 2)

        context.working_state.mutation_generation += 1
        eval3 = get_contract_evaluation(context)

        self.assertNotEqual(eval1, eval3)
        self.assertEqual(len(runner.calls), 4)

    def test_epoch_only_change_invalidates_completion_and_reruns(self):
        context = FakeContext()
        runner = FakeRunner()
        attach_contract_integration(context, sample_declaration(), runner)
        evaluation = get_contract_evaluation(context)
        self.assertFalse(contract_prevents_completion(context, evaluation))
        context.core_source_epoch += 1
        self.assertTrue(contract_prevents_completion(context, evaluation))
        get_contract_evaluation(context)
        self.assertEqual(len(runner.calls), 4)

    def test_missing_evaluation_blocks_declared_contract(self):
        context = FakeContext()
        attach_contract_integration(context, sample_declaration(), FakeRunner())
        self.assertTrue(contract_prevents_completion(context, None))

    def test_should_suppress_generic_check_without_contract(self):
        context = FakeContext()

        self.assertFalse(should_suppress_generic_check(context, "make"))

    def test_should_suppress_probed_command_when_contract_active(self):
        context = FakeContext()

        class FakeCommands:
            def origin(self, command):
                return "probed"

        context.project_commands = FakeCommands()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)

        self.assertTrue(should_suppress_generic_check(context, "make"))

    def test_should_not_suppress_configured_command_when_contract_active(self):
        context = FakeContext()

        class FakeCommands:
            def origin(self, command):
                return "configured"

        context.project_commands = FakeCommands()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)

        self.assertFalse(should_suppress_generic_check(context, "make"))


class ContractNoteTests(unittest.TestCase):
    def test_contract_note_none_returns_empty(self):
        note = contract_note(None)

        self.assertEqual(note, "")

    def test_contract_note_verified(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)
        note = contract_note(evaluation)

        self.assertIn("TASK CONTRACT — VERIFIED", note)
        self.assertIn("unit_test", note)
        self.assertIn("lint", note)
        self.assertIn("All required checks passed", note)

    def test_contract_note_failed(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner(results={
            "pytest tests/unit -q": CheckRun(
                status=CheckRunStatus.COMPLETED, exit_code=1),
        })

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)
        note = contract_note(evaluation)

        self.assertIn("TASK CONTRACT — FAILED", note)
        self.assertIn("One or more checks failed", note)
        self.assertIn("unit_test", note)

    def test_contract_note_blocked_external(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner(results={
            "ruff check .": CheckRun(
                status=CheckRunStatus.BLOCKED,
                blocked_reason="ruff not installed"),
        })

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)
        note = contract_note(evaluation)

        self.assertIn("TASK CONTRACT — BLOCKED_EXTERNAL", note)
        self.assertIn("an optional check could not run", note)


class ContractPreventsCompletionTests(unittest.TestCase):
    def test_no_contract_does_not_prevent(self):
        self.assertFalse(contract_prevents_completion(None, None))

    def test_verified_contract_does_not_prevent(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)

        self.assertFalse(contract_prevents_completion(context, evaluation))

    def test_failed_contract_prevents(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner(results={
            "pytest tests/unit -q": CheckRun(
                status=CheckRunStatus.COMPLETED, exit_code=1),
        })

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)

        self.assertTrue(contract_prevents_completion(context, evaluation))

    def test_blocked_contract_prevents(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)
        evaluation = get_contract_evaluation(context)

        # A verified contract does not prevent completion
        self.assertFalse(contract_prevents_completion(context, evaluation))


class ContractBlocksFinalizationTests(unittest.TestCase):
    def test_no_evaluation_returns_empty(self):
        context = FakeContext()
        message = contract_blocks_finalization(context)

        self.assertEqual(message, "")

    def test_verified_contract_returns_empty(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner()

        attach_contract_integration(context, declaration, runner)
        context._contract_evaluation = get_contract_evaluation(context)
        message = contract_blocks_finalization(context)

        self.assertEqual(message, "")

    def test_failed_contract_returns_message(self):
        context = FakeContext()
        declaration = sample_declaration()
        runner = FakeRunner(results={
            "pytest tests/unit -q": CheckRun(
                status=CheckRunStatus.COMPLETED, exit_code=1),
        })

        attach_contract_integration(context, declaration, runner)
        context._contract_evaluation = get_contract_evaluation(context)
        message = contract_blocks_finalization(context)

        self.assertIn("CONTRACT NOT VERIFIED", message)


if __name__ == "__main__":
    unittest.main()