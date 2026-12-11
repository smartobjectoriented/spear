"""The thinking profile a core call is sent with, and what the call measured.

The deployed llama.cpp (b12020) honours enable_thinking=false and
thinking_budget_tokens, and with timings_per_token reports on every chunk
how many tokens it has generated: these tests hold SPEAR to that wire
contract, with a scripted stream in place of the server.
"""

from __future__ import annotations

import dataclasses
import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from models import model_backend  # noqa: E402
from models.model_backend import (  # noqa: E402
    CANCELLED_WHILE_STREAMING, complete_raw_messages,
)
from models.thinking import ThinkingPolicy  # noqa: E402
from agent.integration.agent_context import RuntimeTerminalReason  # noqa: E402
from agent.integration.agent_runtime import AgentRuntime  # noqa: E402
from state.tracing import EventType, TraceEmitter  # noqa: E402
from tests.test_agent_loop import Host, call, turn  # noqa: E402
from tests.test_agent_runtime import MemoryRecorder, RecordingObserver, make_context  # noqa: E402
from tests.test_core_runtime import TOOLS, Backend, _Recording  # noqa: E402


def chunk(*, reasoning=None, content=None, tool=None, finish=None, n=None, usage=None,
          timings=None):
    extra = {}

    if n is not None or timings:
        extra["timings"] = dict(timings or {}, **({"predicted_n": n} if n is not None else {}))

    choices = []

    if reasoning or content or tool or finish:
        delta = SimpleNamespace(content=content, tool_calls=tool, model_extra={},
                                reasoning_content=reasoning)
        choices = [SimpleNamespace(delta=delta, finish_reason=finish)]

    return SimpleNamespace(choices=choices, usage=usage, model_extra=extra)


def tool_delta(name=None, arguments=None):
    return [SimpleNamespace(index=0, id="c1" if name else None,
                            function=SimpleNamespace(name=name, arguments=arguments))]


FINAL_TIMINGS = {"cache_n": 278, "prompt_n": 2, "prompt_ms": 76.6, "predicted_ms": 980.0,
                 "prompt_per_second": 26.1, "predicted_per_second": 48.9}


def usage(prompt, completion, cached=None):
    return SimpleNamespace(prompt_tokens=prompt, completion_tokens=completion,
                           prompt_tokens_details=SimpleNamespace(cached_tokens=cached))


class Stream:
    def __init__(self, chunks):
        self.chunks, self.closed, self.read = list(chunks), False, 0

    def __iter__(self):
        for item in self.chunks:
            if self.closed:
                return
            self.read += 1
            yield item

    def close(self):
        self.closed = True


class Client:
    def __init__(self, chunks):
        self.stream = Stream(chunks)
        self.requests = []
        self.chat = SimpleNamespace(completions=SimpleNamespace(create=self.create))

    def create(self, **kwargs):
        self.requests.append(kwargs)
        return self.stream


def reasoned_tool_call(budget_hit=False):
    """Ten reasoning tokens, a held-back end tag, then a six-token tool call."""
    chunks = [chunk(reasoning=f"r{index}", n=index) for index in range(1, 11)]
    chunks += [chunk(tool=tool_delta("terminal"), n=14),
               chunk(tool=tool_delta(arguments='{"command":"ls"}'), n=16),
               chunk(finish="tool_calls"),
               chunk(usage=usage(280, 18, 278), n=18, timings=FINAL_TIMINGS)]
    return chunks


def complete(chunks, **kwargs):
    client = Client(chunks)
    raw = complete_raw_messages(client, model="qwen3", messages=[{"role": "user",
                                                                  "content": "x"}],
                                tools=[{"type": "function"}], max_tokens=512, **kwargs)
    return raw, client


class Request(unittest.TestCase):
    def test_the_profile_goes_with_a_request_for_token_timings(self):
        _, client = complete(reasoned_tool_call(), thinking=ThinkingPolicy("bounded", 512))

        self.assertEqual({"thinking_budget_tokens": 512, "timings_per_token": True},
                         client.requests[0]["extra_body"])
        self.assertEqual(512, client.requests[0]["max_tokens"])

    def test_unrestricted_without_timings_is_hermes_request_unchanged(self):
        with mock.patch.dict(os.environ, {"SPEAR_TOKEN_TIMINGS": "0"}):
            _, client = complete(reasoned_tool_call())

        self.assertNotIn("extra_body", client.requests[0])
        self.assertNotIn("temperature", client.requests[0])


class Measured(unittest.TestCase):
    def test_tokens_are_counted_by_the_part_that_released_them(self):
        raw, _ = complete(reasoned_tool_call(), thinking=ThinkingPolicy("bounded", 512))
        metrics = raw.metrics

        self.assertEqual("terminal", raw.calls[0]["name"])
        self.assertEqual((10, 6, 0), (metrics["reasoning_tokens"], metrics["tool_call_tokens"],
                                      metrics["answer_tokens"]))
        self.assertEqual(18, metrics["generated_tokens"])
        self.assertEqual((280, 278, 2), (metrics["prompt_tokens"],
                                         metrics["cached_prompt_tokens"],
                                         metrics["prefill_tokens"]))
        self.assertEqual(48.9, metrics["generation_tokens_per_s"])
        self.assertEqual("tool_calls", metrics["finish_reason"])
        self.assertEqual([], metrics["unavailable"])
        self.assertIs(False, metrics["reasoning_budget_reached"])
        self.assertIsNotNone(metrics["ttft_ms"])

    def test_a_budget_the_reasoning_ran_into_is_reported(self):
        raw, _ = complete(reasoned_tool_call(), thinking=ThinkingPolicy("bounded", 11))

        self.assertIs(True, raw.metrics["reasoning_budget_reached"])

    def test_what_the_server_does_not_report_is_unavailable_never_estimated(self):
        plain = [chunk(reasoning="a long chain of thought " * 40),
                 chunk(content="The answer."), chunk(finish="stop"),
                 chunk(usage=usage(40, 300))]
        raw, _ = complete(plain)
        metrics = raw.metrics

        self.assertEqual(300, metrics["generated_tokens"])
        self.assertIsNone(metrics["reasoning_tokens"])
        self.assertIsNone(metrics["reasoning_budget_reached"])
        self.assertIn("reasoning_tokens", metrics["unavailable"])
        self.assertIn("prefill_ms", metrics["unavailable"])


class Cancelled(unittest.TestCase):
    def test_a_cancelled_call_closes_its_stream_at_the_next_chunk(self):
        seen = []
        raw, client = complete(reasoned_tool_call(),
                               stop=lambda: seen.append(1) or len(seen) > 3)

        self.assertTrue(client.stream.closed)
        self.assertEqual(3, client.stream.read - 1)
        self.assertEqual(CANCELLED_WHILE_STREAMING, raw.error)
        self.assertEqual((), raw.calls)
        self.assertTrue(raw.metrics["cancelled"])
        self.assertIsNone(raw.metrics["reasoning_tokens"])


class InTheTrace(unittest.TestCase):
    def run_turn(self, raw_turns):
        root = tempfile.mkdtemp()
        Path(root, "a.sh").write_text("#!/bin/sh\necho alpha\n")
        self.recorder, self.observer = MemoryRecorder(), RecordingObserver()
        context = make_context(Backend(raw_turns), rounds=10, actions=10,
                               trace=TraceEmitter(self.recorder), observer=self.observer)
        context.execution_core = "coding"
        context.tools = TOOLS
        context.project_root = root
        host = Host(root)
        context.coding_host = lambda ctx, cache, record: _Recording(host, record)
        return AgentRuntime().run(context)

    def test_every_core_call_is_a_measured_span_without_its_text(self):
        reached = dict(complete(reasoned_tool_call(), thinking=ThinkingPolicy("bounded", 11))[0]
                       .metrics)
        first = dataclasses.replace(turn("", call("a", "read_file", path="a.sh")),
                                    usage={"prompt_tokens": 280, "completion_tokens": 18},
                                    metrics=reached, reasoning="secret chain of thought")
        result = self.run_turn([first, turn("a.sh echoes alpha.")])
        finished = [event for event in self.recorder.events
                    if event.event_type == EventType.MODEL_CALL_FINISHED
                    and event.metadata.get("purpose") == "coding_core"]

        self.assertEqual(RuntimeTerminalReason.COMPLETED, result.terminal_reason)
        self.assertEqual(2, len(finished))
        self.assertEqual(10, finished[0].metadata["reasoning_tokens"])
        self.assertEqual(18, finished[0].output_tokens)
        self.assertEqual({"model_calls": 2, "generated_tokens": 18, "reasoning_tokens": 10,
                          "reasoning_budget_reached": 1},
                         dict(finished[1].metadata["task_totals"]))
        self.assertNotIn("secret", repr([event.to_dict() for event in self.recorder.events]))
        self.assertIn("reasoning_budget_reached",
                      [kind for kind, _ in getattr(self.observer, "notices", [])])

    def test_a_span_ends_in_the_session_it_started_in(self):
        recorder = MemoryRecorder()
        span = TraceEmitter(recorder).start_span(
            EventType.MODEL_CALL_STARTED, EventType.MODEL_CALL_FINISHED,
            EventType.MODEL_CALL_FAILED, "task", session_id="session_1")
        span.finish()

        self.assertEqual(["session_1", "session_1"],
                         [event.session_id for event in recorder.events])

    def test_a_stream_closed_on_cancellation_is_an_interruption(self):
        cut = model_backend.RawTurn("", (), None, error=CANCELLED_WHILE_STREAMING,
                                    metrics={"cancelled": True})
        result = self.run_turn([cut])

        self.assertEqual(RuntimeTerminalReason.INTERRUPTED, result.terminal_reason)


if __name__ == "__main__":
    unittest.main()
