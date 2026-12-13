import io
import os
import sys
import tempfile
import threading
import time
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.argv = ["rag_chat", "--safe"]
from cli import session_workspace, terminal_ui, tool_routing
from agent.host import ToolRecord
from harness.tool_primitives import ExecutionMode
from harness.sandbox.workspace import Workspace
from runtime.cancellation import CancellationSource, NEVER_CANCELLED


class TheHeartbeat(unittest.TestCase):
    """The wall-clock budget is cooperative; a turn suspended in a read that
    never returns charges nothing and so never consults the clock. One ran
    for eleven hours inside an eight-minute budget."""

    def test_a_notice_counts_as_life(self):
        terminal_ui.LIVENESS.at = time.monotonic() - 60
        terminal_ui.CliRuntimeObserver().notice("verification_nudge", {})

        self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)

    def test_a_token_counts_as_life(self):
        with terminal_ui.CliRuntimeObserver().model_activity("Thinking…") as tick:
            terminal_ui.LIVENESS.at = time.monotonic() - 60
            tick()

        self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)

    def test_the_spinner_alone_is_not_life(self):
        """It animates whether or not the provider answers — which is
        precisely the case being watched for."""
        with terminal_ui.Spinner("Thinking…"):
            terminal_ui.LIVENESS.at = time.monotonic() - 60
            time.sleep(0.5)

        self.assertGreater(terminal_ui.LIVENESS.silent_for(), 30)


class ABoundedCommand(unittest.TestCase):
    """A build is silent while it compiles: under the 300 s heartbeat alone,
    the watchdog interrupted a 600 s `build.sh linux` the sandbox was still
    running within its own timeout."""

    def test_a_running_command_is_alive_until_its_own_timeout(self):
        with terminal_ui.LIVENESS.bounded(600):
            terminal_ui.LIVENESS.at = time.monotonic() - 400

            self.assertEqual(terminal_ui.LIVENESS.silent_for(), 0.0)

    def test_past_its_timeout_the_silence_counts_again(self):
        with terminal_ui.LIVENESS.bounded(600):
            terminal_ui.LIVENESS.at = time.monotonic() - 400
            terminal_ui.LIVENESS.until = time.monotonic() - 310

            self.assertGreater(terminal_ui.LIVENESS.silent_for(), 300)

    def test_the_end_of_the_command_is_a_sign_of_life(self):
        with terminal_ui.LIVENESS.bounded(600):
            terminal_ui.LIVENESS.at = time.monotonic() - 400

        self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)


class TheWatchdog(unittest.TestCase):
    def run_turn(self, *, silence, threshold, work=0.6):
        source = CancellationSource()

        with patch.object(terminal_ui, "TURN_LIVENESS_SECONDS", threshold):
            with terminal_ui.interruptible(source):
                terminal_ui.LIVENESS.at = time.monotonic() - silence
                time.sleep(work)

        return source.token

    def test_a_quiet_turn_is_cancelled(self):
        token = self.run_turn(silence=30, threshold=1, work=6.5)

        self.assertTrue(token.is_cancelled)
        self.assertIn("no sign of life", token.reason or "")

    def test_a_working_turn_is_left_alone(self):
        token = self.run_turn(silence=0, threshold=600)

        self.assertFalse(token.is_cancelled)

    def test_the_watchdog_stops_with_the_turn(self):
        before = threading.active_count()
        self.run_turn(silence=0, threshold=600)
        time.sleep(6)

        self.assertLessEqual(threading.active_count(), before + 1,
                             "no watchdog outlives its turn")


class TheHarnessStep(unittest.TestCase):
    """The harness's own work between a model call and a tool result -- a
    slow authorization above all -- is not provider silence. A scope check
    ran for 1,106 s and the watchdog read that as a hung model.

    The decision path is exercised directly, with the clock simulated:
    `LIVENESS.watchdog` takes one decision against one snapshot and asks
    for the cancellation inside the same critical section, so a test can
    place "now" anywhere without waiting real time for it."""

    def setUp(self):
        self.allowance = terminal_ui.LIVENESS.step_allowance
        self.threshold = terminal_ui.TURN_LIVENESS_SECONDS

    def tearDown(self):
        terminal_ui.LIVENESS.step_allowance = self.allowance
        terminal_ui.TURN_LIVENESS_SECONDS = self.threshold
        terminal_ui.LIVENESS.touch()

    def test_a_busy_step_survives_provider_silence(self):
        """A harness step lasting longer than the turn's silence threshold
        but within its allowance keeps the turn alive: the silence is the
        harness's, not the model's."""
        source = CancellationSource()
        t0 = time.monotonic()

        with terminal_ui.LIVENESS.harness_step("authorize", 600, "t-busy"):
            decision = terminal_ui.LIVENESS.watchdog(source, 300,
                                                     now=t0 + 400)

            self.assertEqual(terminal_ui.LIVENESS.silent_for(now=t0 + 400),
                             0.0,
                             "the step counts as life exactly while it runs")

        self.assertIsNone(decision)
        self.assertFalse(source.token.is_cancelled)

    def test_the_overrun_is_cancelled_at_the_first_check_past_the_deadline(self):
        """One past its allowance is cancelled by name at the allowance --
        not allowance plus another full silence window -- and a check that
        lands exactly at the deadline has not passed it."""
        source = CancellationSource()

        with terminal_ui.LIVENESS.harness_step("write", 2, "t-write"):
            # The clock the step was opened under, not one taken before
            # entering the context: the deadline is measured from the
            # step's own start.
            started = terminal_ui.LIVENESS._step[3]
            at_deadline = terminal_ui.LIVENESS.watchdog(source, 300,
                                                        now=started + 2)

            decision = terminal_ui.LIVENESS.watchdog(source, 300,
                                                     now=started + 3)

        self.assertIsNone(at_deadline,
                          "the deadline is the last moment of the allowance")
        self.assertEqual(decision[0], "overrun")
        self.assertEqual(decision[1], "write")
        self.assertEqual(decision[3], "t-write")
        self.assertGreaterEqual(decision[2], 3)
        self.assertIn("harness step write overrun",
                      source.token.reason or "")
        self.assertNotIn("no sign of life", source.token.reason or "")

    def test_a_step_that_closed_before_the_decision_is_not_cancelled(self):
        """The decision and the cancellation request are one act under one
        snapshot: a step that ended before the watchdog looked is simply
        gone, and the turn is never cancelled by an allowance that no
        longer exists."""
        source = CancellationSource()
        t0 = time.monotonic()

        with terminal_ui.LIVENESS.harness_step("delete", 2, "t-race"):
            pass

        decision = terminal_ui.LIVENESS.watchdog(source, 300, now=t0 + 10)

        self.assertIsNone(decision)
        self.assertFalse(source.token.is_cancelled)

    def test_the_silent_provider_branch_is_unchanged(self):
        """No step in flight, the turn is cancelled after the threshold,
        with the historical message -- distinct from a step overrun. The
        message quotes the threshold the decision was taken under, which
        the decision carries, so a global restored to another setting
        before the notice is said cannot change what it names."""
        source = CancellationSource()
        t0 = time.monotonic()
        terminal_ui.LIVENESS.at = t0 - 40
        console = io.StringIO()

        with patch.object(terminal_ui, "TURN_LIVENESS_SECONDS", 30):
            decision = terminal_ui.LIVENESS.watchdog(source, 30, now=t0)

        self.assertEqual(decision, ("silent", 30))
        self.assertIn("no sign of life", source.token.reason or "")

        # The global is back to the configured setting by now: the
        # historical message must still say the threshold that cancelled
        # the turn, not the one the global happens to read.
        self.assertEqual(terminal_ui.TURN_LIVENESS_SECONDS,
                         int(os.environ.get("SPEAR_TURN_LIVENESS", "900")))

        with redirect_stdout(console):
            terminal_ui.watchdog_notice(decision)

        self.assertIn("nothing has happened for 30s",
                      console.getvalue())
        self.assertNotIn("the harness's", console.getvalue())

    def test_the_overrun_reaches_the_trace_emitter_with_the_step_s_task(self):
        """The overrun leaves an append-only structured notice on the
        runtime's own trace infrastructure -- checked at the emitter, not
        at the function that feeds it: type, status, the task the step
        belonged to, the step's name and how long it ran."""
        from cli import chat_settings
        from state.tracing import EventType, EventStatus, TraceEmitter

        class Capturing:
            def __init__(self):
                self.events = []

            def record(self, event):
                self.events.append(event)

        recorder = Capturing()
        source = CancellationSource()
        console = io.StringIO()

        with patch.object(chat_settings, "TRACE", TraceEmitter(recorder)):
            with terminal_ui.LIVENESS.harness_step("delete", 2,
                                                   "task_traced"):
                started = terminal_ui.LIVENESS._step[3]
                decision = terminal_ui.LIVENESS.watchdog(source, 300,
                                                         now=started + 5)

            with redirect_stdout(console):
                terminal_ui.watchdog_notice(decision)

        self.assertEqual(decision[0], "overrun")
        self.assertEqual(len(recorder.events), 1)

        event = recorder.events[0]
        self.assertEqual(event.event_type, EventType.STALLED_DETECTED)
        self.assertEqual(event.status, EventStatus.DETECTED)
        self.assertEqual(event.task_id, "task_traced")
        self.assertEqual(event.tool_name, "delete")
        self.assertGreaterEqual(event.duration_ms, 5000)
        self.assertEqual(event.metadata.get("harness_step"), "delete")
        self.assertIn("the harness's delete has run for",
                      console.getvalue())

    def test_a_step_allowance_must_be_finite_and_positive(self):
        """float() alone accepts inf and nan; an allowance the watchdog
        can never overrun is the hang the step exists to end."""
        for bad in (float("inf"), float("nan"), 0, -1, "abc"):
            with self.assertRaises(ValueError):
                with terminal_ui.LIVENESS.harness_step("write", bad):
                    pass

    def test_no_seconds_uses_the_default_allowance(self):
        """None is the sentinel for "use the configured default", not an
        invalid allowance: a step opened without an explicit seconds gets
        the default, which is finite and positive. The same rule holds
        whichever door the allowance came in -- a non-finite or
        non-positive configured default is rejected before the step is
        published, never silently armed."""
        with terminal_ui.LIVENESS.harness_step("write"):
            self.assertGreater(terminal_ui.LIVENESS._step[1],
                               time.monotonic(),
                               "the default allowance opens a live deadline")

        for bad in (float("inf"), float("nan"), 0, -1):
            terminal_ui.LIVENESS.step_allowance = bad
            with self.assertRaises(ValueError):
                with terminal_ui.LIVENESS.harness_step("write"):
                    pass

    def test_the_step_is_cleaned_up_on_an_exception(self):
        """An exceptional exit still clears the marker and touches the
        clock: a step that raised must not leave the turn judged by an
        allowance that no longer exists."""
        with self.assertRaisesRegex(RuntimeError, "boom"):
            with terminal_ui.LIVENESS.harness_step("write"):
                raise RuntimeError("boom")

        self.assertIsNone(terminal_ui.LIVENESS._step)
        self.assertIsNone(terminal_ui.LIVENESS.overrun())
        self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)

    def test_nested_steps_do_not_lose_the_outer_allowance(self):
        """The last marker out wins: an inner step closing -- normally or
        by raising -- restores the outer step's own state instead of
        leaving the inner step's deadline standing."""
        with terminal_ui.LIVENESS.harness_step("authorize", 600, "t-outer"):
            with terminal_ui.LIVENESS.harness_step("write", 600, "t-inner"):
                self.assertIsNone(terminal_ui.LIVENESS.overrun())

            outer = terminal_ui.LIVENESS._step
            self.assertEqual(outer[0], "authorize")
            self.assertEqual(outer[2], "t-outer")
            self.assertGreater(outer[1], time.monotonic())

            with self.assertRaisesRegex(RuntimeError, "boom"):
                with terminal_ui.LIVENESS.harness_step("delete", 600):
                    raise RuntimeError("boom")

            self.assertEqual(terminal_ui.LIVENESS._step[0], "authorize")

        self.assertIsNone(terminal_ui.LIVENESS._step)
        self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)


class ReplayResultNotices(unittest.TestCase):
    """A replay's comparison against the recording reaches the console.

    The coding core reports the first divergence and an unavailable
    comparison as observer notices; before this the CLI's notice chain
    had no branch for them and dropped them silently. The line says
    where and of what kind -- and nothing else: no result, no argument,
    no fingerprint, however much the metadata carries.
    """

    def console(self, kind, metadata):
        out = io.StringIO()
        with redirect_stdout(out):
            terminal_ui.CliRuntimeObserver().notice(kind, metadata)
        return out.getvalue()

    def test_a_divergence_is_said_with_the_bounded_fields_alone(self):
        line = self.console("replay_result_divergence", {
            "category": "verdict", "position": 2, "tool": "patch",
            "call_id": "c-42",
            # Not displayed: only the four bounded fields above are.
            "result": "the secret result text", "arguments": '{"path": "/x"}'})

        self.assertIn("replay diverged at call 2", line)
        self.assertIn("verdict", line)
        self.assertIn("patch", line)
        self.assertIn("c-42", line)
        self.assertNotIn("secret result text", line)
        self.assertNotIn("/x", line)

    def test_an_unavailable_comparison_is_said_as_absence_of_proof(self):
        line = self.console("replay_result_unavailable", {
            "category": "content_unavailable", "position": 1,
            "tool": "read_file", "call_id": "c-1",
            "result": "a secret the line must never quote"})

        self.assertIn("comparison unavailable at call 1", line)
        self.assertIn("content_unavailable", line)
        self.assertIn("read_file", line)
        self.assertIn("no recorded result to check against", line)
        self.assertNotIn("a secret the line must never quote", line)

    def test_the_notices_count_as_life(self):
        for kind in ("replay_result_divergence", "replay_result_unavailable"):
            terminal_ui.LIVENESS.at = time.monotonic() - 60
            terminal_ui.CliRuntimeObserver().notice(kind, {
                "category": "verdict", "position": 1, "tool": "t",
                "call_id": "c"})

            self.assertLess(terminal_ui.LIVENESS.silent_for(), 1)


class TheHostCallbacks(unittest.TestCase):
    """The coding core's host ports -- the callbacks the core already calls
    -- run their work under a named harness step, so a slow one is the
    harness working, not the model hung."""

    def setUp(self):
        # A standard temporary directory, not the checkout: the ports
        # resolve and write through the session's workspace, and a test
        # must never touch the tree it runs from.
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = self.tmp.name
        Path(self.root, "a.txt").write_text("alpha\n")
        self.records = []
        self.allowance = terminal_ui.LIVENESS.step_allowance
        self.threshold = terminal_ui.TURN_LIVENESS_SECONDS

        workspace = patch.object(session_workspace, "WORKSPACE",
                                 Workspace.from_path(self.root))
        workspace.start()
        self.addCleanup(workspace.stop)

        mode = patch.object(session_workspace, "EXECUTION_MODE",
                            ExecutionMode.AUTO)
        mode.start()
        self.addCleanup(mode.stop)

    def tearDown(self):
        terminal_ui.LIVENESS.step_allowance = self.allowance
        terminal_ui.TURN_LIVENESS_SECONDS = self.threshold

    def host(self):
        context = SimpleNamespace(
            task_id="task_step", cancellation=NEVER_CANCELLED, work_phase=None,
            checkpoint_manager=None, checkpoint=None, role="main",
            read_only=False, advisory=False, standard_binding=None,
            execution_core="coding", conversation=[],
            dropped_tool_results=frozenset(),
            working_state=SimpleNamespace(objective="edit a.txt"))

        return tool_routing.coding_host(context, {}, self.records.append)

    def observed(self, call):
        """Run `call`, recording the harness step in flight at its end."""
        seen = []
        real = terminal_ui.LIVENESS.harness_step

        def spy(name, seconds=None, task_id=None):
            context = real(name, seconds, task_id)
            seen.append(name)

            return context

        with patch.object(terminal_ui.LIVENESS, "harness_step", spy):
            with redirect_stdout(io.StringIO()):
                result = call()

        return result, seen

    def test_authorization_runs_under_a_named_step(self):
        result, seen = self.observed(
            lambda: self.host().authorize("read_file", {"path": "a.txt"}))

        self.assertIsNone(result)
        self.assertIn("authorize", seen)

    def test_write_runs_under_a_named_step(self):
        host = self.host()
        resolved, refusal = host.resolve_write("a.txt")
        self.assertIsNone(refusal)

        result, seen = self.observed(
            lambda: host.write_file(resolved, "beta\n", action="edit"))

        self.assertIsNone(result)
        self.assertIn("write", seen)
        self.assertEqual(Path(self.root, "a.txt").read_text(), "beta\n")

    def test_delete_runs_under_a_named_step(self):
        result, seen = self.observed(
            lambda: self.host().delete_file("a.txt", "cleanup"))

        self.assertIsNone(result)
        self.assertIn("delete", seen)
        self.assertFalse(Path(self.root, "a.txt").exists())

    def test_recorded_evidence_runs_under_a_named_step(self):
        record = ToolRecord(call_id="c1", name="write_file", arguments={},
                            result="ok", ok=True)
        _, seen = self.observed(lambda: self.host().after_tool(record))

        self.assertIn("recorded evidence", seen)
        self.assertEqual(self.records, [record])

    def test_a_slow_authorization_still_cancels_the_turn_by_its_name(self):
        """The marker is not a dead helper: the real `authorize` callback,
        stalled past its allowance under a live watchdog, is cancelled with
        the step named, the console says so, and the trace notice carries
        the task the step belonged to."""
        source = CancellationSource()
        host = self.host()
        terminal_ui.TURN_LIVENESS_SECONDS = 300
        terminal_ui.LIVENESS.step_allowance = 2
        emitted = []
        console = io.StringIO()

        def slow_authorize(ctx, name, arguments):
            time.sleep(6.5)
            return None

        with patch.object(tool_routing.TOOL_ROUTER, "authorize",
                          slow_authorize):
            with patch.object(terminal_ui, "trace_harness_overrun",
                              side_effect=lambda *a: emitted.append(a)):
                with redirect_stdout(console):
                    with terminal_ui.interruptible(source):
                        host.authorize("read_file", {"path": "a.txt"})

        self.assertTrue(source.token.is_cancelled)
        self.assertIn("harness step authorize overrun",
                      source.token.reason or "")
        self.assertNotIn("no sign of life", source.token.reason or "")
        self.assertIn("the harness's authorize has run for",
                      console.getvalue())
        self.assertEqual(emitted[0][0], "authorize")
        self.assertGreaterEqual(emitted[0][1], 2)
        self.assertEqual(emitted[0][2], "task_step")


if __name__ == "__main__":
    unittest.main()