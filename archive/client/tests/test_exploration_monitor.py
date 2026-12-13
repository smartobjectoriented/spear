import unittest
from exploration.exploration_monitor import ExplorationMonitor, is_inspection, MAX_IDENTITIES


class ExplorationTests(unittest.TestCase):
    def monitor(self, **kw):
        return ExplorationMonitor(implementation_task=True, **kw)

    def read(self, monitor, i=0, **kw):
        return monitor.observe("terminal", {"command": f"cd /tree && grep x f{i}.py"},
                               str(i), ok=True, **kw)

    def test_216_trace(self):
        m = self.monitor()
        nudges = [a.actions for i in range(216) if (a := self.read(m, i))]
        self.assertEqual(nudges, [24, 48, 96, 192])
        self.assertEqual(m.inspections, 216)

    def test_read_only_exempt(self):
        m = ExplorationMonitor(threshold=2)
        self.assertTrue(all(self.read(m, i) is None for i in range(500)))
        self.assertEqual(m.actions, 0)

    def test_mixed_failed_and_other_actions_count(self):
        m = self.monitor(threshold=4)
        self.assertIsNone(self.read(m))
        self.assertIsNone(m.observe("terminal", {"command": "echo x"}, "x", ok=True))
        self.assertIsNone(m.observe("patch", {}, "denied", ok=False))
        a = m.observe("terminal", {"command": "true"}, "", ok=True)
        self.assertEqual((a.actions, a.inspections, a.failures), (4, 1, 1))

    def test_observed_mutation_resets(self):
        m = self.monitor(threshold=2)
        self.read(m)
        m.observe("patch", {}, "partial", ok=False, mutation=True)
        self.assertIsNone(self.read(m))
        self.assertEqual(m.actions, 1)

    def test_only_successful_verification_resets(self):
        m = self.monitor(threshold=2)
        self.read(m)
        a = m.observe("terminal", {}, "failed", ok=False, verification=True)
        self.assertEqual(a.actions, 2)
        m.observe("terminal", {}, "pass", ok=True, verification=True)
        self.assertEqual(m.actions, 0)

    def test_repeated_nonconsecutive_results(self):
        m = self.monitor(threshold=3)
        self.read(m, 1)
        self.read(m, 2)
        a = self.read(m, 1)
        self.assertEqual(a.repeated_results, 1)
        self.assertEqual(a.recent_distinct_results, 2)

    def test_bounded_unique_results(self):
        m = self.monitor()
        for i in range(5000):
            self.read(m, i)
        self.assertEqual(len(m._results), MAX_IDENTITIES)

    def test_no_raw_content_in_state_or_advice(self):
        m = self.monitor(threshold=2)
        secret = "test-secret-not-for-logs"
        m.observe("read_file", {"path": secret}, secret, ok=True)
        a = m.observe("read_file", {"path": secret}, secret, ok=True)
        self.assertNotIn(secret, repr(m.to_dict()))
        self.assertNotIn(secret, a.diagnostic())
        self.assertNotIn(secret, repr(m._results))

    def test_inspection_classification(self):
        self.assertTrue(is_inspection("terminal", {"command": "cd /a && sed -n '1,2p' a.py"}))
        self.assertTrue(is_inspection("read_file", {}))
        self.assertFalse(is_inspection("terminal", {"command": "python3 test.py"}))
        self.assertFalse(is_inspection("terminal", {"command": "cat '"}))

    def test_bad_config(self):
        for kw in ({"threshold": 1}, {"threshold": True}, {"threshold": 5, "max_gap": 4}):
            with self.assertRaises(ValueError):
                self.monitor(**kw)

    def test_nudge_never_demands_arbitrary_edit(self):
        m = self.monitor(threshold=2)
        self.read(m)
        self.assertIn("Do not edit merely", self.read(m).diagnostic())
