"""Implementation turns, run by the agent core and recorded by SPEAR."""

from __future__ import annotations

import os
import subprocess
from dataclasses import replace
from typing import Any

from runtime.cancellation import OperationCancelled
from runtime.failure_policy import FailureKind
from state.session_store import SessionEventType
import json

from models.model_backend import (
    CANCELLED_WHILE_STREAMING, ConversationMessage, ModelToolCall, ModelTurn, StopReason, TextBlock, ToolResultBlock,
    ToolUseBlock,
)
from state.tracing import EventStatus, EventType, new_action_id
from harness.tool_router import ToolResultEnvelope, ToolResultStatus
from harness.safeguards.mutation_boundary import MutationEffect
from harness.tool_registry import COMMAND_TOOLS
from harness.safeguards import refusal_breaker, repeat_breaker
from models.model_backend import CALL_METRICS
from task.working_state import StateEventType, TerminalStatus
from agent.integration.agent_context import AgentContext, AgentResult, RuntimeTerminalReason
from evidence.agent_verification import project_build_runs


# The most one model response may generate, reasoning included. It stays
# below the core's reservation, which a degenerate response -- one tool call
# whose arguments repeat until the limit -- used to run to. Reasoning counts
# against it: on long kernel and libc traces the model thinks for more than
# 16384 tokens, and every such turn was cut before it acted or answered. A
# response cut here ends as truncated, which the core retries and reports.
RESPONSE_MAX_TOKENS = int(os.environ.get("SPEAR_RESPONSE_MAX_TOKENS", "49152"))

#: A replayed call's provider timings and throughput: they describe the
#: live call the recording captured, so they enter a replayed span only
#: under one name that says they were recorded. The span's own duration
#: stays measured by the trace, on every path.
PROVIDER_TIMING_FIELDS = frozenset({
    "ttft_ms", "prefill_ms", "generation_ms", "wall_ms", "started", "ended",
    "prompt_tokens_per_s", "generation_tokens_per_s",
})

#: The metric fields the harness measures one call by: everything the
#: call meter itself reports. A recording's metrics may carry anything --
#: the file is operator-supplied -- so a replayed span takes only these,
#: and none of them is a prompt or a reasoning text.
CORE_METRIC_FIELDS = frozenset(CALL_METRICS) | {
    "started", "ended", "wall_ms", "finish_reason", "attempts", "cancelled",
    "timed_out", "error", "thinking", "reasoning_budget_reached", "unavailable",
}


def _effective_cap(backend) -> int:
    """The per-call cap one model call sends: the backend's own validated
    cap when it carries one -- a replay runs under its recording's cap --
    and the process-wide one otherwise."""
    cap = getattr(backend, "response_cap", None)

    return cap if isinstance(cap, int) and not isinstance(cap, bool) else RESPONSE_MAX_TOKENS


def _core_envelope(record) -> ToolResultEnvelope:
    """An agent-core call as SPEAR's working state and evidence record it.

    The record's metadata carries the observed effect of a file mutation
    (mutation_effect / mutation_observed / mutation_recovery_failed), set by
    the host ports the control plane runs. The envelope reports what was
    OBSERVED, not what the tool claimed: a mutation whose effect was partial,
    unverified or a recovery failure is not a success, however the tool
    answered, and the observed effect travels as the affected paths with the
    verdict beside them.
    """
    meta = dict(record.metadata or {})
    effect = str(meta.get("mutation_effect") or "")
    failed = effect in (MutationEffect.PARTIAL.value, MutationEffect.UNVERIFIED.value,
                        MutationEffect.FAILED.value) or bool(meta.get("mutation_recovery_failed"))
    observed = bool(meta.get("mutation_observed"))

    status = (ToolResultStatus.DENIED if record.refused
              else ToolResultStatus.TIMEOUT if record.timed_out
              else ToolResultStatus.OK if record.ok and not failed
              else ToolResultStatus.FAILED)
    text = record.result or ""

    # A NOOP names no path: nothing was observed to change, so nothing is
    # counted as changed. An observed effect of a failed mutation keeps its
    # path -- the tree moved, and recovery and the evidence must see it.
    if effect == MutationEffect.NOOP.value:
        paths = ()
    elif failed or observed:
        paths = tuple(record.changed_paths) or (
            (str(meta.get("mutation_path")),) if meta.get("mutation_path") else ())
    else:
        paths = tuple(record.changed_paths)

    return ToolResultEnvelope(
        record.call_id, new_action_id(record.name), record.name,
        record.ok and not failed, status,
        text, text, "command" if record.name in COMMAND_TOOLS else "file",
        0.0, len(text.encode("utf-8", "replace")), exit_code=record.exit_code,
        metadata=meta,
        mutation=bool(paths), affected_paths=paths,
        read_paths=tuple(record.read_paths),
        error_category=None if status == ToolResultStatus.OK else status.value,
        error_summary=None if status == ToolResultStatus.OK else text[:240])


def _record_observed_change(item) -> bool:
    """Whether one core record's OBSERVED effect changed a file.

    Read from the effect verdict the host ports attach, never from the tool's
    own claim: a NOOP changed nothing, a failure with nothing observed
    changed nothing, and a partial, unverified or recovery-failed mutation
    that was seen to move the file did change it -- the change is real even
    where the mutation is not a success.
    """
    meta = dict(item.metadata or {})
    effect = str(meta.get("mutation_effect") or "")

    if effect:
        if effect == MutationEffect.NOOP.value:
            return False

        if effect == MutationEffect.CHANGED.value:
            return not meta.get("mutation_recovery_failed")

        return bool(meta.get("mutation_observed"))

    return bool(item.changed_paths)


def _failed_effect(item) -> str:
    """The verdict of a mutation whose effect is not a verified completion.

    Empty for everything that is not a file mutation, for a NOOP (no change
    was claimed or observed, and nothing is unverified about that), and for a
    fully recorded CHANGED effect. Partial, unverified, failed and a
    checkpoint that could not record an observed change all name themselves.
    """
    meta = dict(item.metadata or {})
    effect = str(meta.get("mutation_effect") or "")

    if effect in (MutationEffect.PARTIAL.value, MutationEffect.UNVERIFIED.value,
                  MutationEffect.FAILED.value):
        return effect

    if meta.get("mutation_recovery_failed"):
        return "recovery_failed"

    return ""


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

    from completion import verdict as completion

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

    from completion import verdict as completion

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




def _measured(context, span, raw, totals, *, replayed=False):
    """One core call into the trace, measured: never its text or reasoning."""
    metrics = dict(getattr(raw, "metrics", None) or {})
    usage = getattr(raw, "usage", None) or {}
    totals["model_calls"] += 1

    for name in ("generated_tokens", "reasoning_tokens"):
        totals[name] += metrics.get(name) or 0

    reached = metrics.get("reasoning_budget_reached")
    thinking = metrics.get("thinking") or {}
    totals["reasoning_budget_reached"] += bool(reached)

    if replayed:
        # A recording is a file, and its metrics may carry anything. Only
        # the fields the harness itself measures by enter the trace, and
        # the provider's timings and throughput go in under one name that
        # says they were recorded: they describe the live call the
        # recording captured, while the span's own duration stays measured
        # here and nowhere is a prompt or reasoning text kept.
        recorded = {name: metrics[name] for name in sorted(PROVIDER_TIMING_FIELDS)
                    if name in metrics}
        metrics = {name: value for name, value in metrics.items()
                   if name in CORE_METRIC_FIELDS and name not in recorded}
        metadata = dict(metrics, purpose="coding_core", task_totals=dict(totals),
                        tool_calls=len(raw.calls), replayed=True,
                        recorded_provider_metrics=recorded)
    else:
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
        from completion import verdict as completion

        transcript: list[str] = []
        tool_log = context.session_tool_log
        trajectory = context.session_trajectory
        cache: dict[Any, Any] = {}
        did_modify = False
        failed_effects: list[str] = []

        if context.core_evidence is None:
            context.core_evidence = []

        breaker = refusal_breaker.RefusalBreaker()
        repeats = repeat_breaker.RepeatBreaker()
        exploration = None
        scope_monitor = None
        progress_review = None
        causal_review = None
        learning = None
        learning_store = None
        pending_advisory = {}

        def take_advisory(item):
            return pending_advisory.pop(item.call_id, None)

        def record(item):
            nonlocal did_modify
            breaker.observe(item.name, dict(item.arguments), item.result,
                            item.refused or (not item.ok and "refused" in item.result[:300]),
                            authorization=getattr(host, "authorization_state", lambda: None)())
            repeats.observe(item.name, dict(item.arguments), item.result,
                            item.ok and not item.refused,
                            observation_only=bool(item.metadata.get("observation_only")))

            # The comparison runs after the breakers have seen the call and
            # before anything else does: it changes no verdict, stops no
            # turn, and reports the first divergence or the absence of
            # proof -- once -- while the session carries on.
            compare_results(item)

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

            # A modification is an OBSERVED effect, not a claimed one: a
            # NOOP and a failure with nothing observed do not modify, and a
            # failed mutation that changed the file anyway does -- the tree
            # moved, and the verdict metadata says what moved.
            changed = _record_observed_change(item)
            if changed:
                did_modify = True

            verified = False
            if exploration is not None or progress_review is not None or learning is not None:
                # An inspection, a failed check or a no-op is not progress.
                verified = bool(
                    evidence is not None and evidence.executed
                    and evidence.proves_change and evidence.outcome.value == "passed"
                    and evidence.category.value in (
                        "build", "unit_test", "integration_test", "lint",
                        "static_analysis", "execution")
                    and evidence.mutation_generation ==
                    context.working_state.mutation_generation)
            if exploration is not None:
                advice = exploration.observe(
                    item.name, dict(item.arguments), item.result,
                    ok=envelope.status == ToolResultStatus.OK,
                    mutation=changed, verification=verified)
                if advice is not None:
                    pending_advisory[item.call_id] = advice.diagnostic()
                    context.observer.notice("exploration_advisory", exploration.to_dict())

            if scope_monitor is not None and changed:
                outside = scope_monitor.observe(envelope.affected_paths)
                if outside:
                    advice = scope_monitor.diagnostic(outside)
                    previous = pending_advisory.get(item.call_id)
                    pending_advisory[item.call_id] = (previous + "\n" + advice
                                                      if previous else advice)
                    context.observer.notice("task_scope_advisory", {
                        "scope_id": scope_monitor.scope.scope_id,
                        "paths": list(outside)})

            stall_advised = False
            if not replayed:
                observation = context.progress_monitor.observe_core_result(
                    item.name, dict(item.arguments), item.result,
                    ok=envelope.status == ToolResultStatus.OK,
                    mutation=changed, verification=verified)
                if (observation.stalled and observation.consecutive_without_progress
                        == context.progress_monitor.stall_threshold - 1):
                    stall_advised = True
                    count = observation.consecutive_without_progress
                    note = (
                        f"Progress review: {count} consecutive actions yielded no new "
                        "successful nonempty result, observed mutation or relevant "
                        "verification. This is an activity signal, not a verdict.\n"
                        f"Current operator objective (verbatim):\n{objective}\n"
                        "Review the evidence already obtained. If it answers the objective, "
                        "finish; otherwise identify the remaining uncertainty and choose a "
                        "different action that advances it. If the detour is necessary, "
                        "explain its connection. No tool or permission has changed.")
                    previous = pending_advisory.get(item.call_id)
                    pending_advisory[item.call_id] = (previous + "\n" + note
                                                      if previous else note)
                    metadata = {"repeat_count": count, "advisory_only": True,
                                "arguments_recorded": False}
                    context.observer.notice("objective_stall", metadata)
                    context.trace.emit(EventType.STALLED_DETECTED, context.task_id,
                                       status=EventStatus.DETECTED,
                                       action_id=envelope.action_id, metadata=metadata)

            if progress_review is not None:
                outside_focus = bool(changed and scope is not None
                                     and scope.outside_focus(envelope.affected_paths))
                review = progress_review.observe(
                    changed=changed, verified=verified,
                    ok=envelope.status == ToolResultStatus.OK, outside=outside_focus)
                if review is not None:
                    if not stall_advised:
                        advice = review.diagnostic(objective)
                        previous = pending_advisory.get(item.call_id)
                        pending_advisory[item.call_id] = (previous + "\n" + advice
                                                          if previous else advice)
                    context.observer.notice("objective_review", {
                        "total_actions": progress_review.total,
                        "interval_actions": review.actions,
                        "observed_mutations": review.changes,
                        "successful_checks": review.successful_checks,
                        "failed_actions": review.failed_actions,
                        "outside_focus": review.outside_focus})

            if causal_review is not None:
                comparison_note = causal_review.observe(
                    item, generation_before, context.working_state.mutation_generation)
                if comparison_note is not None:
                    previous = pending_advisory.get(item.call_id)
                    note = comparison_note.diagnostic()
                    pending_advisory[item.call_id] = (previous + "\n" + note
                                                      if previous else note)
                    metadata = comparison_note.metadata()
                    context.observer.notice("causal_review", metadata)
                    context.trace.emit(EventType.CAUSAL_REVIEW, context.task_id,
                                       session_id=context.session_id,
                                       action_id=envelope.action_id, metadata=metadata)

            if learning is not None:
                try:
                    learning.observe(item, changed=changed, verified=verified,
                                     generation_before=generation_before,
                                     generation_after=context.working_state.mutation_generation)
                    trial = learning.strategy_trial
                    if trial is not None and trial.coach is not None:
                        note = trial.coach.observe(item)
                        if note:
                            previous = pending_advisory.get(item.call_id)
                            pending_advisory[item.call_id] = (previous + "\n" + note
                                                              if previous else note)
                            context.observer.notice("strategy_review", {
                                "actions": trial.coach.actions,
                                "probe_seen": trial.coach.probe_seen})
                except Exception as exc:
                    context.observer.notice("trajectory_learning_error", {
                        "stage": "observe", "error_category": type(exc).__name__})

            ledger = cache.get("observation_ledger")
            if ledger is not None and item.metadata.get("observation_only"):
                reminder = ledger.redirect()
                if reminder:
                    previous = pending_advisory.get(item.call_id)
                    pending_advisory[item.call_id] = (previous + "\n" + reminder
                                                      if previous else reminder)
                    context.observer.notice("evidence_redirect", {"tool": item.name})

            # A mutation whose effect was not verified is named here, on the
            # way out: the answer cannot claim a verified completion over
            # one, whatever the checks later ran.

            failed_effect = _failed_effect(item)

            if failed_effect:
                failed_effects.append(failed_effect)
                context.observer.notice("mutation_effect_unverified", {
                    "tool": item.name, "effect": failed_effect,
                    "call_id": item.call_id})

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
        scope = getattr(context, "task_scope", None)
        focus_note = scope.prompt_note() if scope is not None else ""
        from state.session_replay import ReplayBackend
        from learning import causal_review as causal
        replayed = isinstance(backend, ReplayBackend)
        if not replayed and causal.enabled():
            causal_review = causal.CausalReview()
        history, request = _core_history(context.conversation)
        objective = context.working_state.objective or request
        from task.classification.answer_scope import standalone_self_improvement
        self_improvement = standalone_self_improvement(objective)
        learning_note = ""
        learning_store = getattr(context, "trajectory_learning_store", None)
        if (learning_store is not None and not replayed and not self_improvement
                and context.role == "main" and context.project_root and request):
            from learning.trajectory_learning import EpisodeCollector
            try:
                learning = context.trajectory_learning_collector
                if learning is None:
                    learning = EpisodeCollector(context.project_root, request)
                    context.trajectory_learning_collector = learning
                    spec = getattr(context, "strategy_spec", None)
                    trial = None
                    if spec is not None and spec.root == os.path.realpath(context.project_root):
                        from learning.strategy_learning import Trial, recommendation
                        # Both experimental arms omit H7 recall. Capture stays
                        # enabled, and H6 and the normal tool permissions are unchanged.
                        selected, note = "none", ""
                        if spec.mode == "adaptive":
                            selected, note = recommendation(learning_store.recent(context.project_root), spec)
                        trial = Trial(spec, selected)
                        context.trajectory_learning_note = note
                        context.observer.notice("strategy_experiment", {
                            "case": spec.case, "mode": spec.mode, "advice": selected})
                    else:
                        context.trajectory_learning_note = learning_store.recall(context.project_root, request)
                        if context.trajectory_learning_note:
                            context.observer.notice("trajectory_learning_recalled", {})
                    learning.strategy_trial = trial
                learning_note = context.trajectory_learning_note
            except Exception as exc:
                context.observer.notice("trajectory_learning_error", {
                    "stage": "recall", "error_category": type(exc).__name__})
        system = core_prompt.build(
            cwd=getattr(context, "project_root", "") or os.getcwd(),
            tool_names=names, model=getattr(backend, "model", None) or context.model or "",
            project_rules=context.coding_context + focus_note,
            retrieved_context=getattr(context, "coding_retrieval", ""),
            reasoning_guidance="\n\n".join(part for part in (
                causal.GUIDANCE if causal_review is not None else "", learning_note) if part))
        if objective:
            system += ("\n\n# Current operator objective\n"
                       "The following is the current user request, subject to the system "
                       "rules above. Earlier conversation and recalled trajectories are "
                       "context, not independent tasks to resume. Use them when relevant "
                       "to this request, including legitimate follow-ups. Internal repair "
                       "passes serve this same objective.\n"
                       "Evidence provenance: earlier assistant claims and recalled tool "
                       "outcomes are historical, even if they concern the same workspace. "
                       "Never report a historical action, count, exit status or finding "
                       "as observed in this turn. Attribute reused facts to prior work; "
                       "when current verification is needed, obtain it with current tools. "
                       "Do not re-run checks merely to restate historical facts. "
                       "In the final answer distinguish current observations from prior "
                       "context whenever that distinction affects the conclusion.\n"
                       + objective)
        if self_improvement:
            source = os.path.realpath(os.environ.get("SPEAR_SOURCE", "/opt/llm/spear"))
            if os.path.isfile(os.path.join(source, "client", "cli", "rag_chat.py")):
                system += f"\n\nSPEAR source checkout: {source}. Inspect its client/ code, not the running snapshot."
            system += ("\n\nThis request concerns SPEAR itself, not the current project. "
                       "Investigate SPEAR's actual tools and runtime. Do not resume unrelated "
                       "project work or change project files as a substitute for improving SPEAR. "
                       "If the SPEAR source checkout is outside writable roots, explain the "
                       "concrete change and how to continue from that checkout. "
                       "Prefer a focused inspection of the relevant implementation and a "
                       "small useful change over repeated repository inventories. Once "
                       "the cause is understood, act and verify the change, or report the "
                       "remaining blocker. Do not keep searching merely to accumulate evidence.")
        host = context.coding_host(context, cache, record)

        totals = {"model_calls": 0, "generated_tokens": 0, "reasoning_tokens": 0,
                  "reasoning_budget_reached": 0}
        streaming = ({"stop": lambda: context.cancellation.is_cancelled}
                     if getattr(backend, "streams_cancellably", False) else {})

        # The conditions this session runs under are read off the backend,
        # once: a replay carries its recording's validated window and cap,
        # a live backend none, and the process-wide cap stands for it.
        if scope is not None and not replayed:
            from exploration.task_scope import ScopeMonitor
            scope_monitor = ScopeMonitor(scope)
        if not replayed:
            from exploration.progress_review import ProgressReview
            progress_review = ProgressReview(interval=12) if self_improvement else ProgressReview()
            if not getattr(context, "read_only", False):
                from exploration.exploration_monitor import ExplorationMonitor
                from agent.integration.agent_notes import wants_write, _asked
                if wants_write(context, _asked(context.conversation)):
                    exploration = ExplorationMonitor(implementation_task=True)
        cap = _effective_cap(backend)

        # A coding recording holds what its calls produced beside what the
        # model said: a live run records the expectations, a replay checks
        # its own results against them. The host's verdicts stand whatever
        # the comparison says -- a divergent result is the finding, not a
        # fault -- and a recording that holds none says so rather than
        # agreeing with itself.
        comparison = getattr(backend, "comparison", None)
        record_expectation = getattr(backend, "record_tool_result", None)
        comparison_state = {"unavailable": False, "first": None}

        def _notice(evidence, kind):
            """The evidence, once, and nowhere a result could be.

            A divergence is reported once -- the first is the finding --
            and an unavailable comparison is reported once as what it is:
            the absence of proof, never a match. The notice carries the
            position, the identity and the category, and nothing else: no
            result, no argument, no fingerprint.
            """
            if kind == "divergence":
                if comparison_state["first"] is not None:
                    return

                comparison_state["first"] = evidence
            elif kind == "unavailable":
                if comparison_state["unavailable"]:
                    return

                comparison_state["unavailable"] = True

            context.observer.notice(
                f"replay_result_{kind}",
                {"category": evidence["category"],
                 "position": evidence["position"],
                 "tool": evidence["name"],
                 "call_id": evidence["call_id"]})

        def compare_results(item):
            if comparison is not None:
                evidence = comparison.check(item)

                if evidence is not None:
                    _notice(evidence,
                            "divergence" if evidence["category"] in
                            ("identity", "verdict", "content") else "unavailable")

            if record_expectation is not None:
                try:
                    record_expectation(item)
                except Exception as exc:
                    context.observer.notice("recording_error", {
                        "stage": "tool_result",
                        "error_category": type(exc).__name__})

        def model(messages, tools, max_tokens):
            label = "Thinking…" if len(messages) <= 2 + len(history) else "Analyzing results…"
            recorder = self._begin_core_turn(context, messages, bool(tools))

            # The cap is the backend's own -- a replay runs under its
            # recording's validated cap -- applied once and declared on the
            # span it is sent under.
            effective = min(max_tokens, cap)
            span_metadata = {"purpose": "coding_core", "use_tools": bool(tools),
                             "message_count": len(messages),
                             "max_tokens": effective,
                             "thinking": getattr(backend, "thinking_label", None),
                             "raw_content_recorded": False}

            if replayed:
                span_metadata["replayed"] = True

            span = context.trace.start_span(
                EventType.MODEL_CALL_STARTED, EventType.MODEL_CALL_FINISHED,
                EventType.MODEL_CALL_FAILED, context.task_id,
                session_id=context.session_id, provider=context.provider,
                model=context.model,
                metadata=span_metadata)

            try:
                with context.observer.model_activity(label) as tick:
                    raw = backend.complete_messages(
                        messages, tools, max_tokens=effective,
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

            _measured(context, span, raw, totals, replayed=replayed)
            if learning is not None:
                learning.counts["model_calls"] += 1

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

        # A replayed session runs under its recording's own conditions, read
        # off the backend, never under whatever window this process settled
        # on; the live path keeps the reservation above unchanged.
        window = context.context_limit

        if replayed:
            recorded_window = getattr(backend, "context_window", None)

            if isinstance(recorded_window, int) and not isinstance(recorded_window, bool):
                window = recorded_window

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
                advisory=take_advisory,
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

            # A mutation whose effect was never verified is decided here too,
            # not only at the completion gate: whatever the checks ran after
            # it, the answer cannot be qualified as VERIFIED.

            if verdict.state == "VERIFIED" and failed_effects:
                verdict = replace(verdict, state="UNVERIFIED", reason=(
                    "a mutation's effect was not verified ("
                    + ", ".join(failed_effects) + "): what landed is not shown "
                    "to be the intended change"))

            return epoch, project, verdict

        try:
            core, reason = run_pass(history, request, context.max_model_rounds,
                                    context.max_tool_actions)
            epoch, project, verdict = judge(core)
            # A declared task contract does not waive configured failures,
            # but it is not permission to repair an unrelated project build.
            # Report the configured failure and let the operator decide.
            failed = (None if getattr(context, "contract_integration", None) is not None
                      else repairable_failure(context, reason, project, verdict, breaker))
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

            result = self._result(context, RuntimeTerminalReason.INTERRUPTED, "",
                                  transcript, tool_log, trajectory, did_modify, False,
                                  None, cache, error_category=FailureKind.INTERRUPTED.value,
                                  error_summary=summary)
            if not defer_completion and learning is not None:
                from learning.trajectory_learning import finalize_context
                finalize_context(context, result, "interrupted")
            return result

        if reason in (RuntimeTerminalReason.STALLED, RuntimeTerminalReason.MODEL_FAILURE,
                      RuntimeTerminalReason.INVALID_TURN, RuntimeTerminalReason.INTERRUPTED) \
                and context.working_state.terminal_status == TerminalStatus.RUNNING:
            context.apply_state_event(StateEventType.TASK_FAILED,
                                      summary=core.error or core.stop)

        context.core_verdict = verdict
        context.failed_effects = tuple(failed_effects)

        # Run the task contract checks at the coding judge, after the final
        # source epoch is established. This is where the contract evaluation
        # happens: the epoch is now final, and the contract checks run against
        # the tree state that the turn just left.
        from task.task_contract_integration import (
            get_contract_evaluation, record_contract_verification,
        )
        evaluation = get_contract_evaluation(context)
        context._contract_evaluation = evaluation

        if evaluation is not None:
            record_contract_verification(context, evaluation)
            from task.task_contract_integration import contract_prevents_completion
            if contract_prevents_completion(context, evaluation):
                verdict = replace(verdict, state="UNVERIFIED",
                                  reason="declared task contract did not verify")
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
            if learning is not None:
                from learning.trajectory_learning import finalize_context
                status = ("interrupted" if reason == RuntimeTerminalReason.INTERRUPTED
                          else "budget_exhausted" if result.budget_exhausted
                          else "failed" if reason != RuntimeTerminalReason.COMPLETED
                          else "blocked" if result.completion_deferred else "completed")
                finalize_context(context, result, status)

        return result
