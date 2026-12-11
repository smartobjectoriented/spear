import hashlib
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from state import session_replay
from models.model_backend import ModelToolCall, ModelTurn, RawTurn, StopReason
from state.session_replay import (RecordingBackend, ReplayBackend,
                                    ReplayConditionsError,
                                    EXHAUSTED_TEXT)


class FakeBackend:
    """A provider that answers from a script and counts what it was asked."""

    def __init__(self, turns, raw_turns=(), thinking=None,
                 context_window=None, response_cap=None):
        self.turns = list(turns)
        self.raw_turns = list(raw_turns)
        self.calls = 0
        self.raw_calls = 0
        self.model = "fake-model"
        self.thinking = thinking
        self.context_window = context_window
        self.response_cap = response_cap

    def discover_model_name(self):
        return self.model

    def complete(self, **kwargs):
        self.calls += 1

        return self.turns.pop(0)

    def complete_messages(self, messages, tools, **kwargs):
        self.raw_calls += 1

        return self.raw_turns.pop(0)


def tool_turn(call_id, name, **arguments):
    return ModelTurn("", (ModelToolCall(call_id, name, arguments),),
                     StopReason.TOOL_USE)


class RecordAndReplay(unittest.TestCase):
    """A live session recorded once, replayed for free afterwards."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")

    def record(self, turns):
        inner = FakeBackend(turns)
        backend = RecordingBackend(inner, self.path)

        for _ in turns:
            backend.complete(system="s", conversation=(), tools=(),
                             use_tools=True)

        return inner

    def test_a_recorded_session_replays_turn_for_turn(self):
        turns = [
            tool_turn("c1", "bash", command="pwd"),
            tool_turn("c2", "edit_file", path="a.c", old_text="x", new_text="y"),
            ModelTurn("done", (), StopReason.END_TURN),
        ]
        self.record(turns)
        replay = ReplayBackend(self.path)
        seen = [replay.complete(system="s", conversation=(), tools=(),
                                use_tools=True) for _ in range(3)]

        self.assertEqual([turn.text for turn in seen], ["", "", "done"])
        self.assertEqual([call.name for turn in seen for call in turn.tool_calls],
                         ["bash", "edit_file"])
        self.assertEqual(seen[1].tool_calls[0].arguments,
                         {"path": "a.c", "old_text": "x", "new_text": "y"})
        self.assertEqual([turn.stop_reason for turn in seen],
                         [StopReason.TOOL_USE, StopReason.TOOL_USE,
                          StopReason.END_TURN])

    def test_replaying_contacts_no_provider(self):
        """The point of the exercise: the slow half is not run at all."""
        self.record([ModelTurn("hello", (), StopReason.END_TURN)])
        replay = ReplayBackend(self.path)
        replay.complete(system="s", conversation=(), tools=(), use_tools=True)

        self.assertEqual(replay.discover_model_name(), "fake-model")

    def test_recording_is_written_as_the_session_goes(self):
        """An interrupted session still leaves what it got to."""
        inner = FakeBackend([ModelTurn("one", (), StopReason.END_TURN),
                             ModelTurn("two", (), StopReason.END_TURN)])
        backend = RecordingBackend(inner, self.path)
        backend.complete(system="s", conversation=(), tools=(), use_tools=True)
        written = [json.loads(line) for line in
                   Path(self.path).read_text().splitlines() if line.strip()]

        self.assertEqual(len(written), 2, "header plus the one turn so far")
        self.assertEqual(written[1]["text"], "one")

    def test_the_recording_running_out_ends_the_turn_rather_than_failing(self):
        """A harness change that adds a round is the case this must survive.

        A new redirect asks for a round the recorded session never had. That
        is the finding, not a crash: the turn ends carrying a marker the
        caller can see.
        """
        self.record([ModelTurn("only one", (), StopReason.END_TURN)])
        replay = ReplayBackend(self.path)
        replay.complete(system="s", conversation=(), tools=(), use_tools=True)
        extra = replay.complete(system="s", conversation=(), tools=(),
                                use_tools=True)

        self.assertTrue(replay.exhausted)
        self.assertEqual(extra.stop_reason, StopReason.END_TURN)
        self.assertEqual(extra.tool_calls, ())
        self.assertIn("recording ends here", extra.text)

    def test_replay_records_what_the_harness_offered_each_round(self):
        """What the harness DID is the thing under test, so it is observable."""
        self.record([tool_turn("c1", "bash", command="pwd"),
                     ModelTurn("done", (), StopReason.END_TURN)])
        replay = ReplayBackend(self.path)
        replay.complete(system="s", conversation=(), tools=(), use_tools=True)
        replay.complete(system="s", conversation=(), tools=(), use_tools=False)

        self.assertEqual([call["use_tools"] for call in replay.calls],
                         [True, False])


class RawTurnReplay(unittest.TestCase):
    """complete_messages recordings replay as RawTurns on their own cursor."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")

    def record_raw(self, raw_turns):
        inner = FakeBackend([], raw_turns)
        backend = RecordingBackend(inner, self.path)

        for _ in raw_turns:
            backend.complete_messages([], (), max_tokens=100)

        return inner

    def test_a_recorded_raw_turn_replays_field_for_field(self):
        recorded = RawTurn(
            "the answer",
            ({"id": "c1", "name": "bash", "arguments": '{"command": "pwd"}'},),
            "tool_use",
            usage={"prompt_tokens": 10, "completion_tokens": 5},
            metrics={"ttft_ms": 3},
        )
        self.record_raw([recorded])
        replay = ReplayBackend(self.path)
        seen = replay.complete_messages([], (), max_tokens=100)

        self.assertEqual(seen.text, "the answer")
        self.assertEqual(seen.calls, recorded.calls)
        self.assertEqual(seen.finish_reason, "tool_use")
        self.assertEqual(dict(seen.usage), {"prompt_tokens": 10,
                                            "completion_tokens": 5})
        self.assertEqual(dict(seen.metrics), {"ttft_ms": 3})

    def test_arguments_stay_the_original_json_text(self):
        """Raw JSON is kept verbatim: spacing and key order and all."""
        arguments = '{"path": "a.c",  "old_text": "x"}'
        self.record_raw([RawTurn("", ({"id": "c1", "name": "edit_file",
                                       "arguments": arguments},), "tool_use")])
        replay = ReplayBackend(self.path)
        seen = replay.complete_messages([], (), max_tokens=100)

        self.assertEqual(seen.calls[0]["arguments"], arguments)

    def test_raw_and_legacy_calls_draw_from_separate_sequences(self):
        """Interleaved side calls must not consume core entries, nor the
        other way round."""
        inner = FakeBackend(
            [ModelTurn("side one", (), StopReason.END_TURN),
             ModelTurn("side two", (), StopReason.END_TURN)],
            [RawTurn("core one", (), "end_turn"),
             RawTurn("core two", (), "end_turn")],
        )
        backend = RecordingBackend(inner, self.path)
        backend.complete(system="s", conversation=(), tools=(), use_tools=True)
        backend.complete_messages([], (), max_tokens=100)
        backend.complete(system="s", conversation=(), tools=(), use_tools=True)
        backend.complete_messages([], (), max_tokens=100)

        replay = ReplayBackend(self.path)
        self.assertEqual(len(replay.turns), 2)
        self.assertEqual(len(replay.raw_turns), 2)

        self.assertEqual(replay.complete(system="s", conversation=(),
                                         tools=(), use_tools=True).text,
                         "side one")
        self.assertEqual(replay.complete_messages([], (), max_tokens=100).text,
                         "core one")
        self.assertEqual(replay.complete(system="s", conversation=(),
                                         tools=(), use_tools=True).text,
                         "side two")
        self.assertEqual(replay.complete_messages([], (), max_tokens=100).text,
                         "core two")
        self.assertTrue(replay.exhausted)
        self.assertTrue(replay.raw_exhausted)

    def test_raw_exhaustion_ends_the_turn_with_the_marker(self):
        self.record_raw([RawTurn("only one", (), "end_turn")])
        replay = ReplayBackend(self.path)
        replay.complete_messages([], (), max_tokens=100)
        extra = replay.complete_messages([], (), max_tokens=100)

        self.assertTrue(replay.raw_exhausted)
        self.assertEqual(extra.calls, ())
        self.assertEqual(extra.text, EXHAUSTED_TEXT)

    def test_legacy_exhaustion_is_unchanged_and_independent(self):
        """The core sequence running out must not touch the side sequence."""
        inner = FakeBackend([ModelTurn("only side", (), StopReason.END_TURN)],
                            [RawTurn("core one", (), "end_turn")])
        backend = RecordingBackend(inner, self.path)
        backend.complete(system="s", conversation=(), tools=(), use_tools=True)
        backend.complete_messages([], (), max_tokens=100)

        replay = ReplayBackend(self.path)
        replay.complete(system="s", conversation=(), tools=(), use_tools=True)
        extra = replay.complete(system="s", conversation=(), tools=(),
                                use_tools=True)

        self.assertTrue(replay.exhausted)
        self.assertFalse(replay.raw_exhausted)
        self.assertEqual(extra.text, EXHAUSTED_TEXT)
        self.assertEqual(replay.complete_messages([], (), max_tokens=100).text,
                         "core one")

    def test_replaying_raw_turns_feeds_on_token_like_complete(self):
        self.record_raw([RawTurn("", (), "tool_use"),
                         RawTurn("wordy", (), "end_turn")])
        replay = ReplayBackend(self.path)
        ticks = []

        replay.complete_messages([], (), max_tokens=100,
                                 on_token=lambda: ticks.append(None))
        self.assertEqual(ticks, [], "empty text is not fed to the spinner")

        replay.complete_messages([], (), max_tokens=100,
                                 on_token=lambda: ticks.append(None))
        self.assertEqual(ticks, [None])


class Wiring(unittest.TestCase):
    """Which backend the environment selects."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")
        RecordingBackend(FakeBackend([]), self.path)

    def test_no_environment_leaves_the_backend_alone(self):
        inner = FakeBackend([])

        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop(session_replay.RECORD_ENV, None)
            os.environ.pop(session_replay.REPLAY_ENV, None)

            self.assertIs(session_replay.wrap(inner), inner)

    def test_replay_wins_over_record(self):
        """Asked for both, recording a replay would overwrite the recording."""
        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path,
                                     session_replay.RECORD_ENV: self.path}):
            self.assertIsInstance(session_replay.wrap(FakeBackend([])),
                                  ReplayBackend)

    def test_recording_wraps_without_replacing(self):
        inner = FakeBackend([ModelTurn("x", (), StopReason.END_TURN)])
        other = str(Path(self.dir.name) / "other.jsonl")

        with patch.dict(os.environ, {session_replay.RECORD_ENV: other}):
            os.environ.pop(session_replay.REPLAY_ENV, None)
            wrapped = session_replay.wrap(inner)

        self.assertIsInstance(wrapped, RecordingBackend)
        self.assertIs(wrapped.inner, inner)


CONDITIONS = {
    "context_window": 262144,
    "response_cap": 7782,
    "thinking_profile": "bounded",
    "thinking_budget": 4096,
}


def write_jsonl(path, lines):
    Path(path).write_text("".join(json.dumps(line) + "\n" for line in lines))


class HeaderConditions(unittest.TestCase):
    """The recording header carries the session's conditions, and replay
    runs under exactly those values."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")

    def test_the_header_round_trips_the_effective_conditions(self):
        from models.thinking import ThinkingPolicy

        inner = FakeBackend([], thinking=ThinkingPolicy("bounded", 4096),
                            context_window=262144, response_cap=7782)
        RecordingBackend(inner, self.path)
        header = json.loads(Path(self.path).read_text().splitlines()[0])

        self.assertEqual(header["context_window"], 262144)
        self.assertEqual(header["response_cap"], 7782)
        self.assertEqual(header["thinking_profile"], "bounded")
        self.assertEqual(header["thinking_budget"], 4096)

        replay = ReplayBackend(self.path)
        self.assertEqual(replay.conditions, CONDITIONS)

    def test_the_backend_supplies_the_conditions_it_runs_under(self):
        """The header states what the session actually ran with, not the
        defaults it would have liked to: the values come off the backend."""
        from models.thinking import ThinkingPolicy

        inner = FakeBackend([], thinking=ThinkingPolicy("off"),
                            context_window=131072)
        RecordingBackend(inner, self.path)
        replay = ReplayBackend(self.path)

        self.assertEqual(replay.conditions["context_window"], 131072)
        self.assertEqual(replay.conditions["thinking_profile"], "off")
        self.assertIsNone(replay.conditions["thinking_budget"])

    def test_a_replay_starts_under_the_recorded_conditions(self):
        """Applied at open, before any provider is touched: the planning
        window (CTX_LIMIT, from which the context computation derives) and
        its environment variable carry the recording's values, while the
        process-wide per-call cap and its variable are left exactly as they
        were -- the cap is read off the replay instance, never applied
        globally."""
        from cli import model_io
        from agent.integration import agent_core_turn

        write_jsonl(self.path, [
            {"kind": "header", "model": "fake-model", **CONDITIONS},
        ])
        saved = (model_io.CTX_LIMIT, model_io.CTX_SOURCE,
                 agent_core_turn.RESPONSE_MAX_TOKENS,
                 dict(os.environ))
        self.addCleanup(lambda: (
            setattr(model_io, "CTX_LIMIT", saved[0]),
            setattr(model_io, "CTX_SOURCE", saved[1]),
            setattr(agent_core_turn, "RESPONSE_MAX_TOKENS", saved[2]),
            os.environ.clear(), os.environ.update(saved[3])))

        model_io.CTX_LIMIT, model_io.CTX_SOURCE = 32768, "default"
        agent_core_turn.RESPONSE_MAX_TOKENS = 49152
        os.environ.pop("SPEAR_CTX", None)
        os.environ.pop("SPEAR_RESPONSE_MAX_TOKENS", None)

        replay = ReplayBackend(self.path)
        self.assertTrue(replay.apply_runtime_conditions())

        self.assertEqual(model_io.CTX_LIMIT, 262144)
        self.assertEqual(os.environ.get("SPEAR_CTX"), "262144")

        # The cap lives on the instance, not in the process.
        self.assertEqual(replay.response_cap, 7782)
        self.assertEqual(agent_core_turn.RESPONSE_MAX_TOKENS, 49152)
        self.assertIsNone(os.environ.get("SPEAR_RESPONSE_MAX_TOKENS"))

    def test_a_legacy_non_coding_recording_still_opens(self):
        """A recording with no conditions at all is a legacy session: it
        opens as before and changes nothing about the process."""
        from cli import model_io
        from agent.integration import agent_core_turn

        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
            {"text": "hi", "tool_calls": [], "stop_reason": "end_turn"},
        ])
        saved = (model_io.CTX_LIMIT, model_io.CTX_SOURCE,
                 agent_core_turn.RESPONSE_MAX_TOKENS)
        self.addCleanup(lambda: (
            setattr(model_io, "CTX_LIMIT", saved[0]),
            setattr(model_io, "CTX_SOURCE", saved[1]),
            setattr(agent_core_turn, "RESPONSE_MAX_TOKENS", saved[2])))

        replay = ReplayBackend(self.path)
        self.assertEqual(replay.conditions, {})
        self.assertFalse(replay.apply_runtime_conditions())
        self.assertEqual(model_io.CTX_LIMIT, saved[0])
        self.assertEqual(agent_core_turn.RESPONSE_MAX_TOKENS, saved[2])
        self.assertEqual(replay.complete(system="s", conversation=(),
                                         tools=(), use_tools=True).text, "hi")

    def test_a_coding_replay_without_conditions_is_refused(self):
        """Missing conditions stop the start with a usable error, never a
        silent fallback to the default window."""
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
            {"text": "hi", "tool_calls": [], "stop_reason": "end_turn"},
        ])

        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path},
                        clear=False):
            os.environ.pop(session_replay.REPLAY_CONDITIONS_ENV, None)

            with self.assertRaises(ReplayConditionsError) as caught:
                session_replay.wrap(None, coding=True)

        self.assertIn(session_replay.REPLAY_CONDITIONS_ENV, str(caught.exception))

        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path}):
            backend = session_replay.wrap(None)

        self.assertIsInstance(backend, ReplayBackend)

    def test_a_coding_replay_with_invalid_conditions_is_refused(self):
        broken = dict(CONDITIONS, context_window=-1)
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model", **broken},
        ])

        with self.assertRaises(ReplayConditionsError):
            ReplayBackend(self.path)

        partial = {key: value for key, value in CONDITIONS.items()
                   if key != "thinking_budget"}
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model", **partial},
        ])

        with self.assertRaises(ReplayConditionsError):
            ReplayBackend(self.path)

        bounded_without_budget = dict(CONDITIONS, thinking_budget=None)
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model", **bounded_without_budget},
        ])

        with self.assertRaises(ReplayConditionsError):
            ReplayBackend(self.path)

    def test_an_explicit_override_validates_without_rewriting_the_source(self):
        """The restatement is the only way an older coding recording runs:
        validated, applied, and the JSONL on disk is untouched."""
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
            {"kind": "raw_turn", "text": "core", "calls": [],
             "finish_reason": "end_turn"},
        ])
        before = Path(self.path).read_bytes()

        with patch.dict(os.environ, {
                session_replay.REPLAY_ENV: self.path,
                session_replay.REPLAY_CONDITIONS_ENV: json.dumps(CONDITIONS)}):
            backend = session_replay.wrap(None, coding=True)

        self.assertIsInstance(backend, ReplayBackend)
        self.assertEqual(backend.conditions, CONDITIONS)
        self.assertEqual(Path(self.path).read_bytes(), before,
                         "the source recording is never rewritten")
        self.assertEqual(backend.complete_messages([], (), max_tokens=100).text,
                         "core")

        for bad in ("not json", "[]", '{"context_window": 100}',
                    json.dumps(dict(CONDITIONS, window=1)),
                    json.dumps(dict(CONDITIONS, thinking_profile="nope")),
                    json.dumps(dict(CONDITIONS, thinking_budget=None)),
                    json.dumps(dict(CONDITIONS, thinking_profile="off")),
                    json.dumps(dict(CONDITIONS, context_window=True)),
                    json.dumps(dict(CONDITIONS, response_cap=2048.7)),
                    json.dumps(dict(CONDITIONS, response_cap=True))):
            with self.subTest(value=bad):
                with patch.dict(os.environ, {
                        session_replay.REPLAY_CONDITIONS_ENV: bad}):
                    with self.assertRaises(ReplayConditionsError):
                        session_replay.conditions_from_env()

    def test_a_restatement_completes_but_never_contradicts(self):
        """The explicit mechanism fills in a record that states no
        conditions. On a record that already states validated ones it may
        repeat them, but it may not replace them: a contradicting cap is
        refused and the recording's conditions stand."""
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model", **CONDITIONS},
            {"kind": "raw_turn", "text": "core", "calls": [],
             "finish_reason": "end_turn"},
        ])

        replay = ReplayBackend(self.path,
                               conditions=dict(CONDITIONS))
        self.assertEqual(replay.conditions, CONDITIONS,
                         "repeating the recorded conditions is accepted")

        with self.assertRaises(ReplayConditionsError) as caught:
            ReplayBackend(self.path,
                          conditions=dict(CONDITIONS, response_cap=4096))

        self.assertIn("contradict", str(caught.exception))

        # The fill-in path still works: an older coding record with no
        # conditions at all accepts its explicit set.
        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
            {"kind": "raw_turn", "text": "core", "calls": [],
             "finish_reason": "end_turn"},
        ])

        replay = ReplayBackend(self.path, conditions=dict(CONDITIONS))
        self.assertEqual(replay.conditions, CONDITIONS)

    def test_token_counts_refuse_bools_and_fractions(self):
        """A bool is not a token count and 2048.7 said it wrong: both are
        invalid in the header and in the restatement."""
        write_jsonl(self.path, [
            {"kind": "header", "model": "m",
             **dict(CONDITIONS, context_window=True)},
        ])
        with self.assertRaises(ReplayConditionsError):
            ReplayBackend(self.path)

        write_jsonl(self.path, [
            {"kind": "header", "model": "m",
             **dict(CONDITIONS, response_cap=2048.7)},
        ])
        with self.assertRaises(ReplayConditionsError):
            ReplayBackend(self.path)

        for bad in (json.dumps(dict(CONDITIONS, context_window=2048.7)),
                    json.dumps(dict(CONDITIONS, response_cap=False))):
            with self.subTest(value=bad):
                with patch.dict(os.environ, {
                        session_replay.REPLAY_CONDITIONS_ENV: bad}):
                    with self.assertRaises(ReplayConditionsError):
                        session_replay.conditions_from_env()

    def test_the_header_starts_incomplete_then_carries_the_full_set(self):
        """The window is resolved before the first call: the header is
        completed in place, and once a turn is recorded the file is
        append-only -- a late call keeps the header it already has."""
        from models.thinking import ThinkingPolicy

        inner = FakeBackend([ModelTurn("one", (), StopReason.END_TURN),
                             ModelTurn("two", (), StopReason.END_TURN)],
                            thinking=ThinkingPolicy("bounded", 4096))
        backend = RecordingBackend(inner, self.path)
        header = json.loads(Path(self.path).read_text().splitlines()[0])
        self.assertNotIn("context_window", header,
                         "no window at open: no conditions are stated")

        backend.note_context_window(262144)
        lines = Path(self.path).read_text().splitlines()
        header = json.loads(lines[0])
        replay = ReplayBackend(self.path)

        self.assertEqual(header["context_window"], 262144)
        self.assertEqual(replay.conditions["context_window"], 262144)

        backend.complete(system="s", conversation=(), tools=(), use_tools=True)
        backend.note_context_window(131072)
        after = Path(self.path).read_text().splitlines()

        self.assertEqual(after, lines + [after[-1]],
                         "the turn was appended and nothing was rewritten")
        self.assertEqual(json.loads(after[0])["context_window"], 262144,
                         "a late call never restates a header that stands")

    def test_the_restated_conditions_reach_the_runtime_too(self):
        from cli import model_io
        from agent.integration import agent_core_turn

        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
        ])
        saved = (model_io.CTX_LIMIT, model_io.CTX_SOURCE,
                 agent_core_turn.RESPONSE_MAX_TOKENS,
                 dict(os.environ))
        self.addCleanup(lambda: (
            setattr(model_io, "CTX_LIMIT", saved[0]),
            setattr(model_io, "CTX_SOURCE", saved[1]),
            setattr(agent_core_turn, "RESPONSE_MAX_TOKENS", saved[2]),
            os.environ.clear(), os.environ.update(saved[3])))

        with patch.dict(os.environ, {
                session_replay.REPLAY_ENV: self.path,
                session_replay.REPLAY_CONDITIONS_ENV: json.dumps(CONDITIONS)}):
            backend = session_replay.wrap(None, coding=True)

        self.assertTrue(backend.apply_runtime_conditions())
        self.assertEqual(model_io.CTX_LIMIT, 262144)

        # The restated cap reaches the runtime on the instance only: the
        # process-wide default and its variable keep their prior values.
        self.assertEqual(backend.response_cap, CONDITIONS["response_cap"])
        self.assertEqual(agent_core_turn.RESPONSE_MAX_TOKENS, saved[2])
        self.assertEqual(os.environ.get("SPEAR_RESPONSE_MAX_TOKENS"),
                         saved[3].get("SPEAR_RESPONSE_MAX_TOKENS"))

    def test_the_replay_exposes_the_validated_policy_the_runtime_uses(self):
        """The banner and the call path read thinking off the backend, so
        the replay hands back the same ThinkingPolicy contract, and the
        header's cap stays available alongside it."""
        from models.thinking import ThinkingPolicy

        write_jsonl(self.path, [
            {"kind": "header", "model": "m", **CONDITIONS},
        ])
        replay = ReplayBackend(self.path)
        policy = replay.thinking

        self.assertEqual(policy, ThinkingPolicy("bounded", 4096))
        self.assertEqual(replay.response_cap, CONDITIONS["response_cap"])
        self.assertIn("4096", replay.thinking_label)

        write_jsonl(self.path, [{"kind": "header", "model": "old-model"}])
        legacy = ReplayBackend(self.path)
        self.assertIsNone(legacy.thinking)
        self.assertIsNone(legacy.thinking_label)


class ProviderIsNeverConstructed(unittest.TestCase):
    """create_model_backend with a replay in the environment must not touch
    a provider: the backend classes themselves fail if constructed."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")
        from cli import model_io
        from agent.integration import agent_core_turn

        saved = (model_io.CTX_LIMIT, model_io.CTX_SOURCE,
                 agent_core_turn.RESPONSE_MAX_TOKENS,
                 dict(os.environ))
        self.addCleanup(lambda: (
            setattr(model_io, "CTX_LIMIT", saved[0]),
            setattr(model_io, "CTX_SOURCE", saved[1]),
            setattr(agent_core_turn, "RESPONSE_MAX_TOKENS", saved[2]),
            os.environ.clear(), os.environ.update(saved[3])))
        os.environ.pop("SPEAR_CTX", None)
        os.environ.pop("SPEAR_RESPONSE_MAX_TOKENS", None)
        os.environ.pop(session_replay.REPLAY_CONDITIONS_ENV, None)

    def _guard_providers(self):
        """Provider constructors that fail the test if called."""
        def refuse(*args, **kwargs):
            raise AssertionError(
                "a replay must never construct a provider backend")

        from cli import model_io

        return (patch.object(model_io, "AnthropicBackend", refuse),
                patch.object(model_io, "OpenAICompatibleBackend", refuse))

    def test_a_valid_coding_replay_starts_without_a_provider(self):
        from cli import model_io

        write_jsonl(self.path, [
            {"kind": "header", "model": "m", **CONDITIONS},
            {"kind": "raw_turn", "text": "core", "calls": [],
             "finish_reason": "end_turn"},
        ])

        guards = self._guard_providers()
        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path}):
            for guard in guards:
                guard.start()
                self.addCleanup(guard.stop)

            backend, provider = model_io.create_model_backend([])

        self.assertIsInstance(backend, ReplayBackend)
        self.assertEqual(backend.conditions, CONDITIONS)
        self.assertEqual(model_io.CTX_LIMIT, 262144)
        self.assertEqual(backend.complete_messages([], (), max_tokens=100).text,
                         "core")

    def test_a_coding_replay_without_conditions_is_refused_without_a_provider(
            self):
        from cli import model_io

        write_jsonl(self.path, [
            {"kind": "header", "model": "m"},
            {"kind": "raw_turn", "text": "core", "calls": [],
             "finish_reason": "end_turn"},
        ])

        guards = self._guard_providers()
        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path}):
            for guard in guards:
                guard.start()
                self.addCleanup(guard.stop)

            with self.assertRaises(ReplayConditionsError) as caught:
                model_io.create_model_backend([])

        self.assertIn(session_replay.REPLAY_CONDITIONS_ENV, str(caught.exception))

    def test_a_legacy_non_coding_replay_opens_without_a_provider(self):
        """A recording with only legacy turns and no conditions is an
        ordinary session: it opens, and changes nothing about the process."""
        from cli import model_io

        write_jsonl(self.path, [
            {"kind": "header", "model": "old-model"},
            {"text": "hi", "tool_calls": [], "stop_reason": "end_turn"},
        ])

        guards = self._guard_providers()
        with patch.dict(os.environ, {session_replay.REPLAY_ENV: self.path}):
            for guard in guards:
                guard.start()
                self.addCleanup(guard.stop)

            backend, provider = model_io.create_model_backend([])

        self.assertIsInstance(backend, ReplayBackend)
        self.assertEqual(backend.conditions, {})
        self.assertEqual(backend.complete(system="s", conversation=(),
                                          tools=(), use_tools=True).text, "hi")


class TheOperatorFlags(unittest.TestCase):
    """Recording and replay were reachable only by someone who already knew
    the environment variables existed."""

    def parse(self, argv):
        import os
        import sys
        from unittest.mock import patch

        sys.argv = ["rag_chat", "--safe"]
        from cli import chat_settings

        with patch.dict(os.environ, {}, clear=False):
            os.environ.pop(session_replay.RECORD_ENV, None)
            os.environ.pop(session_replay.REPLAY_ENV, None)
            rest = chat_settings.apply_env_options(list(argv))

            return (os.environ.get(session_replay.RECORD_ENV),
                    os.environ.get(session_replay.REPLAY_ENV), rest)

    def test_record_and_replay_are_command_line_options(self):
        record, replay, rest = self.parse(
            ["--record", "/tmp/a.jsonl", "--replay", "/tmp/b.jsonl", "--auto"])

        self.assertEqual(record, "/tmp/a.jsonl")
        self.assertEqual(replay, "/tmp/b.jsonl")
        self.assertEqual(rest, ["--auto"], "the flags are consumed")

    def test_they_are_named_in_the_help(self):
        import sys

        sys.argv = ["rag_chat", "--safe"]
        from cli import startup_banner

        for flag in ("--record", "--replay"):
            with self.subTest(flag=flag):
                self.assertIn(flag, startup_banner.HELP_TEXT)


class CodingReplayRunsOnTheRealEmitter(unittest.TestCase):
    """A coding replay runs the real coding path end to end, on the real
    emitter: the core is handed the recording's window, the recording's
    validated cap is what actually reaches the backend under an ambient
    configuration that differs from it, and the spans say replayed -- with
    the provider's timings labelled as recorded, a local span duration of
    their own, and not one word of prompt or reasoning in the trace."""

    TEXT = "Recorded answer text must not leak into the trace"
    REASONING = "Recorded reasoning text must not leak into the trace"
    SECRET = "unrecognised-file-field-must-not-enter-the-trace"

    # The recording's own measurements, distinct from anything the replay
    # could measure, plus one field the harness does not know.
    METRICS = {
        "ttft_ms": 1234.0,
        "prefill_ms": 45.0,
        "generation_ms": 4321.0,
        "wall_ms": 9999.0,
        "started": "2020-01-01T00:00:00Z",
        "ended": "2020-01-01T00:00:10Z",
        "prompt_tokens_per_s": 11.5,
        "generation_tokens_per_s": 22.5,
        "generated_tokens": 77,
        "reasoning_tokens": 13,
        "unrecognised_field": SECRET,
    }

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")

        from agent.integration import agent_core_turn

        self.saved_cap = agent_core_turn.RESPONSE_MAX_TOKENS
        self.addCleanup(
            setattr, agent_core_turn, "RESPONSE_MAX_TOKENS", self.saved_cap)

        write_jsonl(self.path, [
            {"kind": "header", "model": "fake-model", **CONDITIONS},
            {"kind": "raw_turn", "text": self.TEXT, "calls": [],
             "finish_reason": "stop", "reasoning": self.REASONING,
             "usage": {"prompt_tokens": 100, "completion_tokens": 50},
             "metrics": dict(self.METRICS)},
        ])

    def run_replay(self):
        from unittest.mock import patch as mock_patch

        from agent import loop as core_loop
        from models.model_backend import ToolDefinition
        from agent.integration import agent_core_turn
        from agent.integration.agent_runtime import AgentRuntime
        from state.tracing import TraceEmitter
        from tests.test_agent_loop import Host
        from tests.test_agent_runtime import make_context

        replay = ReplayBackend(self.path)
        root = tempfile.mkdtemp()

        events = []

        class CapturingRecorder:
            def record(self, event):
                events.append(event.to_dict())

        context = make_context(
            replay, rounds=4, actions=4,
            trace=TraceEmitter(CapturingRecorder()), context_limit=4096)
        context.execution_core = "coding"
        context.tools = tuple(
            ToolDefinition(name, name, {"type": "object"})
            for name in ("read_file", "patch", "terminal"))
        context.project_root = root
        context.coding_host = lambda ctx, cache, record: Host(root)

        # An ambient configuration that differs from the recording's: the
        # process-wide cap and the settled window are both not what a
        # replay may run under.
        agent_core_turn.RESPONSE_MAX_TOKENS = 30000

        core_calls, sent_caps = [], []
        original_run = core_loop.run
        original_complete = replay.complete_messages

        def spy_run(**kwargs):
            core_calls.append(kwargs)
            return original_run(**kwargs)

        def spy_complete(messages, tools, **kwargs):
            sent_caps.append(kwargs.get("max_tokens"))
            return original_complete(messages, tools, **kwargs)

        with mock_patch.object(core_loop, "run", spy_run):
            replay.complete_messages = spy_complete
            result = AgentRuntime().run(context)

        return result, events, core_calls, sent_caps

    def test_the_recording_s_its_own_conditions_and_marks_its_spans(self):
        result, events, core_calls, sent_caps = self.run_replay()

        # The window and the cap are the instance's, not the ambient ones.
        self.assertEqual(len(core_calls), 1)
        self.assertEqual(core_calls[0]["context_window"], CONDITIONS["context_window"])
        self.assertNotEqual(core_calls[0]["context_window"], 4096)
        self.assertTrue(sent_caps, "the backend was called")
        self.assertTrue(all(cap == CONDITIONS["response_cap"] for cap in sent_caps),
                        f"caps sent to complete_messages: {sent_caps}")

        # RawTurn output survives the replay untouched.
        self.assertIn(self.TEXT, result.final_response)

        starts = [event for event in events
                  if event["event_type"] == "model_call_started"]
        finishes = [event for event in events
                    if event["event_type"] == "model_call_finished"]
        self.assertTrue(starts)
        self.assertEqual(len(starts), len(finishes))

        for started in starts:
            metadata = started["metadata"]
            self.assertTrue(metadata.get("replayed"))
            self.assertEqual(metadata.get("max_tokens"), CONDITIONS["response_cap"])

        finished = finishes[0]["metadata"]
        self.assertTrue(finished.get("replayed"))

        # The provider's timings and throughput enter under one name that
        # says they were recorded, and under no other.
        recorded = finished.get("recorded_provider_metrics") or {}
        for field in ("ttft_ms", "prefill_ms", "generation_ms", "wall_ms",
                      "started", "ended", "prompt_tokens_per_s",
                      "generation_tokens_per_s"):
            self.assertEqual(recorded.get(field), self.METRICS[field],
                             f"{field} must be recorded under its own name")

        for event in starts + finishes:
            for name in ("ttft_ms", "prefill_ms", "generation_ms", "wall_ms",
                         "started", "ended", "prompt_tokens_per_s",
                         "generation_tokens_per_s"):
                self.assertNotIn(name, event["metadata"],
                                 f"{name} leaked to the span's top level")

        # The span's own duration is measured here, distinct from the
        # recording's timings.
        for event in finishes:
            self.assertIsNotNone(event.get("duration_ms"))
            self.assertLess(event["duration_ms"], self.METRICS["wall_ms"])

        # The usage the recording states rides the span it describes.
        self.assertEqual(finishes[0].get("input_tokens"), 100)
        self.assertEqual(finishes[0].get("output_tokens"), 50)

        # Nothing of the file that is not a harness measurement reaches the
        # trace: no prompt, no reasoning, no unrecognised field.
        blob = json.dumps(events, ensure_ascii=False)
        self.assertNotIn(self.TEXT, blob)
        self.assertNotIn(self.REASONING, blob)
        self.assertNotIn("unrecognised_field", blob)
        self.assertNotIn(self.SECRET, blob)


KEY = "synthetic-operator-verification-key"


class ToolResultExpectations(unittest.TestCase):
    """What a recording keeps of what its calls produced: identity and
    structured verdict only, and content comparable through one keyed
    reference -- and only when the operator supplied the key."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")

    def item(self, **overrides):
        fields = {"call_id": "c1", "name": "read_file", "result": "alpha\n",
                  "ok": True, "refused": False, "exit_code": None}
        fields.update(overrides)

        return SimpleNamespace(**fields)

    def lines(self):
        return [json.loads(line) for line in
                Path(self.path).read_text().splitlines() if line.strip()]

    def expected_row(self, call_id, name, result, **verdict):
        verdict.setdefault("ok", True)
        verdict.setdefault("refused", False)
        verdict.setdefault("exit_code", None)

        return {"call_id": call_id, "name": name, **verdict,
                session_replay.CONTENT_FIELD:
                    session_replay.result_content(result, KEY)}

    def test_a_recorded_expectation_keeps_no_text_no_arguments_no_secret(self):
        secret = "synthetic-unnamed-secret-must-not-enter-the-recording"
        session_replay.record_tool_result_line(self.path,
                                               self.item(result=secret), key=KEY)
        line = self.lines()[0]
        blob = json.dumps(line)

        self.assertEqual(line["kind"], "tool_result")
        self.assertEqual(line["call_id"], "c1")
        self.assertEqual(line["name"], "read_file")

        # No result text, no argument, no unkeyed fingerprint, no key:
        # the only content evidence is the bounded keyed reference.
        for forbidden in (secret, "alpha", hashlib.sha256(secret.encode()).hexdigest(),
                          "arguments", "result_text", "result_sha256", KEY):
            self.assertNotIn(forbidden, blob)

        self.assertEqual(line[session_replay.CONTENT_FIELD],
                         session_replay.result_content(secret, KEY))
        self.assertEqual(len(line[session_replay.CONTENT_FIELD]),
                         session_replay.CONTENT_CHARS)

    def test_without_a_key_no_reference_is_recorded_at_all(self):
        """An unkeyed SHA-256 of a result is an offline-verifiable claim
        about it; the recording never carries one."""
        self.assertIsNone(session_replay.result_content("anything", None))
        self.assertIsNone(session_replay.result_content("anything", ""))

        session_replay.record_tool_result_line(self.path, self.item())
        line = self.lines()[0]

        self.assertNotIn(session_replay.CONTENT_FIELD, line)
        self.assertEqual(line["name"], "read_file")
        self.assertTrue(line["ok"])

    def test_agreement_needs_structure_and_content(self):
        comparison = session_replay.ResultComparison(
            [self.expected_row("c1", "read_file", "alpha\n")], key=KEY)

        self.assertIsNone(comparison.check(self.item(result="alpha\n")))
        report = comparison.report()

        self.assertTrue(report["agreement"])
        self.assertEqual(report["content_checked"], 1)
        self.assertEqual(report["divergences"], [])

    def test_the_first_divergence_is_evidence_and_the_replay_goes_on(self):
        comparison = session_replay.ResultComparison(
            [self.expected_row("c1", "read_file", "alpha\n"),
             self.expected_row("c2", "patch", "edited")], key=KEY)
        secret = "the-divergent-result-must-not-enter-the-report"

        first = comparison.check(self.item(result=secret))
        self.assertEqual(first["category"], "content")
        self.assertEqual(first["position"], 0)

        # The series continues after the divergence: the second call is
        # still checked, and the report carries the first only.
        self.assertIsNone(comparison.check(
            self.item(call_id="c2", name="patch", result="edited")))
        report = comparison.report()

        self.assertFalse(report["agreement"])
        self.assertEqual(report["first_divergence"], first)
        self.assertEqual(len(report["divergences"]), 1)
        self.assertNotIn(secret, json.dumps(report, ensure_ascii=False))

    def test_a_refusal_diverges_on_the_verdict_without_a_key(self):
        """The structural verdicts stay comparable with no key at all."""
        rows = [{"call_id": "c1", "name": "patch", "ok": False,
                 "refused": True, "exit_code": None}]
        comparison = session_replay.ResultComparison(rows, key=None)

        evidence = comparison.check(self.item(name="patch", ok=True,
                                              result="edited"))

        self.assertEqual(evidence["category"], "verdict")
        self.assertEqual(evidence["position"], 0)
        self.assertTrue(evidence["expected"]["refused"])
        self.assertFalse(evidence["observed"]["refused"])
        self.assertNotIn("result", json.dumps(evidence))

    def test_an_identity_change_diverges(self):
        comparison = session_replay.ResultComparison(
            [self.expected_row("c1", "read_file", "alpha\n")], key=KEY)

        evidence = comparison.check(self.item(name="patch", result="alpha\n"))

        self.assertEqual(evidence["category"], "identity")
        self.assertEqual(evidence["name"], "patch")

    def test_an_old_recording_without_references_reports_unavailability(self):
        """The historical case: a recording that holds no comparable
        reference must say the content could not be evaluated, and the
        absence of proof is never counted as a match."""
        write_jsonl(self.path, [
            {"kind": "header", "model": "m", **CONDITIONS},
            {"kind": "tool_result", "call_id": "c1", "name": "read_file",
             "ok": True, "refused": False, "exit_code": None},
        ])

        with patch.dict(os.environ, {session_replay.RESULT_KEY_ENV: ""},
                        clear=False):
            os.environ.pop(session_replay.RESULT_KEY_ENV, None)
            replay = ReplayBackend(self.path)

        self.assertIsNone(replay.comparison.key)

        evidence = replay.comparison.check(self.item())
        self.assertEqual(evidence["category"], "content_unavailable")

        # Once per category: a second call beyond the expectations says so
        # once as well, and neither absence looks like a second finding.
        self.assertEqual(
            replay.comparison.check(self.item())["category"], "no_expectation")
        self.assertEqual(len(replay.comparison.notices), 2)

        report = replay.result_report
        self.assertFalse(report["agreement"])
        self.assertEqual(report["content_unavailable"]["category"],
                         "content_unavailable")
        self.assertEqual(report["checked"], 2)

    def test_a_partially_checked_series_is_not_agreement(self):
        comparison = session_replay.ResultComparison(
            [self.expected_row("c1", "read_file", "alpha\n"),
             self.expected_row("c2", "patch", "edited")], key=KEY)

        self.assertIsNone(comparison.check(self.item(result="alpha\n")))
        report = comparison.report()

        self.assertFalse(report["agreement"])
        self.assertEqual(report["checked"], 1)
        self.assertEqual(report["expected"], 2)

    def test_a_reference_without_a_key_is_not_a_match(self):
        comparison = session_replay.ResultComparison(
            [self.expected_row("c1", "read_file", "alpha\n")], key=None)

        evidence = comparison.check(self.item(result="alpha\n"))

        self.assertEqual(evidence["category"], "content_unavailable")
        self.assertFalse(comparison.report()["agreement"])

    def test_a_recording_without_any_expectation_says_so(self):
        comparison = session_replay.ResultComparison(key=KEY)

        evidence = comparison.check(self.item())

        self.assertEqual(evidence["category"], "no_expectation")
        self.assertFalse(comparison.report()["agreement"])


class _Attached:
    """A host with the runtime's record callback attached: after_tool is
    where the dispatcher reports every call, and the callback is the only
    way a result reaches the comparison."""

    def __init__(self, host, record):
        self._host, self._record = host, record
        self.workspace_root = host.workspace_root

    def __getattr__(self, name):
        return getattr(self._host, name)

    def after_tool(self, item):
        self._host.after_tool(item)
        self._record(item)


class TheRealCoreRoundTripsToolResults(unittest.TestCase):
    """The short roundtrip on the real coding path: recorded once under a
    key through the real host, replayed on the real path under the
    recording's own window and cap, with the side call kept beside the
    core sequence. The comparison answers with evidence -- agreement when
    structure and content all matched, the first divergence once when it
    did not, and the turn carries on either way."""

    KEY = "roundtrip-verification-key"
    SIDE_TEXT = "a side call the core never consumes"
    FINAL = "Roundtrip answer text"

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = str(Path(self.dir.name) / "run.jsonl")
        self.root = tempfile.mkdtemp()
        self.addCleanup(lambda: shutil.rmtree(self.root, ignore_errors=True))
        Path(self.root, "note.txt").write_text("alpha\n")

        from agent.integration import agent_core_turn

        # An ambient cap that differs from the recording's: the replay must
        # run under the instance's, as the emitter test already proves for
        # one turn -- here across a whole session with tool results.
        self.saved_cap = agent_core_turn.RESPONSE_MAX_TOKENS
        self.addCleanup(
            setattr, agent_core_turn, "RESPONSE_MAX_TOKENS", self.saved_cap)
        agent_core_turn.RESPONSE_MAX_TOKENS = 30000

    def raw_recording(self):
        return [
            RawTurn("", ({"id": "c1", "name": "read_file",
                          "arguments": '{"path": "note.txt"}'},), "tool_calls"),
            RawTurn("", ({"id": "c2", "name": "patch",
                          "arguments": json.dumps(
                              {"path": "note.txt", "old_string": "alpha",
                               "new_string": "beta"})},), "tool_calls"),
            RawTurn(self.FINAL, (), "stop"),
        ]

    def recording_inner(self):
        from models.thinking import ThinkingPolicy

        return FakeBackend(
            [ModelTurn(self.SIDE_TEXT, (), StopReason.END_TURN)],
            raw_turns=self.raw_recording(),
            thinking=ThinkingPolicy("bounded", 4096),
            context_window=CONDITIONS["context_window"],
            response_cap=CONDITIONS["response_cap"])

    def run_core(self, backend, host):
        """One real coding run: real emitter, real host, real core loop."""
        from agent import loop as core_loop
        from models.model_backend import ToolDefinition
        from agent.integration.agent_runtime import AgentRuntime
        from state.tracing import TraceEmitter
        from tests.test_agent_runtime import RecordingObserver, make_context

        notices = []

        class Capturing(RecordingObserver):
            def notice(self, name, payload):
                notices.append((name, dict(payload)))

        events = []

        class CapturingRecorder:
            def record(self, event):
                events.append(event.to_dict())

        context = make_context(backend, rounds=4, actions=4,
                               observer=Capturing(), context_limit=4096,
                               trace=TraceEmitter(CapturingRecorder()))
        context.execution_core = "coding"
        context.tools = tuple(
            ToolDefinition(name, name, {"type": "object"})
            for name in ("read_file", "patch", "terminal"))
        context.project_root = self.root
        context.coding_host = lambda ctx, cache, record: _Attached(host, record)

        core_calls, caps = [], []
        original_run = core_loop.run
        original_complete = backend.complete_messages

        def spy_run(**kwargs):
            core_calls.append(kwargs)

            return original_run(**kwargs)

        def spy_complete(messages, tools, **kwargs):
            caps.append(kwargs.get("max_tokens"))

            return original_complete(messages, tools, **kwargs)

        with patch.object(core_loop, "run", spy_run):
            backend.complete_messages = spy_complete
            result = AgentRuntime().run(context)

        return result, core_calls, caps, notices, events

    def record_pass(self, host):
        from tests.test_agent_loop import Host

        with patch.dict(os.environ, {session_replay.RESULT_KEY_ENV: self.KEY},
                        clear=False):
            os.environ.pop(session_replay.REPLAY_ENV, None)
            backend = RecordingBackend(self.recording_inner(), self.path)

            # One side call, recorded beside the core sequence.
            backend.complete(system="s", conversation=(), tools=(),
                             use_tools=True)
            return self.run_core(backend, host or Host(self.root))

    def replay_pass(self, host=None, key=None):
        from tests.test_agent_loop import Host

        env = {session_replay.RESULT_KEY_ENV: key} if key is not None else {}

        with patch.dict(os.environ, env, clear=False):
            if key is None:
                os.environ.pop(session_replay.RESULT_KEY_ENV, None)

            os.environ.pop(session_replay.REPLAY_CONDITIONS_ENV, None)
            backend = ReplayBackend(self.path)
            outcome = self.run_core(backend, host or Host(self.root))

        return *outcome, backend

    def test_two_tools_a_side_call_and_the_final_answer_round_trip(self):
        recorded, core_calls, caps, notices, _ = self.record_pass(None)

        self.assertIn(self.FINAL, recorded.final_response)

        # Back to the initial state: the same root and the same absolute
        # paths, so the replay's results are the ones the recording
        # fingerprinted under the key.
        Path(self.root, "note.txt").write_text("alpha\n")

        replayed, replay_calls, replay_caps, replay_notices, _, replay = \
            self.replay_pass(key=self.KEY)
        report = replay.result_report

        self.assertEqual(report["expected"], 2)
        self.assertEqual(report["checked"], 2)
        self.assertEqual(report["content_checked"], 2)
        self.assertEqual(report["divergences"], [])
        self.assertTrue(report["agreement"],
                        f"report: {report}")

        # The core finished for real, under the recording's reason.
        from agent.integration.agent_context import RuntimeTerminalReason

        self.assertEqual(replayed.terminal_reason,
                         RuntimeTerminalReason.COMPLETED)
        self.assertIn(self.FINAL, replayed.final_response)

        # Same window and cap as the recording: the instance's, never the
        # ambient ones.
        self.assertEqual(len(replay_calls), 1)
        self.assertEqual(replay_calls[0]["context_window"],
                         CONDITIONS["context_window"])
        self.assertTrue(replay_caps)
        self.assertTrue(all(cap == CONDITIONS["response_cap"]
                            for cap in replay_caps),
                        f"caps sent to complete_messages: {replay_caps}")

        # The side call was never consumed by the core: it still answers.
        self.assertEqual(len(replay.turns), 1)
        self.assertEqual(replay.complete(system="s", conversation=(),
                                         tools=(), use_tools=True).text,
                         self.SIDE_TEXT)

        # Agreement leaves no replay finding to report.
        self.assertEqual([name for name, _ in replay_notices
                          if name.startswith("replay_result")], [])

        # And nothing of the results entered the trace.
        blob = json.dumps(replay_notices, ensure_ascii=False)
        self.assertNotIn("alpha", blob)

    def test_a_refusal_diverges_once_and_the_replay_carries_on(self):
        from tests.test_agent_loop import Host

        # Recorded with the host refusing the patch: the expectation holds
        # a refusal the replay's host will not produce.
        self.record_pass(Host(self.root, refuse={"patch"}))
        Path(self.root, "note.txt").write_text("alpha\n")

        replayed, _, _, notices, _, replay = self.replay_pass(key=self.KEY)

        divergences = [payload for name, payload in notices
                       if name == "replay_result_divergence"]
        self.assertEqual(len(divergences), 1, "the first divergence, once")
        self.assertEqual(set(divergences[0]),
                         {"category", "position", "tool", "call_id"})
        self.assertEqual(divergences[0]["category"], "verdict")
        self.assertEqual(divergences[0]["tool"], "patch")

        # The host's verdicts stand and the turn went on to its answer.
        self.assertIn(self.FINAL, replayed.final_response)

        report = replay.result_report
        self.assertFalse(report["agreement"])
        self.assertEqual(report["first_divergence"]["category"], "verdict")
        self.assertEqual(len(report["divergences"]), 1)

    def test_a_keyless_replay_of_a_keyed_recording_claims_nothing(self):
        self.record_pass(None)
        Path(self.root, "note.txt").write_text("alpha\n")

        replayed, _, _, notices, _, replay = self.replay_pass(key=None)

        unavailable = [payload for name, payload in notices
                       if name == "replay_result_unavailable"]
        self.assertEqual(len(unavailable), 1)
        self.assertEqual(unavailable[0]["category"], "content_unavailable")

        report = replay.result_report
        self.assertFalse(report["agreement"])
        self.assertEqual(report["content_unavailable"]["category"],
                         "content_unavailable")
        self.assertEqual(report["divergences"], [],
                         "structure agreed: that is all that is claimed")
        self.assertIn(self.FINAL, replayed.final_response)


class InertHost:
    """A host the dispatch seam never reaches: it cannot touch a file, a
    shell or the network, and it captures nothing itself. The dispatch
    stub (see HistoricalStructuralReplay) is the capture point; this is
    the second line of defence if anything ever bypasses the seam."""

    def __init__(self, root):
        self.workspace_root = root
        self.collation_locale = None

    def authorize(self, name, arguments):
        return None

    def resolve_read(self, path):
        return None, "the inert host resolves nothing"

    resolve_write = resolve_workdir = resolve_read

    def write_file(self, path, content, *, action):
        return "the inert host writes nothing"

    def delete_file(self, path, reason):
        return "the inert host deletes nothing"

    def run_command(self, command, script, *, timeout, output_chars):
        from agent.host import CommandOutcome

        return CommandOutcome("denied", "the inert host runs no commands", 1)

    def after_tool(self, record):
        # Passive: the capture happens at the dispatch seam, never here.
        # This exists so an adapter can forward the runtime's record
        # callback through the inert host without a second capture.
        pass


class HistoricalStructuralReplay(unittest.TestCase):
    """SE-08D: a historical structural replay of a recorded coding session.

    The recording is the immutable SE-05 benchmark transcript: 23 core
    turns, 0 tool_result lines, 34 recorded tool calls. The real coding
    core (AgentRuntime + agent_core_turn + agent.loop) runs over it under
    the recording's restated historical conditions -- context window
    262144, response cap 49152, bounded thinking at 4096 -- through a
    ReplayBackend and a host that cannot execute anything: the dispatch
    seam is stubbed to capture (tool name, parsed arguments) in memory and
    hand back an inert synthetic ToolRecord, and the host behind it refuses
    every resolve, write, delete and command. No recorded path, command or
    side effect may run; nothing of the arguments, results, prompts or
    reasoning may be printed or persisted. The comparison is structural
    only: the recording holds no tool_result lines, so content is reported
    unavailable and never agreement.
    """

    RECORDING = "/state/bench/se05-b4096.turns.jsonl"
    CRITERION_CALLS = 20
    INERT_RESULT = "{\"success\": true, \"inert\": true}"

    # The recording's own historical conditions, restated because its
    # header predates the condition fields. Not the current session's.
    HISTORICAL_CONDITIONS = {
        "context_window": 262144,
        "response_cap": 49152,
        "thinking_profile": "bounded",
        "thinking_budget": 4096,
    }

    @classmethod
    def setUpClass(cls):
        # The recording is read-only data outside the workspace: a run
        # whose sandbox does not expose it skips, naming the path and the
        # reason, rather than failing against an absent file.
        if not Path(cls.RECORDING).is_file():
            raise unittest.SkipTest(
                f"recording not visible from this process: {cls.RECORDING} "
                f"(it is read-only data outside the workspace; run with the "
                f"path accessible)")

    def inert_execute(self, host, state, call_id, name, arguments, available):
        """The dispatch seam, replaced: capture the call, execute nothing.

        The loop deduplicates identical calls before it ever reaches the
        seam, so every dispatch that arrives here is a call to capture.
        """
        from agent.host import ToolRecord

        self.captures.append((name, dict(arguments)))

        record = ToolRecord(call_id, name, dict(arguments), self.INERT_RESULT,
                            True)
        host.after_tool(record)

        return self.INERT_RESULT, record

    def test_twenty_recorded_calls_are_captured_in_order_with_no_execution(self):
        import io
        from contextlib import redirect_stdout

        from agent import dispatch
        from models.model_backend import ToolDefinition
        from agent.integration.agent_runtime import AgentRuntime
        from state.tracing import TraceEmitter
        from tests.test_agent_runtime import RecordingObserver, make_context

        self.captures = []
        self.host = InertHost("")

        # The recording is immutable: its bytes must not change.
        before = Path(self.RECORDING).read_bytes()

        conditions = dict(self.HISTORICAL_CONDITIONS)
        notes = []

        class CapturingObserver(RecordingObserver):
            def notice(self, name, payload):
                notes.append((name, dict(payload)))

        events = []

        class CapturingRecorder:
            def record(self, event):
                events.append(event.to_dict())

        out = io.StringIO()

        # The recording's own reasoning texts and call arguments, read
        # once into memory, for the leak checks below only. Never printed,
        # never written anywhere.
        expected, reasonings = [], []

        with open(self.RECORDING, "r", encoding="utf-8") as handle:
            for line in handle:
                line = line.strip()

                if not line:
                    continue

                raw = json.loads(line)

                if raw.get("kind") != "raw_turn":
                    continue

                if raw.get("reasoning"):
                    reasonings.append(raw["reasoning"])

                for call in raw.get("calls") or ():
                    arguments = json.loads(call.get("arguments") or "{}")

                    if not isinstance(arguments, dict):
                        arguments = {}

                    expected.append((call["name"], arguments))

        self.assertEqual(
            len(expected), 34,
            f"the recording holds {len(expected)} calls, the task says 34")

        with tempfile.TemporaryDirectory() as root:
            env = {session_replay.REPLAY_ENV: self.RECORDING,
                   session_replay.REPLAY_CONDITIONS_ENV: json.dumps(conditions)}

            with patch.dict(os.environ, env, clear=False):
                os.environ.pop(session_replay.RESULT_KEY_ENV, None)
                backend = session_replay.wrap(None, coding=True)

                self.assertIsInstance(backend, ReplayBackend)
                self.assertEqual(backend.conditions, conditions)

                context = make_context(
                    backend, rounds=40, actions=40,
                    observer=CapturingObserver(), context_limit=4096,
                    trace=TraceEmitter(CapturingRecorder()))
                context.execution_core = "coding"
                context.tools = tuple(
                    ToolDefinition(name, name, {"type": "object"})
                    for name in ("read_file", "search_files",
                                 "write_file", "terminal"))
                context.project_root = root

                # The smallest adapter: the real host object is inert and
                # captures nothing itself; the runtime's record callback is
                # attached through the same wrapper the roundtrip fixture
                # uses, so the comparison sees every result.
                context.coding_host = (
                    lambda ctx, cache, record:
                        _Attached(self.host, record))

                # The dispatch seam is the only path to the handlers: with
                # it stubbed, no handler -- and no filesystem, shell or
                # network effect -- can run. The real core loop, emitter
                # and runtime all run for real.
                with patch.object(dispatch, "execute", self.inert_execute):
                    with redirect_stdout(out):
                        AgentRuntime().run(context)

        self.assertEqual(Path(self.RECORDING).read_bytes(), before,
                         "the recording is immutable")

        # --- the structural criterion: at least the first 20 recorded
        # calls captured, in order, name and arguments equal in memory.
        self.assertGreaterEqual(
            len(self.captures), self.CRITERION_CALLS,
            f"captured {len(self.captures)} calls, the criterion is "
            f"{self.CRITERION_CALLS}")

        mismatch = None

        for position in range(min(self.CRITERION_CALLS, len(expected))):
            observed_name, observed_args = self.captures[position]
            recorded_name, recorded_args = expected[position]

            if observed_name != recorded_name:
                mismatch = {"position": position, "category": "identity"}
                break

            if observed_args != recorded_args:
                mismatch = {"position": position, "category": "arguments"}
                break

        # Position and category only: never a value, never an argument.
        self.assertIsNone(
            mismatch,
            f"first structural divergence at position "
            f"{mismatch['position']} ({mismatch['category']})"
            if mismatch else "no divergence in the first 20 calls")

        # --- the content pass: the recording holds no tool_result lines,
        # so the comparison can only say it could not compare.
        report = backend.result_report

        self.assertEqual(report["expected"], 0,
                         "the recording holds no result expectations")
        self.assertEqual(report["checked"], len(self.captures))
        self.assertEqual(report["divergences"], [])
        self.assertEqual(report["content_checked"], 0)
        self.assertIsNotNone(report["content_unavailable"])
        self.assertIn(report["content_unavailable"]["category"],
                      ("content_unavailable", "no_expectation"))
        self.assertFalse(
            report["agreement"],
            "unavailable content is never agreement")

        # --- nothing of the session's content was printed or traced.
        # The recorded argument structures and reasoning, rendered, must
        # appear in neither the trace events nor what the replay printed.
        surfaces = [json.dumps(events, ensure_ascii=False), out.getvalue()]
        rendered_arguments = sorted({
            json.dumps(arguments, ensure_ascii=False)
            for _, arguments in expected
            if json.dumps(arguments, ensure_ascii=False)
            not in ("{}", '{"path": "."}')})

        for surface in surfaces:
            for rendered in rendered_arguments:
                self.assertNotIn(rendered, surface,
                                 "a recorded argument structure entered the "
                                 "trace or stdout")

            for reasoning in reasonings:
                if reasoning.strip():
                    self.assertNotIn(reasoning, surface,
                                     "recorded reasoning entered the trace "
                                     "or stdout")

        # The trace says replayed and carries no reasoning.
        starts = [event for event in events
                  if event["event_type"] == "model_call_started"]

        self.assertTrue(starts)

        for started in starts:
            self.assertTrue(started["metadata"].get("replayed"))

        for name, payload in notes:
            self.assertNotIn("result", json.dumps(payload))

        # A structural summary only: counts, and the first divergence's
        # position and category when there is one. Never a value.
        first = (f"position {mismatch['position']} category "
                 f"{mismatch['category']}" if mismatch else "none")
        print(f"SE-08D structural replay: captured {len(self.captures)} of "
              f"{len(expected)} recorded calls over "
              f"{backend.raw_index} core turns; first divergence: "
              f"{first}; content: "
              f"{report['content_unavailable']['category']}; agreement: "
              f"{report['agreement']}")


if __name__ == "__main__":
    unittest.main()
