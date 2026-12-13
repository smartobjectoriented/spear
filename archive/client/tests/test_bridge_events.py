"""spear.turn.finished: one event per submitted turn, from the bridge's state.

Deterministic at two levels: the tracker itself (no process), and the bridge
with the fake SPEAR session of test_chatgpt_bridge. The decisive case is a
turn that ends while nobody is calling: the reader thread sees the prompt,
and the sink is set with exactly one event.
"""

from __future__ import annotations

import json
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import bridge_events  # noqa: E402
from bridge import chatgpt_bridge as bridge_module  # noqa: E402
from tests.test_chatgpt_bridge import FAKE_CHAT  # noqa: E402


class TrackerTest(unittest.TestCase):
    """The tracker on its own: no process, no I/O, a fixed clock."""

    def setUp(self):
        self.got = []
        self.tracker = bridge_events.TurnTracker("s1", sink=self.got.append,
                                                 clock=lambda moment: "t")

    def test_a_turn_ending_at_its_prompt_is_idle(self):
        turn = self.tracker.start_turn()
        event = self.tracker.finish(bridge_events.OUTCOME_IDLE)

        self.assertEqual(1, turn)
        self.assertEqual("spear.turn.finished:s1:1", event["id"])
        self.assertEqual("s1", event["session"])
        self.assertEqual(1, event["turn"])
        self.assertEqual("idle", event["state"])
        self.assertEqual("idle", event["outcome"])
        self.assertEqual(1, len(self.tracker.events()))

    def test_a_second_turn_of_the_session_has_a_second_id(self):
        self.tracker.start_turn()
        first = self.tracker.finish(bridge_events.OUTCOME_IDLE)
        self.tracker.start_turn()
        second = self.tracker.finish(bridge_events.OUTCOME_IDLE)

        self.assertEqual("spear.turn.finished:s1:1", first["id"])
        self.assertEqual("spear.turn.finished:s1:2", second["id"])
        self.assertNotEqual(first["id"], second["id"])

    def test_an_end_without_a_turn_opens_nothing(self):
        self.assertIsNone(self.tracker.finish(bridge_events.OUTCOME_IDLE))
        self.assertEqual([], self.tracker.events())

    def test_the_same_end_twice_emits_once(self):
        self.tracker.start_turn()

        self.assertIsNotNone(self.tracker.finish(bridge_events.OUTCOME_IDLE))
        self.assertIsNone(self.tracker.finish(bridge_events.OUTCOME_IDLE))
        self.assertIsNone(self.tracker.finish(bridge_events.OUTCOME_EXITED))
        self.assertEqual(1, len(self.tracker.events()))

    def test_an_interrupted_turn_names_the_interrupt(self):
        self.tracker.start_turn()
        self.tracker.mark_interrupted()
        event = self.tracker.finish(bridge_events.OUTCOME_IDLE)

        self.assertEqual(bridge_events.OUTCOME_INTERRUPTED, event["outcome"])
        self.assertEqual("interrupted", event["state"])

    def test_an_exit_names_the_exit_with_the_bridge_state(self):
        self.tracker.start_turn()
        event = self.tracker.finish(bridge_events.OUTCOME_EXITED,
                                    state="exited (1)")

        self.assertEqual(bridge_events.OUTCOME_EXITED, event["outcome"])
        self.assertEqual("exited (1)", event["state"])

    def test_an_interrupt_marked_without_a_turn_marks_nothing(self):
        self.tracker.mark_interrupted()
        self.assertFalse(self.tracker.marked_interrupted)

    def test_an_unknown_outcome_opens_no_event(self):
        self.tracker.start_turn()

        self.assertIsNone(self.tracker.finish("validated"))
        self.assertEqual([], self.tracker.events())

    def test_the_payload_is_metadata_only(self):
        self.tracker.start_turn()
        event = self.tracker.finish(bridge_events.OUTCOME_IDLE)

        for key in event:
            self.assertIn(key, bridge_events.PAYLOAD_FIELDS)

        for key in ("message", "output", "console", "path", "secret", "reasoning"):
            self.assertNotIn(key, event)

        self.assertNotIn("task_id", event)

    def test_the_sink_gets_a_copy_the_journal_does_not_hang_on(self):
        self.tracker.start_turn()
        event = self.tracker.finish(bridge_events.OUTCOME_IDLE)

        self.assertEqual(event, self.got[0])
        self.got[0]["outcome"] = "mangled"
        self.assertEqual("idle", self.tracker.events()[0]["outcome"])

    def test_a_sick_sink_changes_nothing(self):
        def sink(event):
            raise RuntimeError("no delivery today")

        tracker = bridge_events.TurnTracker("s1", sink=sink)
        tracker.start_turn()

        self.assertIsNotNone(tracker.finish(bridge_events.OUTCOME_IDLE))
        self.assertEqual(1, len(tracker.events()))

    def test_the_journal_keeps_the_recent_events_and_forgets_the_old_ids(self):
        tracker = bridge_events.TurnTracker("s1", limit=4, clock=lambda moment: "t")

        for _ in range(6):
            tracker.start_turn()
            tracker.finish(bridge_events.OUTCOME_IDLE)

        events = tracker.events()

        self.assertEqual(4, len(events))
        self.assertEqual([3, 4, 5, 6], [event["turn"] for event in events])
        self.assertNotIn("spear.turn.finished:s1:1", tracker.known_ids())
        self.assertIn("spear.turn.finished:s1:6", tracker.known_ids())

    def test_an_event_id_never_leaves_twice(self):
        self.tracker.start_turn()
        self.tracker.finish(bridge_events.OUTCOME_IDLE)
        self.assertEqual({"spear.turn.finished:s1:1"}, self.tracker.known_ids())


# A turn that never comes back: the one prompt, then a message that is never
# answered by a prompt -- the fake blocks on stdin until it is interrupted or
# its session is stopped.

SILENT_CHAT = r'''
import sys
PROMPT = "\001\033[1m\002> \001\033[0m\002"
sys.stdout.write(PROMPT); sys.stdout.flush()
message = sys.stdin.readline().rstrip("\n")
print("working on:", message, flush=True)
while sys.stdin.readline():
    pass
'''


class BridgeEventsTest(unittest.TestCase):
    """The events on the real bridge, with the fake SPEAR session."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        self.work = base / "work"
        self.work.mkdir()
        self.state = base / "state"
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        self.events = []
        self.seen = threading.Event()
        self._extra = []
        self.bridge = bridge_module.Bridge(
            launcher=launcher, roots=[self.work], state_dir=self.state,
            log_root=self.state / "bridge" / "sessions",
            event_sink=self._sink)

    def tearDown(self):
        for bridge in self._extra:
            bridge.close()
        self.bridge.close()
        self.tmp.cleanup()

    def _silent_bridge(self):
        """A session whose turn never answers with a prompt: it runs until
        interrupted or stopped, so the end the bridge observes is the one
        that was meant, not a prompt the fake printed on its way out."""

        launcher = Path(self.tmp.name) / "silent-chat"
        launcher.write_text(f"#!{sys.executable}\n{SILENT_CHAT}")
        launcher.chmod(0o755)
        bridge = bridge_module.Bridge(
            launcher=launcher, roots=[self.work], state_dir=self.state,
            log_root=self.state / "bridge" / "sessions",
            event_sink=self._sink)
        self._extra.append(bridge)

        return bridge

    def _sink(self, event):
        self.events.append(event)
        self.seen.set()

    def start(self):
        started = self.bridge.call("start_session", {})
        self.assertEqual("idle", started["state"])
        return started["session"]

    def _await_events(self, count, timeout=10):
        """The sink runs on its own thread: wait for its copies to land."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and len(self.events) < count:
            time.sleep(0.01)
        if len(self.events) < count:
            raise AssertionError(f"{len(self.events)} events delivered, "
                                 f"wanted {count}")

    def test_startup_emits_nothing(self):
        self.start()

        self.assertEqual([], self.events)
        self.assertEqual([], self.bridge.events())

    def test_two_turns_each_end_with_one_event(self):
        session = self.start()
        self.bridge.call("send", {"session": session, "message": "one"})
        self.bridge.call("send", {"session": session, "message": "two"})
        self._await_events(2)

        self.assertEqual(2, len(self.events))
        self.assertEqual(
            ["spear.turn.finished:%s:1" % session,
             "spear.turn.finished:%s:2" % session],
            [event["id"] for event in self.events])
        self.assertEqual(["idle", "idle"],
                         [event["outcome"] for event in self.events])
        for event in self.events:
            self.assertIn(event["state"], ("idle", "interrupted", "exited"))
            self.assertNotIn("validated", event["state"])

    def test_a_finished_turn_reaches_the_sink_with_no_call_but_the_reader(self):
        """send(wait_seconds=0) returns while the turn runs; the prompt comes
        back on its own, and the sink is set by the reader thread, exactly
        once, with the turn's end -- nothing else is called."""

        session = self.start()
        self.bridge.call("send", {"session": session, "message": "solo",
                                  "wait_seconds": 0})
        self.assertTrue(self.seen.wait(10), "no event without a further call")

        self.assertEqual(1, len(self.events))
        event = self.events[0]
        self.assertEqual("spear.turn.finished:%s:1" % session, event["id"])
        self.assertEqual(1, event["turn"])
        self.assertEqual("idle", event["outcome"])
        self.assertEqual("idle", event["state"])

    def test_an_answer_sent_mid_turn_opens_no_event_of_its_own(self):
        session = self.start()
        self.bridge.call("send", {"session": session, "message": "ask",
                                  "wait_seconds": 1})
        self.bridge.call("send", {"session": session, "message": "y"})
        self._await_events(1)

        self.assertEqual(1, len(self.events))
        self.assertEqual("spear.turn.finished:%s:1" % session,
                         self.events[0]["id"])

    def test_duplicate_observations_of_the_same_end_emit_once(self):
        session = self.start()
        process = next(iter(self.bridge.sessions.values()))
        self.bridge.call("send", {"session": session, "message": "once"})

        for _ in range(3):
            process.observe()

        self._await_events(1)
        self.assertEqual(1, len(self.events))
        self.assertEqual(
            {"spear.turn.finished:%s:1" % session},
            process.tracker.known_ids())

    def test_a_stop_while_the_turn_runs_ends_it_exited(self):
        bridge = self._silent_bridge()
        started = bridge.call("start_session", {})
        self.assertEqual("idle", started["state"])
        session = started["session"]
        process = next(iter(bridge.sessions.values()))
        bridge.call("send", {"session": session, "message": "slow work",
                             "wait_seconds": 0})
        process.stop()
        self._await_events(1)

        self.assertEqual(1, len(self.events))
        event = self.events[0]
        self.assertEqual(bridge_events.OUTCOME_EXITED, event["outcome"])
        self.assertTrue(event["state"].startswith("exited"))

    def test_an_interrupted_turn_is_named_interrupted(self):
        bridge = self._silent_bridge()
        started = bridge.call("start_session", {})
        session = started["session"]
        process = next(iter(bridge.sessions.values()))
        bridge.call("send", {"session": session, "message": "slow work",
                             "wait_seconds": 0})
        process.interrupt()
        process.wait(5)
        self._await_events(1)

        self.assertEqual(1, len(self.events))
        event = self.events[0]
        self.assertEqual(bridge_events.OUTCOME_INTERRUPTED, event["outcome"])
        self.assertEqual("interrupted", event["state"])

    def test_the_bridge_keeps_the_events_a_consumer_will_read(self):
        session = self.start()
        self.bridge.call("send", {"session": session, "message": "one"})
        self._await_events(1)
        kept = self.bridge.events()

        self.assertEqual(1, len(kept))
        self.assertEqual(self.events[0], kept[0])
        kept[0]["outcome"] = "mangled"
        self.assertEqual("idle", self.events[0]["outcome"])

    def test_the_payload_carries_no_console_and_no_message(self):
        session = self.start()
        self.bridge.call("send", {"session": session, "message": "one"})
        self._await_events(1)
        payload = json.dumps(self.events[0])

        self.assertNotIn("got 1 line", payload)
        self.assertNotIn("one", payload.replace(self.events[0]["session"], ""))

    def test_two_sessions_get_their_own_ids(self):
        first = self.start()
        second = self.start()
        self.bridge.call("send", {"session": first, "message": "a"})
        self.bridge.call("send", {"session": second, "message": "b"})
        self._await_events(2)

        self.assertEqual(2, len(self.events))
        self.assertEqual({"spear.turn.finished:%s:1" % first,
                          "spear.turn.finished:%s:1" % second},
                         {event["id"] for event in self.events})
        self.assertEqual(first, self.events[0]["session"])
        self.assertEqual(second, self.events[1]["session"])


if __name__ == "__main__":
    unittest.main()
