"""H6: bounded, advisory comparisons of observed command exit results.

A comparison is not a causal verdict. A mutation generation records observed
effects, not the complete filesystem or environment. Never change verification.
"""
from collections import OrderedDict
from dataclasses import dataclass
import os
import json
import shlex

GUIDANCE = (
    "For a nontrivial failure, reason experimentally: establish the baseline and "
    "the relevant acceptance check; distinguish a tool refusal or execution "
    "environment failure from a compiler or test result. A refused command "
    "did not test the source. Use the exact diagnostic and a direct, supported "
    "build invocation before exploring unrelated files. Identify competing causal hypotheses and "
    "predict what would distinguish them. Prefer the smallest informative probe "
    "and vary one factor when feasible. Reuse project rules, skills, retrieval "
    "and verified knowledge before guessing build commands. Preserve the actual "
    "check exit status: avoid a trailing echo or a pipeline that hides failure. Rerun the same "
    "relevant check after a change; distinguish observations from inferences, "
    "consider confounders (environment, generated artifacts, concurrent changes), "
    "and state what remains uncertain. Do not mistake an exit code for proof of "
    "the intended behavior. For straightforward tasks, work normally."
)


def enabled():
    return os.environ.get("SPEAR_CAUSAL_REVIEW", "1") != "0"


def possibly_masked(item):
    """Recognize known ambiguous zero statuses, not a full shell parser."""
    if item.exit_code != 0:
        return False
    try:
        hint = json.loads(item.result).get("hint", "")
    except (ValueError, AttributeError):
        hint = ""
    if isinstance(hint, str) and hint.startswith("exit_code 0 here"):
        return True
    # A trailing status print can make the outer command succeed even when
    # the experiment failed. Treat it conservatively as inconclusive.
    try:
        lexer = shlex.shlex(item.command or "", posix=True, punctuation_chars=";&|")
        lexer.whitespace_split = True
        tokens = list(lexer)
    except ValueError:
        return False
    separators = [i for i, token in enumerate(tokens) if token in (";", "||")]
    return bool(separators and separators[-1] + 1 < len(tokens)
                and tokens[separators[-1] + 1] in ("echo", "printf", "true"))


@dataclass(frozen=True)
class Observation:
    call_id: str
    exit_code: int | None
    before: int
    after: int
    environment: str | None


@dataclass(frozen=True)
class Comparison:
    kind: str
    current: Observation
    previous: Observation | None = None

    @property
    def environment(self):
        p = self.previous
        if p is None or not p.environment or not self.current.environment:
            return "unknown"
        return "same_snapshot" if p.environment == self.current.environment else "changed_snapshot"

    def metadata(self):
        c, p = self.current, self.previous
        return {"comparison": self.kind, "call_id": c.call_id,
                "exit_code": c.exit_code, "generation_before": c.before,
                "generation_after": c.after,
                "previous_call_id": p.call_id if p else None,
                "previous_exit_code": p.exit_code if p else None,
                "previous_generation_before": p.before if p else None,
                "previous_generation_after": p.after if p else None,
                "environment": self.environment}

    def diagnostic(self):
        c, p = self.current, self.previous
        if self.kind == "not_executed":
            return ("Causal review: the terminal did not establish a completed "
                    "experiment. This is not evidence of a source defect. "
                    "Inspect the exact refusal or execution diagnostic; if the "
                    "check matters, choose a direct supported invocation and "
                    "preserve its status. Do not change production code merely "
                    "to work around an unexecuted check.")
        if self.kind == "inconclusive_status":
            return ("Causal review: shell exit 0 may belong to a trailing print, "
                    "fallback or output filter rather than the intended check. "
                    "Do not use it as a successful experimental observation. "
                    "If relevant, rerun the check directly or preserve its exit "
                    "status explicitly; inspect the actual diagnostic.")
        if p is None:
            return (f"Causal review: observed command exit {c.exit_code}. If this failure "
                    "matters to the objective, identify the first relevant failing stage, "
                    "check existing project knowledge, and choose a probe whose possible "
                    "outcomes distinguish competing causes before changing code. "
                    "An expected negative probe or unrelated failure need not be repaired.")
        prefix = (f"Causal review: the same command, requested starting directory and "
                  f"timeout produced exit {p.exit_code} then {c.exit_code} "
                  f"(observed generations {p.before}→{p.after}, {c.before}→{c.after}; "
                  f"carried shell environment: {self.environment}). ")
        if self.kind == "repeated_failure":
            return prefix + ("No intervening generation change was recorded. This does "
                             "not establish identical errors or unchanged environment. "
                             "Compare the actual diagnostics; if still unresolved, choose "
                             "a discriminating probe or revise the hypothesis instead of "
                             "repeating the same experiment without a reason.")
        return prefix + ("This is an observed exit-status transition, not proof of a "
                         "cause or of verification. Identify the intended intervention "
                         "and check actual outputs against the predicted result. "
                         "Unobserved changes, build caches, dependencies and external "
                         "state may confound the comparison. Use a control or a safe "
                         "independent check if needed; do not undo unrelated work.")


class CausalReview:
    def __init__(self, capacity=64, max_initial=2, max_repeated=3, max_transitions=8):
        self.capacity = max(1, capacity)
        self.limits = {"initial_failure": max_initial, "repeated_failure": max_repeated,
                       "transition": max_transitions, "inconclusive_status": 2,
                       "not_executed": 2}
        self.counts = dict.fromkeys(self.limits, 0)
        self._seen = OrderedDict()

    def observe(self, item, before, after):
        # Only a completed shell result with a known identity qualifies.
        # A refused, cancelled, timed-out or failed-to-start command is not
        # an experiment result. Nonzero exit is a valid negative observation.
        meta = item.metadata or {}
        code = item.exit_code
        key = meta.get("causal_command_key")
        if item.name != "terminal":
            return None
        if item.refused or item.timed_out or not meta.get("causal_executed"):
            kind = "not_executed"
            if self.counts[kind] >= self.limits[kind]:
                return None
            self.counts[kind] += 1
            return Comparison(kind, Observation(item.call_id, None, before, after, None))
        if not key or type(code) is not int or code < 0:
            return None
        current = Observation(item.call_id, code, before, after,
                              meta.get("causal_env_key"))
        if possibly_masked(item):
            kind = "inconclusive_status"
            if self.counts[kind] >= self.limits[kind]:
                return None
            self.counts[kind] += 1
            return Comparison(kind, current)
        previous, last_repeat = self._seen.pop(key, (None, None))
        kind = None
        if previous is None and code != 0:
            kind = "initial_failure"
        elif previous is not None:
            if (previous.exit_code == 0) != (code == 0):
                kind = "transition"
                last_repeat = None
            elif (code != 0 and previous.after == before
                  and previous.before == previous.after == before == after):
                marker = (before, previous.exit_code, code, current.environment)
                if marker != last_repeat:
                    kind = "repeated_failure"
                    last_repeat = marker
        self._seen[key] = (current, last_repeat)
        while len(self._seen) > self.capacity:
            self._seen.popitem(last=False)
        if kind is None or self.counts[kind] >= self.limits[kind]:
            return None
        self.counts[kind] += 1
        return Comparison(kind, current, previous)
