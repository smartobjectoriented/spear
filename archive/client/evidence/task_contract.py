"""Task-scoped verification contract over recorded tool evidence.

The contract is declared before execution: an immutable set of required and
optional check IDs, each with an explicit scope.  Evaluation consumes only
recorded observations -- an exit status plus the mutation generation at which
the observation was taken -- never a model claim that something passed.

Three failure modes this exists to prevent (the OC-02 lesson):

* A scoped success stays scoped.  A required check that passed under its own
  scope does not waive a broader relevant check that failed.
* Stale evidence never passes.  An observation taken before the last recorded
  mutation is not evidence about the current tree, and a stale blocker is a
  stale blocker: it neither passes nor keeps the contract "blocked".
* Missing is unverified, not passed.  A required check with no current
  observation leaves the contract unverified.

Optional checks that are externally blocked (for example a broad build that
cannot run because an unrelated dependency is missing) are reported
separately, so a blocked broader validation never masquerades as a waived
relevant failure.

The contract cannot be extended after declaration.  A check added later
would have no valid observations -- every observation recorded for it would
by definition predate the declaration of the check it answers -- so the
check set is frozen at construction.

This module is pure: it holds no runtime state and integrates with nothing
yet.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import StrEnum


class CheckStatus(StrEnum):
    """Evaluation result for a single contract check."""

    VERIFIED = "verified"
    UNVERIFIED = "unverified"
    STALE = "stale"
    FAILED = "failed"
    BLOCKED = "blocked"


class ContractOutcome(StrEnum):
    """Whole-contract result.

    ``BLOCKED_EXTERNAL`` is reserved for a contract whose only problem is a
    current externally blocked optional check; the required scope still
    passed.
    """

    VERIFIED = "verified"
    UNVERIFIED = "unverified"
    FAILED = "failed"
    BLOCKED_EXTERNAL = "blocked_external"


@dataclass(frozen=True)
class CheckSpec:
    """One declared check, fixed before execution begins."""

    check_id: str
    required: bool
    scope: str

    def __post_init__(self) -> None:
        if not self.check_id.strip():
            raise ValueError("check_id must be a non-empty string")
        if not self.scope.strip():
            raise ValueError("scope must be a non-empty string")


@dataclass(frozen=True)
class Observation:
    """A recorded outcome of a check at some mutation generation.

    ``exit_code`` is the actual exit status of the tool that ran the check,
    recorded as-is.  ``blocked_reason`` records that the check could not be
    attempted for a reason outside the task (a missing external dependency);
    it is never a pass and never a failure of the task itself.
    """

    check_id: str
    exit_code: int | None
    generation: int
    blocked_reason: str | None = None

    def __post_init__(self) -> None:
        # bool is a subclass of int, and a float, string or bool exit code
        # is a caller bug, not a recorded status; none may silently pass as
        # exit 0, 1, or anything else.
        if isinstance(self.exit_code, bool) or (
                self.exit_code is not None
                and not isinstance(self.exit_code, int)):
            raise TypeError(
                "exit_code must be a real int or None, not "
                f"{type(self.exit_code).__name__}")
        if isinstance(self.generation, bool) or not isinstance(
                self.generation, int):
            raise TypeError(
                "generation must be a real int, not "
                f"{type(self.generation).__name__}")
        if self.generation < 0:
            raise ValueError("generation must be non-negative")


@dataclass(frozen=True)
class CheckResult:
    check_id: str
    required: bool
    scope: str
    status: CheckStatus
    detail: str
    observation: Observation | None


@dataclass(frozen=True)
class ContractEvaluation:
    outcome: ContractOutcome
    results: tuple[CheckResult, ...]

    @property
    def failed(self) -> tuple[CheckResult, ...]:
        return tuple(r for r in self.results if r.status == CheckStatus.FAILED)

    @property
    def stale(self) -> tuple[CheckResult, ...]:
        return tuple(r for r in self.results if r.status == CheckStatus.STALE)

    @property
    def unverified(self) -> tuple[CheckResult, ...]:
        return tuple(r for r in self.results if r.status == CheckStatus.UNVERIFIED)

    @property
    def blocked_optional(self) -> tuple[CheckResult, ...]:
        return tuple(r for r in self.results
                     if r.status == CheckStatus.BLOCKED and not r.required)

    @property
    def verified(self) -> tuple[CheckResult, ...]:
        return tuple(r for r in self.results if r.status == CheckStatus.VERIFIED)


@dataclass(frozen=True)
class TaskContract:
    """An immutable declared contract: required and optional check IDs.

    The check set is fixed at construction and cannot be extended later;
    tree edits move the mutation generation forward and invalidate
    observations, they do not change the contract.  A contract must declare
    at least one required check: a contract whose everything is optional can
    never be failed by missing evidence, which is exactly the hole this
    module exists to close.
    """

    contract_id: str
    checks: tuple[CheckSpec, ...]

    def __post_init__(self) -> None:
        if not self.contract_id.strip():
            raise ValueError("contract_id must be a non-empty string")
        # Normalize any iterable to a tuple so a caller's later mutation of
        # the sequence they passed cannot change a frozen contract.
        checks = tuple(self.checks)
        object.__setattr__(self, "checks", checks)
        seen: set[str] = set()
        for spec in checks:
            if spec.check_id in seen:
                raise ValueError(f"duplicate check id: {spec.check_id!r}")
            seen.add(spec.check_id)
        if not checks:
            raise ValueError("a contract must declare at least one check")
        if not any(spec.required for spec in checks):
            raise ValueError(
                "a contract must declare at least one required check")

    @property
    def required_checks(self) -> tuple[CheckSpec, ...]:
        return tuple(c for c in self.checks if c.required)

    @property
    def optional_checks(self) -> tuple[CheckSpec, ...]:
        return tuple(c for c in self.checks if not c.required)

    def spec_for(self, check_id: str) -> CheckSpec:
        for spec in self.checks:
            if spec.check_id == check_id:
                return spec
        raise KeyError(check_id)

    def evaluate(self,
                 observations: tuple[Observation, ...],
                 current_generation: int) -> ContractEvaluation:
        """Reduce recorded observations to per-check results.

        Only the latest observation per check id counts.  An observation
        whose generation is older than ``current_generation`` is stale: the
        tree moved after the evidence was taken, so it can neither pass nor
        fail the current state -- including a blocked observation, which is
        stale evidence about a blocker and not a current one.  An observation
        with a ``blocked_reason`` is recorded as blocked, never as verified.
        """

        if (isinstance(current_generation, bool)
                or not isinstance(current_generation, int)
                or current_generation < 0):
            raise ValueError(
                "current_generation must be a non-negative real int, got "
                f"{current_generation!r}")
        latest: dict[str, Observation] = {}
        for obs in observations:
            if obs.generation > current_generation:
                raise ValueError(
                    f"observation for {obs.check_id!r} is from the future: "
                    f"generation {obs.generation} > current "
                    f"{current_generation}")
            current = latest.get(obs.check_id)
            if current is None or obs.generation >= current.generation:
                latest[obs.check_id] = obs

        results: list[CheckResult] = []
        for spec in self.checks:
            obs = latest.get(spec.check_id)
            if obs is None:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.UNVERIFIED,
                    detail="no recorded observation",
                    observation=None,
                ))
                continue
            # Staleness is judged before anything else: evidence older than
            # the current tree says nothing about the current tree, not even
            # that the check was blocked.
            if obs.generation < current_generation:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.STALE,
                    detail=(f"observation at generation {obs.generation}, "
                            f"tree at generation {current_generation}"),
                    observation=obs,
                ))
                continue
            if obs.blocked_reason:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.BLOCKED,
                    detail=obs.blocked_reason,
                    observation=obs,
                ))
                continue
            if obs.exit_code is None:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.UNVERIFIED,
                    detail="observation recorded no exit status",
                    observation=obs,
                ))
                continue
            if obs.exit_code == 0:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.VERIFIED,
                    detail=f"exit {obs.exit_code} at generation {obs.generation}",
                    observation=obs,
                ))
            else:
                results.append(CheckResult(
                    check_id=spec.check_id,
                    required=spec.required,
                    scope=spec.scope,
                    status=CheckStatus.FAILED,
                    detail=f"exit {obs.exit_code} at generation {obs.generation}",
                    observation=obs,
                ))

        return ContractEvaluation(outcome=self._decide(results),
                                  results=tuple(results))

    @staticmethod
    def _decide(results: tuple[CheckResult, ...]) -> ContractOutcome:
        # An optional check that actually ran and failed is real evidence of
        # failure, not a waiver: the contract is not verified.
        if any(r.status == CheckStatus.FAILED for r in results):
            return ContractOutcome.FAILED
        if any(r.status == CheckStatus.STALE for r in results if r.required):
            return ContractOutcome.UNVERIFIED
        # A required check that could not be attempted is unverified: a
        # blocker is not a pass, and it is not a failure of the task either.
        if any(r.status == CheckStatus.BLOCKED for r in results if r.required):
            return ContractOutcome.UNVERIFIED
        if any(r.status == CheckStatus.UNVERIFIED for r in results if r.required):
            return ContractOutcome.UNVERIFIED
        # A stale optional check is missing current evidence: it can neither
        # pass nor keep the contract from being verified, but it is not
        # "verified" either, so the whole contract is held at unverified.
        if any(r.status == CheckStatus.STALE for r in results):
            return ContractOutcome.UNVERIFIED
        blocked_optional = any(r.status == CheckStatus.BLOCKED
                               for r in results if not r.required)
        if blocked_optional:
            return ContractOutcome.BLOCKED_EXTERNAL
        return ContractOutcome.VERIFIED
