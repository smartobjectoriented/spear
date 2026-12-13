"""Opt-in task contract integration. Scoped evidence is not generic proof."""
from __future__ import annotations

from dataclasses import dataclass
import uuid

from evidence.task_contract import CheckStatus, ContractOutcome
from task.task_contract_runner import CheckRunner, ContractRunner, TaskContractDeclaration


@dataclass(frozen=True)
class ContractIntegration:
    declaration: TaskContractDeclaration
    executor: CheckRunner

    def make_runner(self, context):
        return ContractRunner(self.declaration, self.executor,
                              lambda: context.working_state.mutation_generation,
                              lambda: getattr(context, "core_source_epoch", None))


def tree_key(context):
    return (context.working_state.mutation_generation,
            getattr(context, "core_source_epoch", None))


def attach_contract_integration(context, declaration, executor):
    if getattr(context, "contract_integration", None) is not None:
        raise ValueError("task contract is already bound")
    context.contract_integration = ContractIntegration(declaration, executor)
    context._contract_runner = context.contract_integration.make_runner(context)


def should_suppress_generic_check(context, command):
    if (getattr(context, "contract_integration", None) is None
            or getattr(context, "execution_core", "coding") != "coding"):
        return False
    commands = getattr(context, "project_commands", None)
    return bool(commands is not None and
                getattr(commands, "origin", lambda _: "")(command) == "probed")


def run_contract_checks(context):
    integration = getattr(context, "contract_integration", None)
    if integration is None:
        return None
    runner = getattr(context, "_contract_runner", None)
    if runner is None:
        runner = integration.make_runner(context)
        context._contract_runner = runner
    return runner.evaluate()


def get_contract_evaluation(context):
    if getattr(context, "contract_integration", None) is None:
        return None
    before = tree_key(context)
    evaluation = run_contract_checks(context)
    context._contract_evaluation = evaluation
    context._contract_evaluation_key = before if tree_key(context) == before else None
    return evaluation


def contract_prevents_completion(context, evaluation):
    if context is None or getattr(context, "contract_integration", None) is None:
        return False
    if evaluation is None or evaluation.outcome != ContractOutcome.VERIFIED:
        return True
    return getattr(context, "_contract_evaluation_key", None) != tree_key(context)


def contract_note(evaluation):
    if evaluation is None:
        return ""
    lines = ["", "", "TASK CONTRACT — " + evaluation.outcome.value.upper()]
    for result in evaluation.results:
        requirement = "required" if result.required else "optional"
        lines.append(f"- {result.check_id} [{requirement}] — {result.status.value.upper()}"
                     f" | scope: {result.scope[:160]} | {result.detail[:160]}")
    if evaluation.outcome == ContractOutcome.VERIFIED:
        lines.append("All required checks passed within the declared scope; "
                     "this does not establish broader project correctness.")
    elif evaluation.outcome == ContractOutcome.BLOCKED_EXTERNAL:
        lines.append("All required checks passed; an optional check could not run. "
                     "Broader verification remains incomplete.")
    elif evaluation.outcome == ContractOutcome.FAILED:
        lines.append("One or more checks failed. The contract is not satisfied.")
    else:
        lines.append("Current required evidence is incomplete or stale.")
    return "\n".join(lines)


def contract_blocks_finalization(context):
    evaluation = getattr(context, "_contract_evaluation", None)
    if not contract_prevents_completion(context, evaluation):
        return ""
    return "\n\nCONTRACT NOT VERIFIED — completion/checkpoint verification is blocked."


def record_contract_verification(context, evaluation):
    """Record each check, without misclassifying arbitrary scope as FULL coverage."""
    from agent.integration.agent_runtime import AgentRuntime
    from evidence.verification import VerificationCategory, VerificationCoverage, VerificationEvidence
    from task.working_state import TerminalStatus, VerificationOutcome
    from state.tracing import new_action_id

    if context.working_state.terminal_status != TerminalStatus.RUNNING:
        return
    key = getattr(context, "_contract_evaluation_key", None)
    if key is None or key != tree_key(context):
        return
    if getattr(context, "_contract_recorded_evaluation", None) == (key, evaluation):
        return
    for result in evaluation.results:
        outcome = {CheckStatus.VERIFIED: VerificationOutcome.PASSED,
                   CheckStatus.FAILED: VerificationOutcome.FAILED}.get(
                       result.status, VerificationOutcome.NOT_RUN)
        AgentRuntime._record_verification(context, VerificationEvidence(
            "contract_" + uuid.uuid4().hex, VerificationCategory.UNKNOWN,
            VerificationCoverage.NONE, outcome != VerificationOutcome.NOT_RUN,
            outcome, key[0], action_id=new_action_id("contract_check"),
            summary=f"{result.check_id}: {result.status.value} | {result.scope[:160]}"))
        context.observer.notice("task_contract_check", {
            "check_id": result.check_id, "required": result.required,
            "status": result.status.value, "generation": key[0], "source_epoch": key[1]})
    context._contract_recorded_evaluation = (key, evaluation)
