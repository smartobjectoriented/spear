"""The supervisor's operational integration (SUP-03): the turn outcome the
bridge exposes, the required terminal-test evidence, and the launcher.

Everything runs against a fake transport, a fake model and test-private
temporary directories: no live bridge, no live inference, no shared /state.
The launcher is exercised as a process against a fake `python` that stands
in for the supervisor's run, so its lifecycle (start, idempotence, status,
stop, logs) and its refusal of an unconfigured reviewer are observed
directly.
"""

from __future__ import annotations

import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import bridge_events  # noqa: E402
from supervisor import local_supervisor as sup  # noqa: E402
from supervisor import local_supervisor_review as rev  # noqa: E402
from supervisor import local_supervisor_store as store  # noqa: E402
from tests.test_local_supervisor import FakeBridge, plan  # noqa: E402

LAUNCHER = ROOT.parent / "docker" / "spear-supervisor"


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


# ── the turn outcome the bridge now exposes ───────────────────────────


class TrackerOutcomeTest(unittest.TestCase):
    """TurnTracker.describe(): the observed turns, for the supervisor."""

    def tracker(self):
        return bridge_events.TurnTracker("s1", clock=lambda moment: "t")

    def test_a_fresh_session_has_seen_no_turns(self):
        self.assertEqual({"turns_seen": 0}, self.tracker().describe())

    def test_a_finished_turn_is_described_by_its_outcome(self):
        tracker = self.tracker()
        tracker.start_turn()
        tracker.finish(bridge_events.OUTCOME_IDLE)

        described = tracker.describe()

        self.assertEqual(1, described["turns_seen"])
        self.assertEqual("idle", described["last_outcome"]["outcome"])
        self.assertEqual(1, described["last_outcome"]["turn"])

    def test_an_interrupted_turn_is_described_as_interrupted(self):
        tracker = self.tracker()
        tracker.start_turn()
        tracker.mark_interrupted()
        tracker.finish(bridge_events.OUTCOME_IDLE)

        self.assertEqual("interrupted",
                         tracker.describe()["last_outcome"]["outcome"])

    def test_an_open_turn_is_named_open(self):
        tracker = self.tracker()
        tracker.start_turn()

        described = tracker.describe()

        self.assertEqual(1, described["turns_seen"])
        self.assertEqual(1, described["open_turn"])
        self.assertNotIn("last_outcome", described)

    def test_the_description_is_metadata_only(self):
        tracker = self.tracker()
        tracker.start_turn()
        tracker.finish(bridge_events.OUTCOME_IDLE)

        for key in tracker.describe()["last_outcome"]:
            self.assertIn(key, bridge_events.OUTCOME_FIELDS)


class OutcomeVerificationTest(unittest.TestCase):
    """The supervisor verifies the turn it sent, and blocks on the rest."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name)
        self.journal = store.Journal(self.base / "supervisor")
        self.journal.acquire()
        self.addCleanup(self.journal.release)
        self.slept = []

    def supervisor(self, document, bridge, **options):
        options.setdefault("sleep", self.slept.append)
        options.setdefault("clock", lambda: 1000.0)

        return sup.Supervisor(bridge, self.journal, document, **options)

    def document(self):
        return plan([{"message": "run the tests", "accepts": {
            "kind": "contains", "text": "all tests pass"}}])

    def test_an_interrupted_turn_that_came_back_idle_does_not_pass(self):
        # The session state reads idle, but the bridge's tracker named the
        # turn interrupted. Idle alone must not pass an engineering item:
        # the outcome check blocks it.

        bridge = FakeBridge(output="", turns=["all tests pass\n"],
                            outcome="interrupted")
        supervisor = self.supervisor(self.document(), bridge)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertEqual(sup.REASON_EVIDENCE_UNATTRIBUTABLE,
                         supervisor.state["stop_reason"])
        self.assertNotIn(sup.ITEM_PASSED,
                         [item["state"] for item in supervisor.state["items"]])

    def test_an_exited_turn_outcome_does_not_pass(self):
        bridge = FakeBridge(output="", turns=["all tests pass\n"],
                            outcome="exited")
        supervisor = self.supervisor(self.document(), bridge)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertNotIn(sup.ITEM_PASSED,
                         [item["state"] for item in supervisor.state["items"]])

    def test_a_normal_calm_finish_passes(self):
        bridge = FakeBridge(output="", turns=["all tests pass\n"])
        supervisor = self.supervisor(self.document(), bridge)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_DONE, controller,
                         supervisor.state.get("stop_reason"))
        self.assertEqual(sup.ITEM_PASSED, supervisor.state["items"][0]["state"])

    def test_an_older_bridge_without_the_outcome_blocks(self):
        # The bridge answers without turns_seen/last_outcome: the dispatch
        # cannot be verified as the turn that ended, how it ended. The item
        # blocks for the operator; it never passes on an idle state alone.

        bridge = FakeBridge(output="", turns=["all tests pass\n"],
                            outcome_missing=True)
        supervisor = self.supervisor(self.document(), bridge)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertNotIn(sup.ITEM_PASSED,
                         [item["state"] for item in supervisor.state["items"]])

    def test_a_stale_turn_identity_blocks(self):
        # The tracker opened a turn the supervisor did not send: the
        # finished turn is not the dispatch, and the item blocks.

        bridge = FakeBridge(output="", turns=["all tests pass\n"])
        supervisor = self.supervisor(self.document(), bridge)
        supervisor.step()  # dispatch: baseline, send, submitted

        # An external turn the tracker opened behind the supervisor's back.

        bridge.turns_seen += 1

        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertEqual(sup.ITEM_BLOCKED, supervisor.state["items"][0]["state"])

    def test_two_calms_pass_in_order(self):
        bridge = FakeBridge(output="", turns=["all tests pass\n"] * 2)
        document = plan([
            {"message": "one", "accepts": {"kind": "contains",
                                           "text": "all tests pass"}},
            {"message": "two", "accepts": {"kind": "contains",
                                           "text": "all tests pass"}}])
        supervisor = self.supervisor(document, bridge)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_DONE, controller)
        self.assertEqual([sup.ITEM_PASSED, sup.ITEM_PASSED],
                         [item["state"] for item in supervisor.state["items"]])
        self.assertEqual(2, bridge.turns_seen)


# ── the required terminal-test evidence ───────────────────────────────


class RequiredTestEvidenceTest(unittest.TestCase):
    """The plan's explicit required test, validated against the record."""

    def test_a_recorded_zero_exit_passes(self):
        calls = [{"index": 0, "tool": "bash", "status": "ok",
                  "result": "8 passed, 0 failed"}]

        self.assertEqual("pass", sup.recorded_exit_evidence(
            calls, {"tool": "bash"}))

    def test_a_nonzero_recorded_exit_fails(self):
        calls = [{"index": 0, "tool": "bash", "status": "ok",
                  "result": "test output\n(exit 1)"}]

        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"tool": "bash"}))

    def test_a_failed_status_is_not_a_pass(self):
        calls = [{"index": 0, "tool": "bash", "status": "failed",
                  "result": "(exit 2)"}]

        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"tool": "bash"}))

    def test_a_missing_required_call_fails(self):
        calls = [{"index": 0, "tool": "read_file", "status": "ok",
                  "result": "the file"}]

        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"tool": "bash"}))

    def test_a_required_call_by_index_is_found(self):
        calls = [{"index": 0, "tool": "read_file", "status": "ok",
                  "result": "the file"},
                 {"index": 1, "tool": "bash", "status": "ok",
                  "result": "done"}]

        self.assertEqual("pass", sup.recorded_exit_evidence(
            calls, {"call_index": 1}))
        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"call_index": 5}))

    def test_a_non_command_tool_has_no_checkable_exit_code(self):
        # A read_file with status ok records no terminal exit code; a
        # required zero exit on it is missing evidence, never a pass.

        calls = [{"index": 0, "tool": "read_file", "status": "ok",
                  "result": "contents"}]

        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"tool": "read_file"}))

    def test_a_malformed_exit_marker_is_not_a_zero_exit(self):
        calls = [{"index": 0, "tool": "bash", "status": "ok",
                  "result": "output\n(exit "}]

        self.assertEqual("fail", sup.recorded_exit_evidence(
            calls, {"tool": "bash"}))

    def test_a_requirement_without_a_call_is_refused_at_load(self):
        with self.assertRaises(sup.PlanError):
            sup.validate_plan(plan([{"message": "a",
                                     "accepts": {"kind": "manual"},
                                     "requires": {}}]))

    def test_a_well_formed_requirement_is_accepted(self):
        self.assertEqual(plan([{"message": "a",
                                "accepts": {"kind": "manual"},
                                "requires": {"tool": "bash"}}]),
                         sup.validate_plan(plan(
                             [{"message": "a",
                               "accepts": {"kind": "manual"},
                               "requires": {"tool": "bash"}}])))


class RequiredTestSupervisedTest(unittest.TestCase):
    """The gate in a run: a required test the record does not show fails,
    whatever the reviewer said."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name)
        self.journal = store.Journal(self.base / "supervisor")
        self.journal.acquire()
        self.addCleanup(self.journal.release)

    def test_a_model_pass_cannot_clear_a_required_nonzero_test(self):
        # The turn's recorded bash call exited 1. The model is scripted to
        # pass, citing the tool. The required-test gate fails the item
        # whatever the reviewer said: a citation is not proof of a test
        # that passed.

        bridge = FakeBridge(
            output="", turns=["all tests pass\n"],
            calls=[("bash", "ok", "test output\n(exit 1)")])
        document = plan([{"message": "run the tests",
                          "accepts": {"kind": "contains",
                                      "text": "all tests pass"},
                          "requires": {"tool": "bash"}}])
        reviewer = sup.Reviewer(evaluate=lambda p, i, e: {
            "verdict": "pass", "reviewer": "model", "citations": ["bash"]})
        supervisor = sup.Supervisor(
            bridge, self.journal, document, reviewer=reviewer,
            sleep=lambda seconds: None, clock=lambda: 1000.0)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertEqual(sup.ITEM_FAILED, supervisor.state["items"][0]["state"])

    def test_a_required_test_the_record_shows_as_passed_passes(self):
        bridge = FakeBridge(
            output="", turns=["all tests pass\n"],
            calls=[("bash", "ok", "8 passed, 0 failed")])
        document = plan([{"message": "run the tests",
                          "accepts": {"kind": "contains",
                                      "text": "all tests pass"},
                          "requires": {"tool": "bash"}}])
        supervisor = sup.Supervisor(
            bridge, self.journal, document,
            sleep=lambda seconds: None, clock=lambda: 1000.0)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_DONE, controller,
                         supervisor.state.get("stop_reason"))
        self.assertEqual(sup.ITEM_PASSED, supervisor.state["items"][0]["state"])

    def test_a_stale_nonzero_test_cannot_become_a_pass(self):
        # The earlier turn's bash exited 0; this turn's bash exited 1. The
        # evidence is this turn's only, and the required test fails on it.

        bridge = FakeBridge(
            output="", turns=["all tests pass\n", "ran again\n"],
            calls=[("bash", "ok", "test output\n(exit 1)")])
        document = plan([
            {"message": "one", "accepts": {"kind": "contains",
                                           "text": "all tests pass"}},
            {"message": "two", "accepts": {"kind": "contains",
                                           "text": "ran again"},
             "requires": {"tool": "bash"}}])
        supervisor = sup.Supervisor(
            bridge, self.journal, document,
            sleep=lambda seconds: None, clock=lambda: 1000.0)
        controller = supervisor.run()

        self.assertEqual(sup.CTRL_BLOCKED, controller)
        self.assertEqual(sup.ITEM_PASSED, supervisor.state["items"][0]["state"])
        self.assertEqual(sup.ITEM_FAILED, supervisor.state["items"][1]["state"])


# ── the review endpoint configuration ─────────────────────────────────


class EndpointConfigTest(unittest.TestCase):
    def test_a_remote_endpoint_is_refused(self):
        with self.assertRaises(rev.ReviewConfigError):
            rev.validate_endpoint("https://api.openai.com/v1", "gpt")

    def test_a_loopback_endpoint_is_accepted(self):
        self.assertEqual("http://127.0.0.1:8080/v1",
                         rev.validate_endpoint("http://127.0.0.1:8080/v1",
                                               "qwen4"))

    def test_a_live_review_needs_an_explicit_model(self):
        with self.assertRaises(rev.ReviewConfigError):
            rev.model_reviewer(api_base="http://127.0.0.1:9/v1",
                               require_model=True)

        # With the model named, it wires (the opener is never called here).

        reviewer = rev.model_reviewer(api_base="http://127.0.0.1:9/v1",
                                      model="qwen4-test",
                                      require_model=True)

        self.assertTrue(callable(reviewer))

    def test_no_endpoint_at_all_is_refused(self):
        with self.assertRaises(rev.ReviewConfigError):
            rev.model_reviewer(api_base="", model="qwen4-test",
                               require_model=True)


# ── the launcher ──────────────────────────────────────────────────────


# A stand-in for the supervisor's run: prints what it was given, waits for
# a signal, so the launcher's lifecycle and argument passing are observed
# without a real worker or bridge.

FAKE_SUPERVISOR = r'''
import signal, sys, time
print("ARGS", " ".join(sys.argv[1:]), flush=True)
signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
while True:
    time.sleep(0.2)
'''


class LauncherTest(unittest.TestCase):
    def setUp(self):
        if not LAUNCHER.is_file():
            self.skipTest(f"the launcher {LAUNCHER} is not in this checkout")

        self.temp = Path(tempfile.mkdtemp(prefix="spear-supervisor-"))
        self.state = self.temp / "state"
        self.run_dir = self.temp / "run"
        self.source = self.temp / "spear"
        self.bin_dir = self.temp / "bin"
        self.state.mkdir(parents=True)
        self.run_dir.mkdir()
        self.source.mkdir()
        self.bin_dir.mkdir()

        # The checkout stand-in: the launcher checks for the supervisor.

        (self.source / "client" / "cli").mkdir(parents=True)
        (self.source / "client" / "cli" / "local_supervisor.py").write_text("")

        # The fake python the launcher runs: it stands in for the
        # supervisor's run, printing its arguments and waiting.

        (self.bin_dir / "fakepython").write_text(
            f"#!{sys.executable}\n{FAKE_SUPERVISOR}")
        (self.bin_dir / "fakepython").chmod(0o755)

        self.env = {**os.environ,
                    "SPEAR_SOURCE": str(self.source),
                    "SPEAR_STATE_DIR": str(self.state),
                    "SPEAR_SUPERVISOR_RUN": str(self.run_dir),
                    "SPEAR_PYTHON": str(self.bin_dir / "fakepython"),
                    "SPEAR_BRIDGE_PORT": str(free_port())}
        self.env.pop("SPEAR_BRIDGE_TOKEN", None)
        self.env.pop("SPEAR_API_BASE", None)
        self.env.pop("SPEAR_MODEL_NAME", None)

        # A bridge token and a plan, so a start is otherwise configured.

        (self.state / "bridge").mkdir()
        (self.state / "bridge" / "token").write_text("s3cret-test\n")
        self.plan_path = self.temp / "plan.json"
        self.plan_path.write_text(json.dumps(plan()))

        self.addCleanup(shutil.rmtree, self.temp, ignore_errors=True)
        self.addCleanup(self._kill_any)

    def _kill_any(self):
        pid_file = self.run_dir / "supervisor.pid"

        if pid_file.exists():
            try:
                os.kill(int(pid_file.read_text()), signal.SIGKILL)
            except (ProcessLookupError, ValueError):
                pass

    def launch(self, *args):
        return subprocess.run(["bash", str(LAUNCHER), *args],
                              env=self.env, capture_output=True, text=True,
                              timeout=60, stdin=subprocess.DEVNULL)

    def pid(self):
        return int((self.run_dir / "supervisor.pid").read_text())

    def test_start_requires_a_plan_and_a_worker(self):
        result = self.launch("start")

        self.assertNotEqual(0, result.returncode)
        self.assertIn("--plan", result.stderr)

        result = self.launch("start", "--plan", str(self.plan_path))

        self.assertNotEqual(0, result.returncode)
        self.assertIn("--worker", result.stderr)

    def test_start_bring_sup_up_and_a_second_start_starts_nothing(self):
        result = self.launch("start", "--plan", str(self.plan_path),
                             "--worker", "sess0001")

        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        first = self.pid()

        again = self.launch("start", "--plan", str(self.plan_path),
                            "--worker", "sess0001")

        self.assertEqual(0, again.returncode, again.stderr)
        self.assertEqual(first, self.pid(), "a second start starts nothing")

    def test_the_run_receives_the_plan_worker_and_reviewer(self):
        self.launch("start", "--plan", str(self.plan_path),
                    "--worker", "sess0001", "--interval", "3")

        deadline = time.time() + 10
        log = self.state / "supervisor" / "logs" / "supervisor.log"

        while time.time() < deadline and not log.exists():
            time.sleep(0.1)

        text = log.read_text() if log.exists() else ""
        self.assertIn("--run", text)
        self.assertIn(str(self.plan_path), text)
        self.assertIn("--reviewer", text)

    def test_a_local_reviewer_needs_an_explicit_endpoint_and_model(self):
        result = self.launch("start", "--plan", str(self.plan_path),
                             "--worker", "sess0001", "--reviewer", "local")

        self.assertNotEqual(0, result.returncode)
        self.assertIn("--api-base", result.stderr + result.stdout)

        result = self.launch("start", "--plan", str(self.plan_path),
                             "--worker", "sess0001", "--reviewer", "local",
                             "--api-base", "http://127.0.0.1:8080/v1")

        self.assertNotEqual(0, result.returncode)
        self.assertIn("--model", result.stderr + result.stdout)

    def test_stop_ends_the_process(self):
        self.launch("start", "--plan", str(self.plan_path),
                    "--worker", "sess0001")
        pid = self.pid()

        result = self.launch("stop")

        self.assertEqual(0, result.returncode, result.stderr)

        deadline = time.time() + 15
        while time.time() < deadline:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                break
            time.sleep(0.2)
        else:
            self.fail("the supervisor did not stop")

    def test_status_reports_running_and_stopped(self):
        self.launch("start", "--plan", str(self.plan_path),
                    "--worker", "sess0001")

        running = self.launch("status")

        self.assertEqual(0, running.returncode, running.stderr)
        self.assertIn("running", running.stdout)

        self.launch("stop")
        stopped = self.launch("status")

        self.assertIn("stopped", stopped.stdout)

    def test_the_launcher_never_logs_the_token(self):
        self.launch("start", "--plan", str(self.plan_path),
                    "--worker", "sess0001")
        deadline = time.time() + 10
        log = self.state / "supervisor" / "logs" / "supervisor.log"

        while time.time() < deadline and not log.exists():
            time.sleep(0.1)

        if log.exists():
            self.assertNotIn("s3cret-test", log.read_text())

    def test_an_unknown_argument_is_refused(self):
        result = self.launch("start", "--plan", str(self.plan_path),
                             "--worker", "sess0001", "--nonsense")

        self.assertNotEqual(0, result.returncode)
        self.assertIn("unknown argument", result.stderr)


class SmokePlanTest(unittest.TestCase):
    """The finite two-turn read-only smoke plan is a valid plan."""

    def test_the_smoke_plan_validates(self):
        smoke = {
            "session": "sess0001",
            "group": "supervision",
            "items": [
                {"message": "Run the supervisor's own unit tests and report "
                            "the result. Do not change any file.",
                 "accepts": {"kind": "tool_calls_at_least", "count": 1,
                             "tool": "bash"},
                 "requires": {"tool": "bash"}},
                {"message": "Report the current date and the git branch. Do "
                            "not change any file.",
                 "accepts": {"kind": "manual"}}]}

        self.assertEqual(smoke, sup.validate_plan(smoke))


if __name__ == "__main__":
    unittest.main()