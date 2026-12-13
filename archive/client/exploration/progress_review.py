"""Advisory semantic review cadence; activity counters are not progress scores."""
from dataclasses import dataclass

DEFAULT_INTERVAL = 32


@dataclass(frozen=True)
class Review:
    actions: int
    changes: int
    successful_checks: int
    failed_actions: int
    outside_focus: int

    def diagnostic(self, objective=""):
        return (f"Objective review after {self.actions} actions in this interval "
                f"({self.changes} observed mutations, {self.successful_checks} "
                f"successful current-generation checks, {self.failed_actions} failed "
                f"actions, {self.outside_focus} observed changes outside initial focus). "
                "These are activity indicators, not evidence of progress toward the goal. "
                + (f"Current operator objective (verbatim):\n{objective}\n" if objective else "")
                + "Reassess the current objective and any acceptance contract: "
                "which uncertainty has actually been resolved, by which observed result? "
                "Is the evidence sufficient to answer or finish now? If not, what remains, "
                "and how does the next action advance that objective? "
                "Which hypothesis remains, and what is the smallest discriminating "
                "experiment or necessary change? Separate unrelated failures from "
                "blockers that causally prevent this task. Reuse project rules, skills, "
                "retrieved evidence and prior verified knowledge before rediscovering "
                "the build system. Continue normally; no tool or permission has changed. "
                "Do not claim a check passed unless its result supports that claim.")


class ProgressReview:
    def __init__(self, interval=DEFAULT_INTERVAL):
        if type(interval) is not int or interval < 2:
            raise ValueError("invalid review interval")
        self.interval = interval
        self.total = 0
        self._reset()

    def _reset(self):
        self.actions = self.changes = self.checks = self.failures = self.outside = 0

    def observe(self, *, changed=False, verified=False, ok=True, outside=False):
        self.total += 1
        self.actions += 1
        self.changes += int(bool(changed))
        self.checks += int(bool(verified and ok))
        self.failures += int(not ok)
        self.outside += int(bool(outside))
        if self.actions < self.interval:
            return None
        review = Review(self.actions, self.changes, self.checks, self.failures, self.outside)
        self._reset()
        return review
