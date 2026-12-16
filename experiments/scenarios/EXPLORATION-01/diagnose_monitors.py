#!/usr/bin/env python3
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
"""Deterministic counterexamples against the actual current monitor classes.

Run from the SPEAR checkout with client/bin/python. No model calls, project
writes, or regression suite. Only this scenario's result JSON is generated.
"""
from pathlib import Path
import sys
import json

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "client"))
from harness.exploration_monitor import ExplorationMonitor
from runtime.progress_monitor import ProgressMonitor
from runtime.progress_review import ProgressReview


def simulate(name, rows, implementation=True, interval=32):
    e = ExplorationMonitor(implementation_task=implementation)
    p = ProgressMonitor(stall_threshold=8)
    r = ProgressReview(interval)
    out = {"name": name, "actions": len(rows), "exploration_advisories": [],
           "stall_advisories": [], "periodic_reviews": [], "max_streak": 0}
    for i, (result, ok, changed, verified) in enumerate(rows, 1):
        args = {"command": "cat probe-" + str(i)}
        a = e.observe("terminal", args, result, ok=ok, mutation=changed,
                      verification=verified)
        b = p.observe_core_result("terminal", args, result, ok=ok,
                                  mutation=changed, verification=verified)
        c = r.observe(changed=changed, verified=verified, ok=ok)
        if a:
            out["exploration_advisories"].append(i)
        if b.stalled and b.consecutive_without_progress == 7:
            out["stall_advisories"].append(i)
        if c:
            out["periodic_reviews"].append(i)
        out["max_streak"] = max(out["max_streak"], b.consecutive_without_progress)
    out["exploration_final"] = e.to_dict()
    return out


def main():
    unique = [(f"unrelated-{i}", True, False, False) for i in range(120)]
    cases = [
        simulate("unique irrelevant results", unique),
        simulate("constant result across different commands",
                 [("same", True, False, False)] * 120),
        simulate("six repeats then novel",
                 [(f"new-{i//7}", True, False, False) for i in range(119)]),
        simulate("unrelated mutation every 23 actions",
                 [(f"unrelated-{i}", True, (i+1)%23==0, False) for i in range(120)]),
        simulate("read-only research with unique irrelevant results",
                 unique, implementation=False),
        simulate("continuous failure", [("failed", False, False, False)] * 120),
        simulate("unique irrelevant results, self review interval", unique, interval=12),
    ]
    assert cases[0]["exploration_advisories"] == [24, 48, 96]
    assert not cases[0]["stall_advisories"]
    assert cases[1]["stall_advisories"] == [8]
    assert cases[2]["max_streak"] == 6 and not cases[2]["stall_advisories"]
    assert not cases[3]["exploration_advisories"]
    assert not cases[4]["exploration_advisories"]
    assert cases[5]["stall_advisories"] == [7]
    Path(__file__).with_name("monitor_counterexamples.json").write_text(
        json.dumps(cases, indent=2) + "\n")
    for c in cases:
        print(c["name"], "exploration", c["exploration_advisories"],
              "stall", c["stall_advisories"], "review", c["periodic_reviews"],
              "max_streak", c["max_streak"])


if __name__ == "__main__":
    main()
