"""Runs an operator-declared task contract against recorded tree state.

This is the execution side of ``evidence.task_contract``: it binds each
declared check to an exact command, runs those commands through a supplied
check runner, and records typed outcomes -- the actual exit status of the
command, or a typed blocked reason when the check could not be attempted.

What it deliberately does not do:

* It never parses command output.  A result is either a real exit code
  carried by the runner, or a block; there is no reading of stdout and no
  substituted default exit code.
* It takes no input from the model.  The commands are exactly the ones bound
  at declaration time, and the check set cannot change afterwards.
* It does not override any generic build or verification policy; it runs its
  own declared commands and nothing else.

Evidence hygiene, matching the evaluator's rules:

* The tree key -- (mutation generation, source epoch) -- is captured BEFORE
  each command runs and compared again after it returns.  A command that
  moves the tree (either component) means the run's observations describe a
  mixed, never-currently-existing tree state: they are discarded, nothing is
  cached, and the whole run is reported unverified.  No combination of
  checks -- including all-passing -- may come out verified over a tree that
  moved mid-run.
* When the tree moves between two checks, the remaining commands are not
  run: there is no point recording evidence about a tree that no longer
  exists, and running on would only manufacture mixed observations.
* Outcomes are cached by the exact key they were observed under.  Only a
  complete run whose key held stable across every command is cached, and
  the cache is bounded to that one latest stable key: a tree that oscillates
  between two states is re-checked every time, never served from the other
  state's stale entry.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import StrEnum
from types import MappingProxyType
from typing import Callable, Mapping

from evidence.task_contract import (
    CheckSpec,
    ContractEvaluation,
    Observation,
    TaskContract,
)


class CheckRunStatus(StrEnum):
    COMPLETED = "completed"
    BLOCKED = "blocked"


def _validate_generation(value: object, what: str) -> int:
    # bool is a subclass of int, and a bool generation is a caller bug, not
    # a recorded mutation count; float and str generations are likewise
    # rejected rather than coerced.
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"{what} must be a real int, got {type(value).__name__}")
    if value < 0:
        raise ValueError(f"{what} must be non-negative")
    return value


@dataclass(frozen=True)
class CheckRun:
    """The typed outcome of executing one declared command.

    ``exit_code`` is the actual exit status of the command, recorded as-is
    and carried by the runner -- this module never derives it from output.
    ``blocked_reason`` says the check could not be attempted at all; it is
    never accompanied by an exit code and never a pass.
    """

    status: CheckRunStatus
    exit_code: int | None = None
    blocked_reason: str | None = None

    def __post_init__(self) -> None:
        if not isinstance(self.status, CheckRunStatus):
            raise TypeError(
                "status must be a CheckRunStatus, got "
                f"{type(self.status).__name__}")
        if isinstance(self.exit_code, bool) or (
                self.exit_code is not None
                and not isinstance(self.exit_code, int)):
            raise TypeError(
                "exit_code must be a real int or None, not "
                f"{type(self.exit_code).__name__}")
        if self.blocked_reason is not None and not isinstance(
                self.blocked_reason, str):
            raise TypeError("blocked_reason must be a str or None")
        if self.status is CheckRunStatus.COMPLETED:
            if self.exit_code is None:
                raise ValueError("a completed check run must carry an exit code")
            if self.blocked_reason is not None:
                raise ValueError("a completed check run must not be blocked")
        else:
            if self.exit_code is not None:
                raise ValueError("a blocked check run must not carry an exit code")
            if not (self.blocked_reason and self.blocked_reason.strip()):
                raise ValueError("a blocked check run must say why it was blocked")


@dataclass(frozen=True)
class DeclaredCheck:
    """One check as declared: the contract spec plus its exact command.

    The command is bound at declaration time and is the only command that
    will ever run for this check id.
    """

    spec: CheckSpec
    command: str

    def __post_init__(self) -> None:
        if not self.command.strip():
            raise ValueError("a declared check must bind a non-empty command")


@dataclass(frozen=True)
class TaskContractDeclaration:
    """The trusted declaration: contract id plus check-to-command bindings.

    Frozen and validated at construction: unique check ids, non-empty
    commands, and at least one required check (the evaluator's contract
    requires it, and a runner over an all-optional contract would produce
    evidence that can never fail anything).
    """

    contract_id: str
    checks: tuple[DeclaredCheck, ...]

    def __post_init__(self) -> None:
        checks = tuple(self.checks)
        object.__setattr__(self, "checks", checks)
        seen: set[str] = set()
        for declared in checks:
            if declared.spec.check_id in seen:
                raise ValueError(
                    f"duplicate check id: {declared.spec.check_id!r}")
            seen.add(declared.spec.check_id)
        if not checks:
            raise ValueError("a declaration must bind at least one check")
        if not any(d.spec.required for d in checks):
            raise ValueError(
                "a declaration must include at least one required check")

    def to_contract(self) -> TaskContract:
        """The pure contract this declaration executes (same ids, scopes,
        required flags)."""
        return TaskContract(
            contract_id=self.contract_id,
            checks=tuple(d.spec for d in self.checks),
        )

    def commands(self) -> tuple[tuple[str, str], ...]:
        return tuple((d.spec.check_id, d.command) for d in self.checks)


# A check runner executes one bound command and returns a typed CheckRun:
# the actual exit status, or a typed blocked reason.  It is expected to
# confine the command itself; this module only passes the declared command
# through and records what comes back.
CheckRunner = Callable[[str], CheckRun]

# The tree key: the mutation generation and the source epoch, exactly as
# the runtime stamps them.  Both components count; a change to either moves
# the key.
TreeKey = tuple[int, object]


class ContractRunner:
    """Executes a declared contract and records generation-stamped evidence.

    ``generation`` and ``source_epoch`` are zero-argument sources of the
    current tree identity (the mutation generation and whatever epoch the
    runtime stamps on source changes).  ``runner`` is the confined check
    executor; ``None`` means no runner is available, which blocks every
    check -- it never passes and never fails one.
    """

    def __init__(self,
                 declaration: TaskContractDeclaration,
                 runner: CheckRunner | None,
                 generation: Callable[[], int],
                 source_epoch: Callable[[], object] | None = None) -> None:
        self._declaration = declaration
        self._runner = runner
        self._generation = generation
        self._source_epoch = source_epoch or (lambda: 0)
        # Bounded to the latest stable key: a run is cached only if the key
        # held across every command, and storing a new stable key evicts the
        # old one so the cache can never serve evidence from a superseded
        # tree state.
        self._cache_key: TreeKey | None = None
        self._cache: Mapping[str, Observation] = MappingProxyType({})

    @property
    def declaration(self) -> TaskContractDeclaration:
        return self._declaration

    def _current_key(self) -> TreeKey:
        generation = _validate_generation(self._generation(), "generation")
        epoch = self._source_epoch()
        return (generation, epoch)

    def run(self) -> tuple[Observation, ...]:
        """Produce observations for every declared check at the current
        tree state.

        The key is captured before each command and re-checked after it;
        if either component moved, the run is abandoned as mixed: the
        collected observations describe a tree that no longer exists, they
        are discarded, nothing is cached, and every check comes back
        blocked at the current generation -- unverified, never passed.
        """
        observations, mixed = self._collect()
        return self._mixed_observations() if mixed else observations

    def _collect(self) -> tuple[tuple[Observation, ...], bool]:
        key = self._current_key()
        if self._cache_key == key:
            return tuple(self._cache.values()), False

        # Seeing a different key invalidates the old cache even if this
        # next run is interrupted or mixed.
        self._cache_key = None
        self._cache = MappingProxyType({})
        observations: dict[str, Observation] = {}
        for declared in self._declaration.checks:
            # Capture before each command: the observation must be stamped
            # with the tree state the command actually faced, so an edit
            # during the run cannot make the evidence look newer than the
            # tree it tested.
            before = key
            result = self._run_check(declared, before[0])
            after = self._current_key()
            if after != before:
                # The tree moved (generation or epoch) while a command was
                # in flight.  The observations collected so far are mixed
                # across tree states and are not evidence about any tree
                # that exists now; discard them, do not run the remaining
                # checks against a moving target, and cache nothing.
                return (), True
            observations[declared.spec.check_id] = result

        # The key held across every command: this is evidence about one
        # coherent tree state, and it replaces the single cached entry.
        self._cache_key = key
        self._cache = MappingProxyType(dict(observations))
        return tuple(observations.values()), False

    def _mixed_observations(self) -> tuple[Observation, ...]:
        generation = _validate_generation(self._generation(), "generation")
        return tuple(
            Observation(check_id=declared.spec.check_id,
                        exit_code=None,
                        generation=generation,
                        blocked_reason=(
                            "the tree changed while the contract checks ran"))
            for declared in self._declaration.checks)

    def _run_check(self, declared: DeclaredCheck,
                   before_generation: int) -> Observation:
        if self._runner is None:
            return Observation(
                check_id=declared.spec.check_id,
                exit_code=None,
                generation=before_generation,
                blocked_reason="no check runner is available",
            )
        try:
            result = self._runner(declared.command)
        except Exception as exc:  # noqa: BLE001 -- a raised runner means the
            # check could not be attempted; that is a block, and inventing
            # an exit code from an exception would be fabricated evidence.
            return Observation(
                check_id=declared.spec.check_id,
                exit_code=None,
                generation=before_generation,
                blocked_reason=f"check runner raised {type(exc).__name__}",
            )
        if not isinstance(result, CheckRun):
            raise TypeError(
                f"check runner for {declared.spec.check_id!r} must return "
                f"CheckRun, got {type(result).__name__}")
        return Observation(
            check_id=declared.spec.check_id,
            exit_code=result.exit_code,
            generation=before_generation,
            blocked_reason=result.blocked_reason,
        )

    def evaluate(self) -> ContractEvaluation:
        """Run (or reuse) the checks and reduce them with the pure
        evaluator against the current generation.

        A run that moved the tree comes back as current-generation blocked
        observations, so the contract is unverified and no stale cache
        entry is created.
        """
        observations, mixed = self._collect()
        generation = _validate_generation(self._generation(), "generation")
        if mixed:
            observations = self._mixed_observations()
        return self._declaration.to_contract().evaluate(
            observations, current_generation=generation)