"""Implementation turns, run by the agent core and recorded by SPEAR."""

from __future__ import annotations

import os
import subprocess
from dataclasses import replace
from typing import Any

from runtime.cancellation import OperationCancelled
from runtime.failure_policy import FailureKind
from runtime.session_store import SessionEventType
import json

from models.model_backend import (
    CANCELLED_WHILE_STREAMING, ConversationMessage, ModelToolCall, ModelTurn, StopReason, TextBlock, ToolResultBlock,
    ToolUseBlock,
)
from runtime.tracing import EventStatus, EventType, new_action_id
from harness.tool_router import ToolResultEnvelope, ToolResultStatus
from harness.tool_registry import COMMAND_TOOLS
from harness import refusal_breaker, repeat_breaker
from runtime.working_state import StateEventType, TerminalStatus
from runtime.agent_context import AgentContext, AgentResult, RuntimeTerminalReason
from runtime.agent_verification import project_build_runs


# The most one model response may generate, reasoning included. It stays
# below the core's reservation, which a degenerate response -- one tool call
# whose arguments repeat until the limit -- used to run to. Reasoning counts
# against it: on long kernel and libc traces the model thinks for more than
# 16384 tokens, and every such turn was cut before it acted or answered. A
# response cut here ends as truncated, which the core retries and reports.
RESPONSE_MAX_TOKENS = int(os.environ.get("SPEAR_RESPONSE_MAX_TOKENS", "49152"))


def _core_envelope(record) -> ToolResultEnvelope:
    """An agent-core call as SPEAR's working state and evidence record it."""
    status = (ToolResultStatus.DENIED if record.refused
              else ToolResultStatus.TIMEOUT if record.timed_out
              else ToolResultStatus.OK if record.ok else ToolResultStatus.FAILED)
    text = record.result or ""

    return ToolResultEnvelope(
        record.call_id, new_action_id(record.name), record.name, record.ok, status,
        text, text, "command" if record.name in COMMAND_TOOLS else "file",
        0.0, len(text.encode("utf-8", "replace")), exit_code=record.exit_code,
        mutation=bool(record.changed_paths), affected_paths=tuple(record.changed_paths),
        read_paths=tuple(record.read_paths),
        error_category=None if record.ok else status.value,
        error_summary=None if record.ok else text[:240])


def _core_history(conversation) -> tuple[list[dict], str]:
    """Earlier turns as plain {"role", "content"} messages, and the request."""
    turns = []

    for message in conversation:
        content = "".join(block.text for block in message.content
                          if isinstance(block, TextBlock)).strip()

        if content and message.role in ("user", "assistant"):
            turns.append({"role": message.role, "content": content})

    request = turns.pop()["content"] if turns and turns[-1]["role"] == "user" else ""

    return turns, request


_STOP_REASON = {
    "completed": RuntimeTerminalReason.COMPLETED,
    "iterations": RuntimeTerminalReason.ROUND_BUDGET_EXHAUSTED,
    "tool_budget": RuntimeTerminalReason.TOOL_BUDGET_EXHAUSTED,
    "context": RuntimeTerminalReason.BUDGET_EXHAUSTED,
    "halted": RuntimeTerminalReason.STALLED,
    "truncated": RuntimeTerminalReason.INVALID_TURN,
    "model_error": RuntimeTerminalReason.MODEL_FAILURE,
    "cancelled": RuntimeTerminalReason.INTERRUPTED,
}

#: How much of a failed validation's output a repair pass is given.
REPAIR_OUTPUT_CHARS = 2000


def _canonical_conversation(messages) -> tuple[str, list[ConversationMessage]]:
    """The core's OpenAI-format messages as the training recorder reads them:
    the system prompt, and the conversation in typed blocks, tool results
    grouped into the user message that carries them."""
    system, conversation = "", []

    def add(role, blocks):
        if conversation and conversation[-1].role == role == "user" \
                and all(isinstance(block, ToolResultBlock) for block in blocks) \
                and all(isinstance(block, ToolResultBlock) for block in conversation[-1].content):
            conversation[-1] = ConversationMessage("user", (*conversation[-1].content, *blocks))
        else:
            conversation.append(ConversationMessage(role, tuple(blocks)))

    for message in messages:
        role, content = message.get("role"), message.get("content")
        text = content if isinstance(content, str) else "".join(
            str(part.get("text", "")) for part in content or () if isinstance(part, dict))

        if role == "system":
            system = f"{system}\n\n{text}" if system else text
        elif role == "tool":
            add("user", [ToolResultBlock(str(message.get("tool_call_id", "")), text)])
        elif role == "assistant":
            blocks = [TextBlock(text)] if text else []

            for call in message.get("tool_calls") or ():
                function = call.get("function") or {}

                try:
                    arguments = json.loads(function.get("arguments") or "{}")
                except ValueError:
                    arguments = {"_raw": function.get("arguments")}

                blocks.append(ToolUseBlock(str(call.get("id", "")), str(function.get("name", "")),
                                           arguments if isinstance(arguments, dict)
                                           else {"_raw": arguments}))

            add("assistant", blocks)
        else:
            add("user", [TextBlock(text)])

    return system, conversation


def _model_turn(raw) -> ModelTurn:
    """A RawTurn in the shape the training recorder stores."""
    calls = []

    for call in raw.calls:
        try:
            arguments = json.loads(call.get("arguments") or "{}")
        except ValueError:
            arguments = {"_raw": call.get("arguments")}

        calls.append(ModelToolCall(str(call.get("id", "")), str(call.get("name", "")),
                                   arguments if isinstance(arguments, dict)
                                   else {"_raw": arguments}))

    stop = (StopReason.TOOL_USE if calls or raw.finish_reason == "tool_calls" else
            StopReason.MAX_TOKENS if raw.finish_reason == "length" else
            StopReason.ERROR if raw.error else StopReason.END_TURN)

    return ModelTurn(raw.text or "", tuple(calls), stop, raw.usage, raw.error)


def repairable_failure(context, reason, project, verdict, breaker):
    """The project validation that failed on the final state, if this turn may
    be given one repair pass for it; otherwise None.

    Only a standalone implementation turn that finished normally qualifies:
    a MIXED implementation pass belongs to the MIXED orchestrator, which owns
    its own repair and adjudication. A validation that did not run is not a
    failure, and a turn stopped by its budget, a refusal loop, a truncation or
    the operator is not resumed.
    """
    if getattr(context, "mixed_record", None) is not None:
        return None

    if reason != RuntimeTerminalReason.COMPLETED or breaker.tripped is not None \
            or context.cancellation.is_cancelled or verdict.state != "UNVERIFIED":
        return None

    from evidence import completion

    return next((run for run in project or ()
                 if run.status == completion.FAILED), None)


def repair_request(failed, epoch) -> str:
    """What a repair pass is told: the failed validation as SPEAR ran it."""
    origin = {"configured": "configured in projects.json",
              "probed": "probed from the tree"}.get(failed.origin, failed.origin or "unknown")
    output = (failed.evidence or "").strip()
    status = "non-zero"

    if output.endswith(")") and "(exit status " in output.splitlines()[-1]:
        status = output.splitlines()[-1].rsplit("(exit status ", 1)[1].rstrip(")")

    return (
        "The project's own validation failed on the current state of the tree, "
        "after your changes.\n\n"
        f"validation: {failed.validation_kind} ({origin})\n"
        f"command: {failed.command}\n"
        f"exit status: {status}\n"
        f"source epoch: {epoch}\n\n"
        "Output, bounded:\n"
        f"{output[-REPAIR_OUTPUT_CHARS:] or '(none)'}\n\n"
        "This is your one repair pass: fix what this output shows, then answer. "
        "The validation will be run again on the state you leave.")


def _generated_in(root):
    """Whether a changed path is a build's output rather than delivered source:
    the control plane's generated trees, or a path the project's git ignores.
    Tracked files are source whatever the ignore rules say."""
    import functools

    from evidence import completion

    @functools.lru_cache(maxsize=None)
    def generated(path):
        if completion.generated_path(path):
            return True

        try:
            done = subprocess.run(["git", "-C", root, "check-ignore", "-q", "--", path],
                                  capture_output=True, timeout=5)
        except (OSError, subprocess.SubprocessError):
            return False

        return done.returncode == 0

    return generated


def _relative_to(context):
    root = getattr(context, "project_root", "") or os.getcwd()

    def label(path):
        path = str(path)
        return os.path.relpath(path, root) if path.startswith(root.rstrip("/") + "/") else path

    return label




def _measured(context, span, raw, totals):
    """One core call into the trace, measured: never its text or reasoning."""
    metrics = dict(getattr(raw, "metrics", None) or {})
    usage = getattr(raw, "usage", None) or {}
    totals["model_calls"] += 1

    for name in ("generated_tokens", "reasoning_tokens"):
        totals[name] += metrics.get(name) or 0

    reached = metrics.get("reasoning_budget_reached")
    thinking = metrics.get("thinking") or {}
    totals["reasoning_budget_reached"] += bool(reached)
    metadata = dict(metrics, purpose="coding_core", task_totals=dict(totals),
                    tool_calls=len(raw.calls))

    if raw.error and not metrics.get("cancelled"):
        span.fail(raw.error, provider=context.provider, model=context.model,
                  metadata=metadata)
    else:
        span.finish(status=EventStatus.CANCELLED if metrics.get("cancelled") else EventStatus.OK,
                    input_tokens=usage.get("prompt_tokens"),
                    output_tokens=usage.get("completion_tokens"),
                    provider=context.provider, model=context.model, metadata=metadata)

    if reached:
        context.observer.notice("reasoning_budget_reached", {
            "budget": thinking.get("budget"), "finish_reason": raw.finish_reason,
            "tool_calls": len(raw.calls)})
    elif (thinking.get("profile") == "bounded" and metrics.get("reasoning_tokens") is not None
          and metrics["reasoning_tokens"] > thinking["budget"] + 1):
        context.observer.notice("reasoning_budget_not_enforced", {
            "budget": thinking.get("budget"), "reasoning_tokens": metrics["reasoning_tokens"]})

class CodingCoreMixin:
    """Implementation turns, run by the agent core (agent/)."""

    # ------------------------------------------------------------------
    # The agent core (agent/), for implementation turns.
    #
    # The core runs the turn: its prompt, its tools, its loop. This method
    # only connects it to SPEAR: it supplies the control plane as the
    # core's host, records every call into the working state, the evidence
    # and the canonical tool log, and gives the answer SPEAR's verdict.

    def _begin_core_turn(self, context: AgentContext, messages, tools_enabled):
        """Open the training turn for one model call of the core.

        The core calls the model itself, so its turns reached no recorder:
        from the core's arrival every implementation turn was stored as an
        episode with no turns, and nothing of it could become training data.
        """
        recorder = context.training_recorder

        if recorder is None:
            return None

        try:
            system, conversation = _canonical_conversation(messages)
            recorder.begin_model_turn(
                system=system, conversation=conversation, tools=context.tools,
                role=context.role,
                purpose="primary_agent" if context.role == "main" else context.role,
                mutation_generation=context.working_state.mutation_generation,
                tools_enabled=tools_enabled)
        except Exception as exc:
            context.observer.notice("training_capture_error", {
                "stage": "model_input", "error_category": type(exc).__name__})
            context.training_recorder = None
            return None

        return recorder

    def _run_core(self, context: AgentContext, *,
                  defer_completion: bool = False) -> AgentResult:
        from agent import loop as core_loop
        from agent import prompt as core_prompt
        from evidence import completion

        transcript: list[str] = []
        tool_log = context.session_tool_log
        trajectory = context.session_trajectory
        cache: dict[Any, Any] = {}
        did_modify = False

        if context.core_evidence is None:
            context.core_evidence = []

        breaker = refusal_breaker.RefusalBreaker()
        repeats = repeat_breaker.RepeatBreaker()

        def record(item):
            nonlocal did_modify
            breaker.observe(item.name, dict(item.arguments), item.result,
                            item.refused or (not item.ok and "refused" in item.result[:300]),
                            authorization=getattr(host, "authorization_state", lambda: None)())
            repeats.observe(item.name, dict(item.arguments), item.result,
                            item.ok and not item.refused)
            envelope = _core_envelope(item)
            generation_before = context.working_state.mutation_generation
            self._record_tool_result(context, envelope)
            evidence = context.verification_policy.evidence_for_tool(
                envelope, dict(item.arguments), context.working_state)

            if evidence is not None:
                self._record_verification(context, evidence)

            # The result goes to the training turn that asked for it, as the
            # runtime's own loop does; a capture failure detaches the recorder.

            if context.training_recorder is not None:
                try:
                    context.training_recorder.record_tool_result(
                        envelope, mutation_generation_before=generation_before,
                        mutation_generation_after=context.working_state.mutation_generation,
                        verification_generation=(evidence.mutation_generation
                                                 if evidence else None))
                except Exception as exc:
                    context.observer.notice("training_capture_error", {
                        "stage": "tool_result", "error_category": type(exc).__name__})
                    context.training_recorder = None

            if item.changed_paths:
                did_modify = True

            tool_log.append(completion.canonical_entry(item, _relative_to(context)))
            context.core_evidence.append(completion.evidence(item, _relative_to(context)))
            trajectory.append({"tool": item.name, "arguments": dict(item.arguments),
                               "result": item.result[:4000],
                               "action_id": envelope.action_id,
                               "status": envelope.status.value})
            self._persist_session(
                context, SessionEventType.TOOL_ACTION_COMPLETED,
                {"tool_call_id": item.call_id, "action_id": envelope.action_id,
                 "status": envelope.status.value})

        self._start_task(context)
        definitions = [{"type": "function", "function": {
            "name": tool.name, "description": tool.description,
            "parameters": dict(tool.input_schema)}} for tool in context.tools]
        names = [item["function"]["name"] for item in definitions]
        backend = context.backend
        system = core_prompt.build(
            cwd=getattr(context, "project_root", "") or os.getcwd(),
            tool_names=names, model=getattr(backend, "model", None) or context.model or "",
            project_rules=context.coding_context)
        history, request = _core_history(context.conversation)
        host = context.coding_host(context, cache, record)

        totals = {"model_calls": 0, "generated_tokens": 0, "reasoning_tokens": 0,
                  "reasoning_budget_reached": 0}
        streaming = ({"stop": lambda: context.cancellation.is_cancelled}
                     if getattr(backend, "streams_cancellably", False) else {})

        def model(messages, tools, max_tokens):
            label = "Thinking…" if len(messages) <= 2 + len(history) else "Analyzing results…"
            recorder = self._begin_core_turn(context, messages, bool(tools))
            span = context.trace.start_span(
                EventType.MODEL_CALL_STARTED, EventType.MODEL_CALL_FINISHED,
                EventType.MODEL_CALL_FAILED, context.task_id,
                session_id=context.session_id, provider=context.provider,
                model=context.model,
                metadata={"purpose": "coding_core", "use_tools": bool(tools),
                          "message_count": len(messages),
                          "max_tokens": min(max_tokens, RESPONSE_MAX_TOKENS),
                          "thinking": getattr(backend, "thinking_label", None),
                          "raw_content_recorded": False})

            try:
                with context.observer.model_activity(label) as tick:
                    raw = backend.complete_messages(
                        messages, tools, max_tokens=min(max_tokens, RESPONSE_MAX_TOKENS),
                        on_token=tick, **streaming)
            except Exception as exc:
                span.fail(exc, provider=context.provider, model=context.model)

                if recorder is not None:
                    try:
                        recorder.fail_model_turn(
                            exc, model_action_id=new_action_id("model"),
                            mutation_generation=context.working_state.mutation_generation)
                    except Exception:
                        context.training_recorder = None

                raise

            _measured(context, span, raw, totals)

            if recorder is not None:
                try:
                    recorder.complete_model_turn(
                        _model_turn(raw), model_action_id=new_action_id("model"),
                        mutation_generation=context.working_state.mutation_generation)
                except Exception as exc:
                    context.observer.notice("training_capture_error", {
                        "stage": "model_output", "error_category": type(exc).__name__})
                    context.training_recorder = None

            return raw

        # The core reserves MAX_TOKENS of output and stops for a summary once a
        # prompt passes half of what is left. Against a window that small
        # reservation does not fit -- the 32768-token default when a server
        # states none -- that threshold is negative, and every turn stopped
        # after its first reply. Such a window gets a quarter of itself.

        window = context.context_limit
        max_tokens = (core_loop.MAX_TOKENS if not window or window > 2 * core_loop.MAX_TOKENS
                      else window // 4)

        def run_pass(history, request, rounds, calls):
            """One run of the core, and the reason it stopped. An interruption
            propagates to the caller."""
            core = core_loop.run(
                model=model, host=host, system=system, history=history,
                request=request, tool_definitions=definitions,
                max_iterations=rounds, max_tool_calls=calls,
                context_window=window, max_tokens=max_tokens,
                cancelled=lambda: (context.cancellation.is_cancelled
                                   or breaker.tripped is not None
                                   or repeats.tripped is not None))

            # A stream closed because the operator cancelled is the
            # cancellation, not a model failure.

            if core.stop == "model_error" and core.error == CANCELLED_WHILE_STREAMING:
                core.stop = "cancelled"

            if breaker.tripped is not None and core.stop == "cancelled" \
                    and not context.cancellation.is_cancelled:
                core.stop, core.final = "halted", breaker.conclusion()
                name, target, refusal = breaker.tripped
                context.trace.emit(EventType.REPEATED_REFUSAL_STOPPED, context.task_id,
                                   status=EventStatus.OK,
                                   metadata={"tool": name, "target": target[:200],
                                             "refusal": refusal,
                                             "count": breaker.counts[breaker.tripped],
                                             "limit": breaker.limit})

            if repeats.tripped is not None and core.stop == "cancelled" \
                    and not context.cancellation.is_cancelled:
                core.stop, core.final = "halted", repeats.conclusion()
                context.trace.emit(EventType.REPEATED_SUCCESS_STOPPED, context.task_id,
                                   status=EventStatus.OK,
                                   metadata={"reason": repeat_breaker.REASON,
                                             "tool": repeats.tripped[0],
                                             "arguments": repeats.tripped[1][:200],
                                             "count": repeats.count,
                                             "limit": repeats.limit})

            return core, _STOP_REASON[core.stop]

        root = getattr(context, "project_root", "") or os.getcwd()
        commands = getattr(context, "project_commands", None)

        def judge(core):
            """The epoch, the project's own validation of it, and the verdict."""
            epoch, _, changed = completion.timeline(context.core_evidence,
                                                    _generated_in(root), root)
            context.core_source_epoch, context.core_source_changed = epoch, changed
            project = completion.project_evidence(
                project_build_runs(context, tool_log), commands, epoch)
            verdict = completion.decide(
                context.core_evidence, project_runs=project, project_commands=commands,
                answer=core.final, generated=_generated_in(root), root=root)

            return epoch, project, verdict

        try:
            core, reason = run_pass(history, request, context.max_model_rounds,
                                    context.max_tool_actions)
            epoch, project, verdict = judge(core)
            failed = repairable_failure(context, reason, project, verdict, breaker)
            rounds = context.max_model_rounds - core.iterations
            calls = context.max_tool_actions - len(core.records)

            # One repair pass, with the evidence of the validation that failed
            # on the state the first pass left. Its result is validated again
            # at whatever epoch it ends; it is never repaired a second time.

            if failed is not None and rounds > 0 and calls > 0:
                generation = context.working_state.mutation_generation
                context.apply_state_event(StateEventType.RETRY_RECORDED,
                                          reason="project_validation_failed")
                context.trace.emit(EventType.VALIDATION_REPAIR_STARTED, context.task_id,
                                   status=EventStatus.OK,
                                   metadata={"command": failed.command[:300],
                                             "kind": failed.validation_kind,
                                             "origin": failed.origin, "epoch": epoch})
                core, reason = run_pass(core.messages[1:], repair_request(failed, epoch),
                                        rounds, calls)
                epoch, project, verdict = judge(core)

                # A repair that did not finish proves nothing about its own
                # result, whatever the build now says.

                if reason != RuntimeTerminalReason.COMPLETED and verdict.state == "VERIFIED":
                    verdict = replace(verdict, state="UNVERIFIED",
                                      reason="the repair pass did not finish")

                context.trace.emit(EventType.VALIDATION_REPAIR_FINISHED, context.task_id,
                                   status=EventStatus.OK,
                                   metadata={"stop": core.stop, "epoch": epoch,
                                             "mutated": context.working_state.mutation_generation
                                             != generation,
                                             "verdict": verdict.state})
        except (KeyboardInterrupt, OperationCancelled) as exc:
            summary = (exc.reason if isinstance(exc, OperationCancelled)
                       else "interrupted by user")

            if context.working_state.terminal_status == TerminalStatus.RUNNING:
                context.apply_state_event(StateEventType.TASK_INTERRUPTED, summary=summary)

            return self._result(context, RuntimeTerminalReason.INTERRUPTED, "",
                                transcript, tool_log, trajectory, did_modify, False,
                                None, cache, error_category=FailureKind.INTERRUPTED.value,
                                error_summary=summary)

        if reason in (RuntimeTerminalReason.STALLED, RuntimeTerminalReason.MODEL_FAILURE,
                      RuntimeTerminalReason.INVALID_TURN, RuntimeTerminalReason.INTERRUPTED) \
                and context.working_state.terminal_status == TerminalStatus.RUNNING:
            context.apply_state_event(StateEventType.TASK_FAILED,
                                      summary=core.error or core.stop)

        context.core_verdict = verdict
        final = completion.qualify(core.final, verdict)

        result = self._result(
            context, reason, final, transcript, tool_log, trajectory, did_modify,
            reason in (RuntimeTerminalReason.ROUND_BUDGET_EXHAUSTED,
                       RuntimeTerminalReason.TOOL_BUDGET_EXHAUSTED,
                       RuntimeTerminalReason.BUDGET_EXHAUSTED),
            None, cache, error_category=core.error and "model_error",
            error_summary=core.error, completion_deferred=defer_completion)

        if not defer_completion:
            self.complete(context, result)

        return result
