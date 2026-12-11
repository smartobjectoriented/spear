"""H8: supervised strategy comparisons on independently specified probes.

No strategy is an authorization or a completion verdict. The operator's
oracle is not included in the model prompt. Comparisons use only observed
tool results, and only compare runs of the same case and oracle.
"""
from dataclasses import dataclass
from collections import defaultdict
import hashlib
import json
import os
import re
import shlex
from statistics import median

from learning.causal_review import possibly_masked

LABEL = re.compile(r"[a-zA-Z0-9_-]{1,64}")
HEX = re.compile(r"[0-9a-f]{64}")
MODES = ("baseline", "adaptive")
STRATEGIES = ("focused", "exploratory", "masked_first", "no_probe")
RECOMMENDATIONS = ("none", "focused", "exploratory")
INSPECTIONS = ("read_file", "search_files")


@dataclass(frozen=True)
class ExperimentSpec:
    root: str
    case: str
    family: str
    mode: str
    commands: tuple[str, ...]
    expected_exit: int
    marker: str

    @property
    def oracle(self):
        body = json.dumps([sorted(self.commands), self.expected_exit, self.marker],
                          ensure_ascii=True, separators=(",", ":"))
        return hashlib.sha256(body.encode()).hexdigest()


def parse_spec(payload, root):
    def unique(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError("duplicate experiment field")
            obj[k] = v
        return obj
    if len(payload) > 8192:
        raise ValueError("experiment too large")
    obj = json.loads(payload, object_pairs_hook=unique)
    fields = {"case", "family", "mode", "commands", "expected_exit", "marker"}
    if not isinstance(obj, dict) or set(obj) != fields:
        raise ValueError("expected case, family, mode, commands, expected_exit, marker")
    if not all(isinstance(obj[k], str) and LABEL.fullmatch(obj[k])
               for k in ("case", "family")) or obj["mode"] not in MODES:
        raise ValueError("invalid experiment labels or mode")
    commands = obj["commands"]
    if (not isinstance(commands, list) or not 1 <= len(commands) <= 8
            or not all(isinstance(c, str) and 1 <= len(c) <= 1024
                       and c == c.strip() and "\n" not in c and "\r" not in c
                       for c in commands)
            or len(set(commands)) != len(commands)):
        raise ValueError("invalid exact command alternatives")
    code, marker = obj["expected_exit"], obj["marker"]
    if type(code) is not int or not 0 <= code <= 255 or not isinstance(marker, str) or not 1 <= len(marker) <= 512:
        raise ValueError("invalid exit or output marker")
    return ExperimentSpec(os.path.realpath(root), obj["case"], obj["family"],
                          obj["mode"], tuple(commands), code, marker)


class FocusedCoach:
    """Live steering independent of the hidden oracle; no action is blocked."""
    def __init__(self):
        self.actions = 0
        self.probe_seen = False
        self.next_review = 3

    @staticmethod
    def _looks_like_check(item):
        if (item.name != "terminal" or item.refused or item.timed_out
                or (item.metadata or {}).get("causal_executed") is not True
                or type(item.exit_code) is not int or possibly_masked(item)):
            return False
        try:
            words = shlex.split(item.command or "")
        except ValueError:
            return False
        if words and words[0] == "cd" and "&&" in words:
            words = words[words.index("&&") + 1:]
        if not words:
            return False
        cmd = os.path.basename(words[0])
        return (words[0].startswith("./") or cmd in ("make", "ninja", "ctest", "pytest")
                or cmd in ("sh", "bash") and len(words) > 1 and words[1].endswith(".sh")
                or cmd in ("python", "python3") and len(words) > 2
                and words[1] == "-m" and words[2] in ("pytest", "unittest")
                or cmd == "cmake" and "--build" in words)

    def observe(self, item):
        self.actions += 1
        if self._looks_like_check(item):
            if not self.probe_seen:
                self.probe_seen = True
                return ("H8 strategy review: a build or test-like probe completed. "
                        "Check whether its actual result answers the objective. "
                        "If it does, report it rather than repeating the experiment; "
                        "if not, explain the remaining uncertainty and choose the next probe.")
            return None
        if not self.probe_seen and self.actions >= self.next_review:
            self.next_review *= 2
            return ("H8 strategy review: the learned focused strategy favors the named "
                    "or existing relevant check before broad investigation. If you have "
                    "located the check, run it directly now, using the repository root "
                    "as explicit workdir when appropriate. Preserve the actual exit "
                    "status. If it cannot run, identify the precise blocker. Further "
                    "exploration remains available when justified by the objective.")
        return None


class Trial:
    def __init__(self, spec, recommendation="none"):
        self.spec = spec
        self.recommendation = recommendation
        self.coach = FocusedCoach() if recommendation == "focused" else None
        self.actions = 0
        self.prior_inspections = 0
        self.prior_other = False
        self.prior_masked = False
        self.strategy = "no_probe"
        self.hit_action = None
        self.mutated = False

    def observe(self, item, *, changed, generation_before, generation_after):
        self.actions += 1
        self.mutated |= bool(changed or generation_before != generation_after)
        terminal = item.name == "terminal"
        masked = terminal and possibly_masked(item)
        meta = item.metadata or {}
        candidate = (terminal and item.command in self.spec.commands
                     and meta.get("causal_at_root") is True)
        if candidate:
            if self.strategy == "no_probe":
                self.strategy = ("masked_first" if self.prior_masked else
                    "focused" if not self.prior_other and self.prior_inspections <= 2
                    else "exploratory")
            if (self.hit_action is None and not item.refused and not item.timed_out
                    and not masked and meta.get("causal_executed") is True
                    and type(item.exit_code) is int and item.exit_code == self.spec.expected_exit):
                try:
                    result = json.loads(item.result)
                    output = result.get("output", "")
                    if (type(result.get("exit_code")) is int
                            and result["exit_code"] == item.exit_code
                            and result.get("error") is None
                            and isinstance(output, str) and self.spec.marker in output):
                        self.hit_action = self.actions
                except (ValueError, AttributeError):
                    pass
        elif item.name in INSPECTIONS and not item.refused:
            self.prior_inspections += 1
        else:
            self.prior_other = True
        self.prior_masked |= bool(masked)

    def finish(self, *, status, reason):
        return {"case": self.spec.case, "family": self.spec.family,
                "oracle": self.spec.oracle, "mode": self.spec.mode,
                "recommendation": self.recommendation, "strategy": self.strategy,
                "hit_action": self.hit_action, "policy_version": 2,
                "passed": bool(self.hit_action is not None and not self.mutated
                               and status == reason == "completed")}


def valid_trial(t, episode):
    fields = {"case", "family", "oracle", "mode", "recommendation", "strategy",
              "hit_action", "passed"}
    if not isinstance(t, dict) or set(t) not in (fields, fields | {"policy_version"}):
        return False
    if type(t.get("policy_version", 1)) is not int or t.get("policy_version", 1) not in (1, 2):
        return False
    if (not all(isinstance(t[k], str) and LABEL.fullmatch(t[k]) for k in ("case", "family"))
            or not isinstance(t["oracle"], str) or not HEX.fullmatch(t["oracle"])
            or t["mode"] not in MODES or t["recommendation"] not in RECOMMENDATIONS
            or t["strategy"] not in STRATEGIES or type(t["passed"]) is not bool
            or t["mode"] == "baseline" and t["recommendation"] != "none"):
        return False
    hit = t["hit_action"]
    if hit is not None and (type(hit) is not int or not 1 <= hit <= episode["counts"]["actions"]
                            or t["strategy"] == "no_probe"):
        return False
    return not t["passed"] or (hit is not None and episode["task_status"] == episode["reason"] == "completed"
                               and episode["counts"]["mutations"] == 0)


def comparisons(episodes, family, exclude_case=None):
    """Within-case comparisons only; never compare cost across unlike cases.

    Each strategy needs at least one oracle-passing run. Failures are included
    in pass rates. A single pair is pilot evidence, not statistical proof.
    """
    groups = defaultdict(lambda: defaultdict(list))
    latest_oracle = {}
    for e in episodes:
        t = e.get("strategy_trial")
        if (t is None or not valid_trial(t, e) or t["family"] != family
                or t["case"] == exclude_case):
            continue
        # EpisodeStore.recent is newest-first. A revised protocol is not a
        # second independent vote from the same case.
        oracle = latest_oracle.setdefault(t["case"], t["oracle"])
        if t["oracle"] != oracle or t["strategy"] == "no_probe":
            continue
        groups[(t["case"], t["oracle"])][t["strategy"]].append(e)
    result = []
    for (case, oracle), strategies in sorted(groups.items()):
        stats = {}
        for name, runs in strategies.items():
            passed = [e for e in runs if e["strategy_trial"]["passed"]]
            if passed:
                stats[name] = (len(passed), len(runs),
                               median(e["counts"]["actions"] for e in passed))
        if len(stats) < 2:
            continue
        rank = lambda name: (stats[name][0] / stats[name][1], -stats[name][2])
        ordered = sorted(stats, key=rank, reverse=True)
        if rank(ordered[0]) == rank(ordered[1]):
            continue
        winner = ordered[0]
        if winner not in ("focused", "exploratory"):
            continue
        result.append((case, winner, stats))
    return result


def recommendation(episodes, spec):
    if spec.mode != "adaptive":
        return "none", ""
    evidence = comparisons(episodes, spec.family, exclude_case=spec.case)
    votes = {name: sum(w == name for _, w, _ in evidence)
             for name in ("focused", "exploratory")}
    if votes["focused"] == votes["exploratory"]:
        return "none", ""
    winner = max(votes, key=votes.get)
    supporting = [(case, stats) for case, w, stats in evidence if w == winner]
    lines = []
    for case, stats in supporting[:4]:
        detail = "; ".join(f"{name}: {p}/{n} oracle passes, median {cost:g} actions on passes"
                           for name, (p, n, cost) in sorted(stats.items()))
        lines.append(f"- {case}: {detail}.")
    guidance = {
        "focused": ("Prefer a focused experiment. When the objective already names a build "
                    "or test target, invoke that target directly after at most one or two "
                    "relevant inspections if needed. Use the intended working directory "
                    "explicitly instead of changing the persistent shell directory. "
                    "Preserve the actual exit status, without trailing echo or output pipes. "
                    "If the result answers the objective, report it; otherwise investigate "
                    "the specific blocker. This is advice, not a limit on exploration."),
        "exploratory": ("Prefer inspecting the relevant project setup and dependencies "
                        "before choosing the check. Keep exploration tied to the objective "
                        "and preserve the real exit status of the final experiment."),
    }[winner]
    note = ("H8 learned strategy (pilot observations on other tasks, advisory only):\n"
            + "\n".join(lines) + "\n" + guidance
            + "\nThis is a transferable hypothesis, not a current verification or permission. "
              "Use a different strategy when the current evidence warrants it.")
    return winner, note


def report(episodes):
    lines = ["H8 observed trials (oracle pass is not a general task verdict):"]
    for e in episodes:
        t = e.get("strategy_trial")
        if t is None or not valid_trial(t, e):
            continue
        lines.append(f"{t['case']} {t['mode']} {t['strategy']} "
                     f"oracle={'PASS' if t['passed'] else 'NOT ESTABLISHED'} "
                     f"hit={t['hit_action']} actions={e['counts']['actions']} "
                     f"model_calls={e['counts']['model_calls']} "
                     f"advice={t['recommendation']} policy=v{t.get('policy_version', 1)}")
    return "\n".join(lines[:33]) if len(lines) > 1 else "(no H8 trials)"
