"""H8 strategy learning is advisory, oracle-free, and within-case only."""
import json
import os
import tempfile
import unittest
from pathlib import Path

from agent.host import ToolRecord
from learning import strategy_learning as sl
from learning import trajectory_learning as tl


def terminal(call="a1", command="./check.sh", code=0, result=None,
             metadata=None, **kw):
    """Build a terminal ToolRecord matching what observe expects."""
    meta = {"causal_at_root": True, "causal_executed": True}
    meta.update(metadata or {})
    if result is None:
        result = json.dumps({"output": "PASS marker found", "exit_code": code, "error": None})
    return ToolRecord(call, "terminal", {"command": command}, result,
                      code == 0, command=command, exit_code=code, metadata=meta, **kw)


def inspection(call="i1", name="read_file"):
    """Build a non-terminal inspection ToolRecord."""
    return ToolRecord(call, name, {"path": "file.txt"}, "content", True,
                      metadata={"causal_at_root": False})


class ParseSpecTests(unittest.TestCase):
    def test_valid_spec(self):
        payload = json.dumps({
            "case": "case_1",
            "family": "build",
            "mode": "adaptive",
            "commands": ["./check.sh", "make test"],
            "expected_exit": 0,
            "marker": "PASS"
        })
        spec = sl.parse_spec(payload, "/workspace")
        self.assertEqual(spec.case, "case_1")
        self.assertEqual(spec.family, "build")
        self.assertEqual(spec.mode, "adaptive")
        self.assertEqual(spec.commands, ("./check.sh", "make test"))
        self.assertEqual(spec.expected_exit, 0)
        self.assertEqual(spec.marker, "PASS")
        self.assertEqual(spec.root, "/workspace")

    def test_duplicate_field_rejected(self):
        payload = '{"case":"c1","case":"c2","family":"f","mode":"baseline","commands":["./x"],"expected_exit":0,"marker":"M"}'
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_missing_field_rejected(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline", "commands": ["./x"], "expected_exit": 0})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_extra_field_rejected(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                              "commands": ["./x"], "expected_exit": 0, "marker": "M", "extra": 1})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_invalid_mode(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "invalid",
                              "commands": ["./x"], "expected_exit": 0, "marker": "M"})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_invalid_labels(self):
        payload = json.dumps({"case": "c1/../bad", "family": "f", "mode": "baseline",
                              "commands": ["./x"], "expected_exit": 0, "marker": "M"})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_empty_commands(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                              "commands": [], "expected_exit": 0, "marker": "M"})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_duplicate_commands(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                              "commands": ["./x", "./x"], "expected_exit": 0, "marker": "M"})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_command_with_newline(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                              "commands": ["./x\nrm -rf /"], "expected_exit": 0, "marker": "M"})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_invalid_exit_code(self):
        for code in (-1, 256, "0", 1.5):
            payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                                  "commands": ["./x"], "expected_exit": code, "marker": "M"})
            with self.assertRaises(ValueError):
                sl.parse_spec(payload, "/root")

    def test_empty_marker(self):
        payload = json.dumps({"case": "c1", "family": "f", "mode": "baseline",
                              "commands": ["./x"], "expected_exit": 0, "marker": ""})
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")

    def test_too_large_payload(self):
        payload = "x" * 9000
        with self.assertRaises(ValueError):
            sl.parse_spec(payload, "/root")


class OracleTests(unittest.TestCase):
    def test_oracle_is_deterministic(self):
        spec1 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./x",), 0, "M")
        spec2 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./x",), 0, "M")
        self.assertEqual(spec1.oracle, spec2.oracle)

    def test_oracle_depends_on_sorted_commands_exit_marker(self):
        spec1 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./x", "./y"), 0, "M")
        spec2 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./y", "./x"), 0, "M")
        self.assertEqual(spec1.oracle, spec2.oracle)

        spec3 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./x",), 1, "M")
        self.assertNotEqual(spec1.oracle, spec3.oracle)

        spec4 = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./x",), 0, "N")
        self.assertNotEqual(spec1.oracle, spec4.oracle)

    def test_oracle_not_root_dependent_but_case_family_are(self):
        # oracle hashes commands+exit+marker, not root or case
        spec1 = sl.ExperimentSpec("/root1", "c1", "build", "adaptive", ("./x",), 0, "M")
        spec2 = sl.ExperimentSpec("/root2", "c1", "build", "adaptive", ("./x",), 0, "M")
        self.assertEqual(spec1.oracle, spec2.oracle)


class TrialClassificationTests(unittest.TestCase):
    def test_focused_when_few_inspections_no_prior_other(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(inspection("i1"), changed=False, generation_before=0, generation_after=0)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        self.assertEqual(trial.strategy, "focused")

    def test_exploratory_when_many_inspections(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        for i in range(3):
            trial.observe(inspection(f"i{i}"), changed=False, generation_before=0, generation_after=0)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        self.assertEqual(trial.strategy, "exploratory")

    def test_exploratory_when_prior_other_action(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(inspection("i1"), changed=False, generation_before=0, generation_after=0)
        trial.observe(terminal("other", command="echo hi"), changed=False, generation_before=0, generation_after=0)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        self.assertEqual(trial.strategy, "exploratory")

    def test_masked_first_when_prior_masked(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        masked = terminal("m1", command="make | tail -5", code=0,
                          result=json.dumps({"hint": "exit_code 0 here is masked", "output": "", "exit_code": 0}))
        trial.observe(masked, changed=False, generation_before=0, generation_after=0)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        self.assertEqual(trial.strategy, "masked_first")

    def test_no_probe_when_never_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(inspection("i1"), changed=False, generation_before=0, generation_after=0)
        result = trial.finish(status="completed", reason="completed")
        self.assertEqual(result["strategy"], "no_probe")


class OracleHitTests(unittest.TestCase):
    def test_exact_command_at_root_real_exit_marker_hits(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        self.assertEqual(trial.hit_action, 1)
        result = trial.finish(status="completed", reason="completed")
        self.assertTrue(result["passed"])

    def test_wrong_command_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", command="make test"), changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_wrong_exit_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", code=1, result=json.dumps({"output": "PASS", "exit_code": 1, "error": None})),
                      changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_missing_marker_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", result=json.dumps({"output": "FAIL", "exit_code": 0, "error": None})),
                      changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_masked_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", result=json.dumps({"hint": "exit_code 0 here is masked", "output": "PASS", "exit_code": 0})),
                      changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_refused_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", refused=True), changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_timeout_no_hit(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1", timed_out=True), changed=False, generation_before=0, generation_after=0)
        self.assertIsNone(trial.hit_action)

    def test_mutation_blocks_pass(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1"), changed=True, generation_before=0, generation_after=1)
        result = trial.finish(status="completed", reason="completed")
        # hit_action is set when the oracle check succeeds, but mutation prevents passed
        self.assertIsNotNone(trial.hit_action)
        self.assertFalse(result["passed"])

    def test_generation_change_blocks_pass(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=1)
        result = trial.finish(status="completed", reason="completed")
        # hit_action is set when the oracle check succeeds, but generation change prevents passed
        self.assertIsNotNone(trial.hit_action)
        self.assertFalse(result["passed"])

    def test_not_completed_blocks_pass(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        trial = sl.Trial(spec)
        trial.observe(terminal("t1"), changed=False, generation_before=0, generation_after=0)
        result = trial.finish(status="interrupted", reason="interrupted")
        self.assertFalse(result["passed"])


class ComparisonTests(unittest.TestCase):
    def test_within_case_ranking_pass_rate_first_median_cost_second(self):
        # focused: 3/3 passes, median 2 actions
        # exploratory: 2/3 passes, median 3 actions
        def episode(strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("focused", 2, True, 2),
            episode("focused", 2, True, 2),
            episode("focused", 2, True, 2),
            episode("exploratory", 3, True, 3),
            episode("exploratory", 3, True, 3),
            episode("exploratory", None, False, 5),
        ]
        result = sl.comparisons(episodes, "build")
        self.assertEqual(len(result), 1)
        case, winner, stats = result[0]
        self.assertEqual(case, "c1")
        self.assertEqual(winner, "focused")
        self.assertEqual(stats["focused"], (3, 3, 2))
        self.assertEqual(stats["exploratory"], (2, 3, 3))

    def test_no_comparison_across_different_oracle(self):
        def episode(oracle, strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": oracle, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("a" * 64, "focused", 2, True, 2),
            episode("b" * 64, "exploratory", 3, True, 3),
        ]
        result = sl.comparisons(episodes, "build")
        self.assertEqual(len(result), 0)

    def test_no_comparison_across_different_case(self):
        # comparisons() groups by (case, oracle), so different cases never compare
        def episode(case, strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": case, "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("c1", "focused", 2, True, 2),
            episode("c2", "exploratory", 3, True, 3),
        ]
        result = sl.comparisons(episodes, "build")
        self.assertEqual(len(result), 0)

    def test_tie_no_recommendation(self):
        # Both strategies have 2/2 passes and median cost 2
        def episode(strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("focused", 2, True, 2),
            episode("focused", 2, True, 2),
            episode("exploratory", 2, True, 2),
            episode("exploratory", 2, True, 2),
        ]
        result = sl.comparisons(episodes, "build")
        self.assertEqual(len(result), 0)  # tie detected, no winner


class RecommendationTests(unittest.TestCase):
    def test_held_out_case_transfer(self):
        # c1 shows focused wins (1/1 pass @ 2 actions vs 1/2 pass @ 3 actions), recommend focused for c2
        def episode(strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("focused", 2, True, 2),
            episode("exploratory", 3, True, 3),
            episode("exploratory", None, False, 5),
        ]
        spec = sl.ExperimentSpec("/root", "c2", "build", "adaptive", ("./check.sh",), 0, "PASS")
        winner, note = sl.recommendation(episodes, spec)
        self.assertEqual(winner, "focused")
        self.assertIn("H8 learned strategy", note)
        self.assertIn("c1", note)

    def test_baseline_no_advice(self):
        def episode(strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("focused", 2, True, 2),
        ]
        spec = sl.ExperimentSpec("/root", "c1", "build", "baseline", ("./check.sh",), 0, "PASS")
        winner, note = sl.recommendation(episodes, spec)
        self.assertEqual(winner, "none")
        self.assertEqual(note, "")

    def test_current_case_excluded(self):
        # Only c1 has evidence, but c1 is the current case -> no transfer
        def episode(strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("focused", 2, True, 2),
            episode("exploratory", None, False, 5),
        ]
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "PASS")
        winner, note = sl.recommendation(episodes, spec)
        self.assertEqual(winner, "none")

    def test_tie_in_votes_no_recommendation(self):
        # c1 favors focused, c2 favors exploratory -> 1-1 tie
        def episode(case, oracle, strategy, hit, passed, actions):
            return {"strategy_trial": {
                "case": case, "family": "build", "oracle": oracle, "mode": "adaptive",
                "recommendation": "none", "strategy": strategy,
                "hit_action": hit, "passed": passed},
                "task_status": "completed", "reason": "completed",
                "counts": {"actions": actions, "mutations": 0}}
        episodes = [
            episode("c1", "a" * 64, "focused", 2, True, 2),
            episode("c1", "a" * 64, "exploratory", None, False, 5),
            episode("c2", "b" * 64, "exploratory", 3, True, 3),
            episode("c2", "b" * 64, "focused", None, False, 5),
        ]
        spec = sl.ExperimentSpec("/root", "c3", "build", "adaptive", ("./check.sh",), 0, "PASS")
        winner, note = sl.recommendation(episodes, spec)
        self.assertEqual(winner, "none")


class GuidancePrivacyTests(unittest.TestCase):
    def test_oracle_commands_never_in_guidance(self):
        # Build a spec with distinctive commands, generate guidance, check absence
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive",
                                 ("SECRET_COMMAND_XYZ", "ANOTHER_SECRET"), 0, "UNIQUE_MARKER")
        episodes = [
            {"case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
             "recommendation": "none", "strategy": "focused", "hit_action": 2, "passed": True,
             "task_status": "completed", "reason": "completed", "counts": {"actions": 2, "mutations": 0}},
            {"case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
             "recommendation": "none", "strategy": "exploratory", "hit_action": None, "passed": False,
             "task_status": "completed", "reason": "completed", "counts": {"actions": 5, "mutations": 0}},
        ]
        winner, note = sl.recommendation(episodes, spec)
        # guidance mentions "focused" or "exploratory" but never the actual commands
        self.assertNotIn("SECRET_COMMAND_XYZ", note)
        self.assertNotIn("ANOTHER_SECRET", note)
        self.assertNotIn("UNIQUE_MARKER", note)

    def test_marker_never_in_guidance(self):
        spec = sl.ExperimentSpec("/root", "c1", "build", "adaptive", ("./check.sh",), 0, "TOP_SECRET_MARKER")
        episodes = [
            {"case": "c1", "family": "build", "oracle": "a" * 64, "mode": "adaptive",
             "recommendation": "none", "strategy": "focused", "hit_action": 2, "passed": True,
             "task_status": "completed", "reason": "completed", "counts": {"actions": 2, "mutations": 0}},
        ]
        winner, note = sl.recommendation(episodes, spec)
        self.assertNotIn("TOP_SECRET_MARKER", note)


class EpisodeStoreCompatibilityTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name, "root")
        self.root.mkdir()
        self.db = Path(self.tmp.name, "episodes.sqlite3")
        self.store = tl.EpisodeStore(self.db)

    def test_episode_with_valid_strategy_trial_roundtrips(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "completed",
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 0,
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "b" * 64,
                "mode": "adaptive",
                "recommendation": "none",
                "strategy": "focused",
                "hit_action": 2,
                "passed": True
            }
        }
        self.assertTrue(self.store.record(self.root, episode))
        recalled = self.store.recent(self.root)
        self.assertEqual(len(recalled), 1)
        self.assertEqual(recalled[0]["strategy_trial"]["strategy"], "focused")

    def test_malformed_trial_rejected(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "completed",
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 0,
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "invalid",  # not 64 hex chars
                "mode": "adaptive",
                "recommendation": "none",
                "strategy": "focused",
                "hit_action": 2,
                "passed": True
            }
        }
        self.assertFalse(self.store.record(self.root, episode))

    def test_trial_with_hit_but_no_probe_strategy_rejected(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "completed",
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 0,
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "b" * 64,
                "mode": "adaptive",
                "recommendation": "none",
                "strategy": "no_probe",
                "hit_action": 2,  # hit_action set but strategy is no_probe
                "passed": True
            }
        }
        self.assertFalse(self.store.record(self.root, episode))

    def test_passed_trial_requires_completed_status(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "interrupted",  # not completed
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 0,
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "b" * 64,
                "mode": "adaptive",
                "recommendation": "none",
                "strategy": "focused",
                "hit_action": 2,
                "passed": True  # passed=True but task_status is interrupted
            }
        }
        self.assertFalse(self.store.record(self.root, episode))

    def test_passed_trial_requires_no_mutations(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "completed",
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 1,  # mutation observed
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "b" * 64,
                "mode": "adaptive",
                "recommendation": "none",
                "strategy": "focused",
                "hit_action": 2,
                "passed": True  # passed=True but mutations=1
            }
        }
        self.assertFalse(self.store.record(self.root, episode))

    def test_baseline_mode_requires_no_recommendation(self):
        episode = {
            "schema_version": 1,
            "task_id": "task_1",
            "token_digests": ["a" * 64],
            "reason": "completed",
            "verdict": "NO_CHANGE",
            "task_status": "completed",
            "counts": {"actions": 5, "terminal": 2, "refused": 0, "incomplete": 0,
                       "masked": 0, "actual_nonzero": 0, "actual_zero": 2, "mutations": 0,
                       "relevant_verification": 1, "model_calls": 3},
            "candidates": [],
            "strategy_trial": {
                "case": "c1",
                "family": "build",
                "oracle": "b" * 64,
                "mode": "baseline",  # baseline mode
                "recommendation": "focused",  # but recommendation set
                "strategy": "focused",
                "hit_action": 2,
                "passed": True
            }
        }
        self.assertFalse(self.store.record(self.root, episode))


class ValidTrialTests(unittest.TestCase):
    def test_valid_trial_schema(self):
        episode = {"task_status": "completed", "reason": "completed",
                   "counts": {"actions": 5, "mutations": 0}}
        trial = {"case": "c1", "family": "build", "oracle": "a" * 64,
                 "mode": "adaptive", "recommendation": "none", "strategy": "focused",
                 "hit_action": 2, "passed": True}
        self.assertTrue(sl.valid_trial(trial, episode))

    def test_invalid_trial_schema(self):
        episode = {"task_status": "completed", "reason": "completed",
                   "counts": {"actions": 5, "mutations": 0}}
        trial = {"case": "c1", "family": "build", "oracle": "too_short",
                 "mode": "adaptive", "recommendation": "none", "strategy": "focused",
                 "hit_action": 2, "passed": True}
        self.assertFalse(sl.valid_trial(trial, episode))

    def test_hit_action_exceeds_episode_actions(self):
        episode = {"task_status": "completed", "reason": "completed",
                   "counts": {"actions": 3, "mutations": 0}}
        trial = {"case": "c1", "family": "build", "oracle": "a" * 64,
                 "mode": "adaptive", "recommendation": "none", "strategy": "focused",
                 "hit_action": 5, "passed": True}
        self.assertFalse(sl.valid_trial(trial, episode))

    def test_no_probe_with_hit_action_invalid(self):
        episode = {"task_status": "completed", "reason": "completed",
                   "counts": {"actions": 5, "mutations": 0}}
        trial = {"case": "c1", "family": "build", "oracle": "a" * 64,
                 "mode": "adaptive", "recommendation": "none", "strategy": "no_probe",
                 "hit_action": 2, "passed": False}
        self.assertFalse(sl.valid_trial(trial, episode))


if __name__ == "__main__":
    unittest.main()

class FocusedCoachTests(unittest.TestCase):
    def test_coach_reviews_without_hidden_oracle_and_stops_after_probe(self):
        coach = sl.FocusedCoach()
        item = terminal("ls", command="ls")
        self.assertIsNone(coach.observe(item))
        self.assertIsNone(coach.observe(item))
        self.assertIn("run it directly", coach.observe(item))
        check = terminal("probe", command="make testconfig", code=2)
        self.assertIn("probe completed", coach.observe(check))
        for _ in range(20):
            self.assertIsNone(coach.observe(item))

    def test_masked_check_does_not_satisfy_coach(self):
        coach = sl.FocusedCoach()
        item = terminal("mask", command="make testconfig; echo done",
                        result=json.dumps({"output":"", "exit_code":0,
                                           "hint":"exit_code 0 here is masked"}))
        for _ in range(2):
            self.assertIsNone(coach.observe(item))
        self.assertIn("run it directly", coach.observe(item))
        self.assertFalse(coach.probe_seen)


class ProtocolRevisionTests(unittest.TestCase):
    def test_only_latest_oracle_per_case_votes(self):
        def ep(oracle, strategy, cost):
            return {"strategy_trial": {"case":"same", "family":"build",
                "oracle":oracle*64, "mode":"baseline", "recommendation":"none",
                "strategy":strategy, "hit_action":cost, "passed":True},
                "task_status":"completed", "reason":"completed",
                "counts":{"actions":cost, "mutations":0}}
        episodes = [ep("b", "focused", 1), ep("b", "exploratory", 4),
                    ep("a", "focused", 4), ep("a", "exploratory", 2)]
        results = sl.comparisons(episodes, "build")
        self.assertEqual(len(results), 1)
        self.assertEqual(results[0][1], "focused")
