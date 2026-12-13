import json
import tempfile
import unittest
from exploration.task_scope import parse_scope, ScopeMonitor


class TaskScopeTests(unittest.TestCase):
    def scope(self, **kwargs):
        data = {"id": "OC-03", "objective": "Native regression",
                "focus": ["tests/native/", "README.md"],
                "non_goals": ["Repair unrelated kernel build"]}
        data.update(kwargs)
        return parse_scope(json.dumps(data), self.root)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = self.temp.name

    def test_prompt_guides_not_restricts(self):
        note = self.scope().prompt_note()
        for text in ("Native regression", "Repair unrelated kernel build",
                     "not access control", "necessary change outside",
                     "Do not treat this guidance as a filesystem permission"):
            self.assertIn(text, note)

    def test_observed_paths_and_prefix_collision(self):
        scope = self.scope()
        self.assertEqual(scope.outside_focus([
            "tests/native/run.sh", "README.md", "tests/native-other/run.sh",
            self.root + "/kernel/driver.c", "/tmp/build.o"]),
            ("tests/native-other/run.sh", "kernel/driver.c"))

    def test_objective_without_paths(self):
        self.assertEqual(self.scope(focus=[]).outside_focus(["a.c"]), ())

    def test_monitor_only_reminds_new_observed_paths(self):
        monitor = ScopeMonitor(self.scope())
        self.assertIsNone(monitor.observe(["tests/native/run.sh"]))
        self.assertEqual(monitor.observe(["kernel/driver.c"]), ("kernel/driver.c",))
        self.assertIsNone(monitor.observe(["kernel/driver.c"]))
        self.assertIn("No permission has changed.", monitor.diagnostic(("kernel/driver.c",)))

    def test_bounded_state(self):
        monitor = ScopeMonitor(self.scope())
        for i in range(1000):
            monitor.observe([f"src/{i}.c"])
        self.assertEqual(len(monitor._seen), 256)

    def test_malformed_scope(self):
        for payload in ('{"id":"x","id":"y","objective":"z"}',
                        '{"id":"x","objective":"z","write":["a"]}',
                        '{"id":"x","objective":"z","focus":["../a"]}'):
            with self.assertRaises(ValueError):
                parse_scope(payload, self.root)
